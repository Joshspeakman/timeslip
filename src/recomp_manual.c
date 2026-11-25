/**
 * Manual function overrides and ICALL diagnostics
 *
 * This file provides:
 *   - recomp_lookup_manual()  : intercept specific Xbox VAs with hand-written code
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *   - ICALL trace ring buffer  : globals used by the RECOMP_ICALL macro
 *
 * The recomp pipeline generates an auto-dispatch table (recomp_lookup) that
 * resolves most function addresses. recomp_lookup_manual() is called FIRST,
 * giving you a chance to override any function with a custom implementation.
 *
 * Common reasons to add manual overrides:
 *   - Trace a function to understand call flow (wrap the generated version)
 *   - Fix a function the lifter translated incorrectly
 *   - Stub out a function that crashes (return early, set eax to a safe value)
 *   - Redirect a function to a native implementation (e.g., skip CRT init)
 *   - Intercept D3D/audio calls for custom rendering or sound
 */

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>   /* ptrdiff_t: not in stdlib.h off MSVC */
#include <stdlib.h>   /* getenv, exit: the spin verdict below */
#include <math.h>     /* fabsf: the camera log */
#include <string.h>   /* strcmp: RECOMP_ICALL_FATAL */

/* One diagnostic report, one piece.
 *
 * Each report below is a dozen fprintf calls and the CRT takes its lock per
 * call, so with more than one guest thread running the lines interleave in
 * the middle of a report. Dino Crisis 3 runs six workers once it is past its
 * menus, and its log came out like this:
 *
 *   callers: 0x004DB424 <- 0x002705B4 <- 0x002705B4[ICALL] unresolved jump
 *   target 0x41B0B870 -- 1 time(s) (total calls: 6930990)
 *
 * -- two threads' reports spliced together, with a caller list that stops
 * mid-sentence and an address that belongs to neither line as read. These
 * diagnostics exist to be read during exactly the multi-threaded bring-up
 * that breaks them.
 *
 * The CRT exposes the lock these calls were already taking one at a time, so
 * hold it across the whole report instead. */
#if defined(_MSC_VER)
#  define RECOMP_DIAG_LOCK()   _lock_file(stderr)
#  define RECOMP_DIAG_UNLOCK() _unlock_file(stderr)
#elif defined(__unix__) || defined(__APPLE__)
#  define RECOMP_DIAG_LOCK()   flockfile(stderr)
#  define RECOMP_DIAG_UNLOCK() funlockfile(stderr)
#else
#  define RECOMP_DIAG_LOCK()   ((void)0)
#  define RECOMP_DIAG_UNLOCK() ((void)0)
#endif

/* ── ICALL trace ring buffer ───────────────────────────────── */

/*
 * These globals are written by the RECOMP_ICALL macro (defined in
 * recomp_types.h) every time an indirect call is dispatched. When a
 * crash occurs, the VEH handler or recomp_icall_fail_log() can dump
 * the last 16 call targets to help you trace what happened.
 *
 * The runtime owns them: xbox_kernel defines all three in
 * src/kernel/xbox_memory_layout.c, and recomp_types.h declares them extern.
 * Declare, do not define -- a definition here as well is a duplicate symbol,
 * and a project copied from this template failed to link on all three:
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* ── Register state (defined in xbox_memory_layout.c) ──────── */

/* The guest registers (g_eax, g_esp, g_icall_saved_esp, ...) are fields of
 * one thread-local struct, declared once in recomp_cpu.h, which the lifter
 * copies into gen/ beside the code it describes. Take them from there; never
 * redeclare one here. They used to be redeclared by hand, and a declaration
 * without the thread-local storage class linked and silently read other
 * storage, so every read got 0 -- which is why the log below once reported
 * no call site: not because the guest esp was stale, but because this file
 * was not reading the guest esp at all. The names are macros now, so a
 * redeclaration no longer compiles. */
#include "recomp/gen/recomp_cpu.h"

/* Thread-local storage for this file's own state (the call chain below). */
#if defined(_MSC_VER)
#  define RECOMP_MANUAL_TLS __declspec(thread)
#elif defined(__GNUC__) || defined(__clang__)
#  define RECOMP_MANUAL_TLS __thread
#else
#  define RECOMP_MANUAL_TLS _Thread_local
#endif

/* g_eax: recomp_cpu.h. */
/* The guest stack pointer. At the moment an indirect call is refused, the
 * caller has already pushed its guest return address, so the top of the
 * guest stack is the call site -- the one thing the old log did not say. */
/* g_esp: recomp_cpu.h. */
extern ptrdiff_t g_xbox_mem_offset;
/* The lifted code sections, so a value on the guest stack can be told
 * apart from data when naming the callers of a refused call. */
extern uint32_t g_xbox_code_lo;
extern uint32_t g_xbox_code_hi;
/* The esp the dispatch macro captured. Not g_esp, which is stale by the time
 * a refused call is reported. Zero when the title's generated header predates
 * this, and the log then says it has no callers rather than inventing them. */
/* g_icall_saved_esp: recomp_cpu.h. */
/* Which dispatch form was refused: 0 unknown, 1 call, 2 jump. Unknown
 * means this title was lifted before the macros published it. */
/* g_icall_dispatch_form: recomp_cpu.h. */

/* ── Manual function overrides ─────────────────────────────── */

/*
 * Return a function pointer to override the given Xbox VA, or NULL
 * to fall through to the auto-generated dispatch table.
 *
 * This is called on every indirect call (RECOMP_ICALL) and every
 * direct call through the dispatch table, so keep it fast. A chain
 * of if-statements on uint32_t compiles to a simple comparison
 * sequence; for large override tables, consider a sorted array
 * with binary search.
 *
 * Examples of common override patterns:
 *
 *   // Trace wrapper: log entry/exit around the generated function
 *   extern void sub_00012345(void);
 *   static void traced_sub_00012345(void) {
 *       fprintf(stderr, "[TRACE] sub_00012345 entered, eax=0x%08X\n", g_eax);
 *       sub_00012345();
 *       fprintf(stderr, "[TRACE] sub_00012345 returned, eax=0x%08X\n", g_eax);
 *   }
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   static void stub_00067890(void) {
 *       g_eax = 0;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   static void fixed_sub_000ABCDE(void) {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t arg1 = g_ecx;
 *       uint32_t arg2 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *   }
 */
recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    /*
     * TODO: Add your overrides here. Examples:
     *
     * if (xbox_va == 0x00012345) return traced_sub_00012345;
     * if (xbox_va == 0x00067890) return stub_00067890;
     * if (xbox_va == 0x000ABCDE) return fixed_sub_000ABCDE;
     */

    (void)xbox_va;
    return (recomp_func_t)0;
}

/* ── ICALL failure logging ─────────────────────────────────── */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 */
void recomp_icall_fail_log(uint32_t va)
{
    /*
     * Rate-limited per target, reporting at 1, 10, 100 ...
     *
     * An unresolved target inside a loop is the normal case, not the rare
     * one: Mortal Kombat: Deadly Alliance produced 46843 of these for a
     * single address in one 30-second run, seventeen lines each. That buries
     * every other diagnostic in the log and says nothing the first report did
     * not. The progression is the useful part -- one line says a target was
     * never identified, a run of them says the title is stuck on it.
     */
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }

    RECOMP_DIAG_LOCK();
    fprintf(stderr, "[ICALL] unresolved %starget 0x%08X -- %llu time(s) "
                    "(total calls: %llu)\n",
            g_icall_dispatch_form == 1 ? "call " :
            g_icall_dispatch_form == 2 ? "jump " : "",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);
    if (g_icall_dispatch_form == 2 && hits[i] == 1)
        fprintf(stderr, "  a jump, not a call: if this address is inside a "
                        "function rather than at its start, the guest is doing "
                        "its own control flow (a coroutine, a longjmp, or a "
                        "switch arm) and seeding it as a function will not "
                        "help\n");

    /*
     * Who called it. The lifted caller pushed its return address on the guest
     * stack, so code-range values above esp name the chain -- the same scan
     * the memory watchpoints use. It is a heuristic: stale return addresses
     * from earlier frames show up too, and the first entry is the reliable
     * one. It is still the difference between an address with no context and
     * a function to open, which is what an unresolved target needs.
     */
    {
        const uint8_t *stack = (const uint8_t *)g_xbox_mem_offset
                             + g_icall_saved_esp;
        int shown = 0;
        fprintf(stderr, "  callers:");
        for (i = 0; g_xbox_mem_offset && g_icall_saved_esp
                    && i < 160 && shown < 6; i++) {
            uint32_t v;
            memcpy(&v, stack + (size_t)i * 4, sizeof v);
            if (v >= g_xbox_code_lo && v < g_xbox_code_hi) {
                fprintf(stderr, "%s 0x%08X", shown ? " <-" : "", v);
                shown++;
            }
        }
        if (!shown)
            fprintf(stderr, " (none on the stack)");
        fprintf(stderr, "\n");
    }

    /* The recent-target ring buffer, once per address. What ran just before
     * an unresolved call is context for the first report and noise after. */
    if (hits[i] == 1) {
        fprintf(stderr, "  Recent ICALL targets:\n");
        for (i = 0; i < 16; i++) {
            int idx = (g_icall_trace_idx - 16 + i) & 15;
            if (g_icall_trace[idx])
                fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
        }
    }
    RECOMP_DIAG_UNLOCK();
    fflush(stderr);
}
/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
void recomp_icall_not_code_log(uint32_t va, uint32_t saved_esp)
{
    /* A power of ten, because the rate limiter above only reaches this
     * function body at 1, 10, 100 ... and the verdict has to land on one of
     * those. A hundred thousand skips of one target is unambiguous: no title
     * makes progress through that. */
    enum { SLOTS = 16, SPIN_VERDICT = 100000 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    static int said_it;   /* the verdict below is said once, not once per target */
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    {
        /* The call site, read off the guest stack. Without it the log
         * says a wild pointer was skipped but not by whom, and the
         * caller is the only thing that leads anywhere.
         *
         * It comes from the esp the dispatch macro captured, not from
         * g_esp. The lifted call site pushes its return address onto the
         * *local* esp and only syncs g_esp at certain points, so g_esp is
         * stale here -- it read 0 exactly when a null target most needed
         * explaining, which sent three rounds of Jet Set Radio Future
         * chasing inferences instead of a call site. saved_esp is the value
         * before that push, so the return address is the dword below it.
         *
         * Only for the call form. A tail jump pushes no return address, so
         * that dword is whatever the frame happened to leave there: Tony
         * Hawk's Pro Skater 2X reported "from 0x00000008" and then "from
         * 0x00000004" for the same million skipped calls, and both are
         * plainly not code. Printing a number that cannot be an address as
         * though it were the caller is worse than printing nothing, because
         * it is the one field a reader goes to next.
         *
         * So: name the form, and where the top of the stack cannot answer,
         * scan for code-range values the way the unresolved-target logger
         * above does. Stale return addresses from earlier frames come back
         * too and the first is the reliable one, but a list of real code
         * addresses is a place to start and 0x00000008 is not. */
        uint32_t caller = 0;
        if (g_icall_dispatch_form != 2 && saved_esp >= 4 && g_xbox_mem_offset)
            caller = *(const uint32_t *)((const uint8_t *)g_xbox_mem_offset
                                         + (saved_esp - 4));
        if (caller < g_xbox_code_lo || caller >= g_xbox_code_hi)
            caller = 0;
        RECOMP_DIAG_LOCK();
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped "
                        "%llu time(s) via a %s",
                va, (unsigned long long)hits[i],
                g_icall_dispatch_form == 2 ? "jump" : "call");
        if (caller)
            fprintf(stderr, " from 0x%08X", caller);
        fprintf(stderr, " (null or wild function pointer, at call #%llu)\n",
                (unsigned long long)g_icall_count);

        /* The stack scan, once per address: the same heuristic the
         * unresolved-target logger uses, and the only thing that names a
         * caller when the return address is not where it should be. */
        if (hits[i] == 1) {
            const uint8_t *stack = (const uint8_t *)g_xbox_mem_offset
                                 + saved_esp;
            int shown = 0, k;
            fprintf(stderr, "  callers:");
            for (k = 0; g_xbox_mem_offset && saved_esp
                        && k < 160 && shown < 6; k++) {
                uint32_t v;
                memcpy(&v, stack + (size_t)k * 4, sizeof v);
                if (v >= g_xbox_code_lo && v < g_xbox_code_hi) {
                    fprintf(stderr, "%s 0x%08X", shown ? " <-" : "", v);
                    shown++;
                }
            }
            if (!shown)
                fprintf(stderr, " (none on the stack)");
            fprintf(stderr, "\n");
        }

        /* RECOMP_ICALL_FATAL=1: fault here instead of skipping, so the crash
         * handler prints the guest call stack that reached this call.
         *
         * The caller printed above is read from the top of the guest stack,
         * which is right only when the lifted call site pushed a return
         * address there and nothing has since moved esp. When it reads 0 --
         * exactly the case where a null target most needs explaining -- the
         * line says a wild pointer was skipped and nothing about by whom. A
         * deliberate fault costs the run and buys the backtrace. */
        {
            static int fatal = -1;
            if (fatal < 0) {
                const char *v = getenv("RECOMP_ICALL_FATAL");
                fatal = v && *v && strcmp(v, "0") != 0;
            }
            if (fatal) {
                fprintf(stderr, "[ICALL] RECOMP_ICALL_FATAL: faulting here for "
                                "a backtrace\n");
                fflush(stderr);
                *(volatile int *)0 = 1;
            }
        }
    }

    /* Past a certain count this stops being a warning and becomes a verdict.
     *
     * A skipped call sets eax to 0 and returns. Zero is a fine answer for a
     * null function pointer in most code -- it reads as NULL, false, or
     * nothing -- but it is also S_OK, so in COM-shaped code a loop that
     * repeats while the result is non-negative can never leave. Panzer
     * Dragoon Orta hung exactly there, three billion skips in forty seconds,
     * with no frame ever presented.
     *
     * The value is deliberately left alone: there is no return value that is
     * right for both conventions, and guessing failure would break the
     * callers for which zero is correct. What can be fixed is the silence.
     * Say plainly that the title is hung, once, and say what to do about it.
     */
    if (hits[i] == SPIN_VERDICT && !said_it) {
        said_it = 1;
        fprintf(stderr,
            "[ICALL] ^^ this is a hang, not slow progress. One target has been\n"
            "        skipped %d times. The skip returns eax = 0, which is also\n"
            "        S_OK, so a loop testing for a non-negative result will\n"
            "        never exit. Try `py -3 -m tools.seed_from_log <log>` to\n"
            "        recover the target as a function, and read\n"
            "        docs/technical/memory-watchpoints.md for who wrote the\n"
            "        pointer. Set RECOMP_ICALL_SPIN_FATAL=1 to stop here\n"
            "        instead of spinning.\n", SPIN_VERDICT);
        fflush(stderr);
        if (getenv("RECOMP_ICALL_SPIN_FATAL")) {
            fprintf(stderr, "[ICALL] RECOMP_ICALL_SPIN_FATAL is set; exiting.\n");
            fflush(stderr);
            exit(3);
        }
    }
    RECOMP_DIAG_UNLOCK();
    fflush(stderr);
}


/* ── TimeSplitters 2: the widescreen camera ───────────────── */

/*
 * TimeSplitters 2 has no 16:9 mode. The toolkit's Hor+ (RECOMP_HOR_PLUS)
 * widens it by scaling the projection register as it is uploaded, but the
 * game culls against its own numbers: past the old 4:3 edges, and through
 * doorways, whole pieces of the level were missing and the sky showed
 * through the walls.
 *
 * The in-game camera is set up in one place, camera_setup(near, far,
 * aspect, fov_degrees). It turns the aspect into the screen's
 * (aspect * width / height), builds the projection from it with
 * build_projection(out, aspect, fovy, near, far), and stores tan(fov/2) at
 * camera+0x31C and aspect * tan(fov/2) -- the horizontal half-width the
 * culling uses -- at camera+0x320. Widening the aspect argument on the
 * way in widens both, so what is drawn and what is kept agree.
 *
 * Only this camera: the other callers of build_projection are the front
 * end's 3D (character select and the like), which is kept at 4:3.
 *
 * Names like camera_setup are the game's functions by what they do. Where
 * each one is depends on the release: each release's
 * config/<region>/overrides.inc wraps its own with the hooks in this file
 * (see the end of it), so nothing in this file is an address.
 */
/* recompose src/d3d/d3d8_xbox.h */
extern float xbox_D3D8ClaimHorPlus(void);
/* recompose src/hle/hle_menu.h: the title's own menu is up, or play */
extern void hle_window_title_menu(int on);
/* recompose src/d3d/d3d8_xbox.h: XBOX_D3D8_SCISSORS_KEEP 0,
 * _OFF_INBETWEEN 1, _OFF 2 */
extern void xbox_D3D8SetScissorsOff(int mode);
#define TS2_SCISSORS_IN_PLAY 2
/* recompose src/hle/hle_settings.h */
extern int hle_fov(void);
extern void  xbox_D3D8SetWideFrames(int wide);
/* recompose src/kernel/recomp_lockstep.h: the frame, for the logs below */
extern uint32_t recomp_lockstep_tick(void);

#define TS2_MEMF(a) (*(volatile float *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))
#define TS2_MEM32_EARLY(a) (*(volatile uint32_t *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))

/* The factor to multiply the camera's aspect by: 1 when no wider view is
 * wanted, 4/3 for the usual Hor+ 0.75. Claiming it stops the toolkit
 * scaling the register as well, which would widen the view twice. */
static float ts2_camera_widen(void)
{
    static float widen;

    if (widen == 0.0f) {
        float factor = xbox_D3D8ClaimHorPlus();

        widen = (factor > 0.0f && factor != 1.0f) ? 1.0f / factor : 1.0f;
    }
    return widen;
}

/* What the frame now being drawn has run, for the choice below; whether a
 * player was updated in it (ts2_mouse_look), which is play. */
static int g_ts2_frame_camera, g_ts2_frame_front_end, g_ts2_frame_play;

/*
 * The field of view (the toolkit's fov setting, the in-game menu's slider):
 * camera_setup's fourth argument is the vertical field of view in degrees,
 * 60 for a player looking about and less while a scope zooms (logged: 28
 * down to 4 in steps, and back). The player's camera comes from one place
 * (player_caller); its 60 becomes the chosen angle, and anything narrower --
 * a scope -- is left as the game made it, as is every other camera
 * (cutscenes build their own, at other angles).
 */
#define TS2_FOV_DEFAULT 60.0f

/*
 * The first-person weapon at the game's own field of view. With the field of
 * view widened the hands and weapon shrank toward the middle of the screen
 * and the arms showed to the elbow: "the gun just looks like it's floating"
 * (the maintainer, 24 Nov 2026). The weapon pass (view_model, sub_000AF8A0 in the US
 * release, found by the guest stack of its draws) uploads no projection of
 * its own: its pieces upload their transforms alone (c64-c67) and draw with
 * whatever c60-c63 hold, which at the console's one field of view was always
 * the camera's. So ts2_view_model puts the 60-degree projection there for
 * the pass -- the camera's, its x and y scales multiplied by
 * tan(fov/2) / tan(30) -- and the camera's back after it, both through the
 * game's own D3DDevice_SetVertexShaderConstant4: into the push buffer in
 * draw order, and recorded like any of the game's constants, so frame
 * interpolation redraws the in-between frames with them too. The muzzle
 * flashes the pass draws (sub_000AF440) come with it. A scope's narrower
 * view is the game's own and is left alone, and so is a camera the field of
 * view did not change.
 *
 * Before this, a filter rewrote uploads of c60-c67 that carried the widened
 * projection. Those are not the weapon's: they are the pass that builds its
 * own projection (ts2_build_projection's decal_caller) restoring the
 * camera's after itself, and the weapon only sat right on the frames where
 * one came before it -- not at all in others (tick 4600 of the corridor
 * sweep at FOV 80, both pistols drawn small and high).
 */
static int   g_ts2_fov_widened;          /* the player's camera this frame */
static float g_ts2_fov_k;                /* tan(fov/2) / tan(30 degrees) */

extern void sub_001DDEA0(void);          /* D3DDevice_SetVertexShaderConstant4 (US) */

/* Four constant registers from c60 on, set as the game sets them. */
static void ts2_set_c60(const float m[16], float k)
{
    uint32_t buf = (g_esp - 0x1000u) & ~15u, eax = g_eax, ecx = g_ecx, edx = g_edx;
    int r, c;

    /* The game uploads its camera matrix transposed (the shader's rows). */
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++) {
            float v = m[c * 4 + r];
            if ((r == 0 && c == 0) || (r == 1 && c == 1))
                v *= k;
            TS2_MEMF(buf + 4u * (uint32_t)(r * 4 + c)) = v;
        }
    g_ecx = 60;
    g_edx = buf;
    g_esp -= 4;
    TS2_MEM32_EARLY(g_esp) = 0;                  /* return address: none; fastcall, no arguments */
    sub_001DDEA0();
    g_eax = eax;
    g_ecx = ecx;
    g_edx = edx;
}

static void ts2_view_model(void (*view_model)(void))
{
    uint32_t cam = TS2_MEM32_EARLY(0x004B2F60u);
    uint32_t mat = cam ? TS2_MEM32_EARLY(cam + 0x204) : 0;
    float m[16];
    int i;

    if (!g_ts2_fov_widened || !mat) {
        view_model();
        return;
    }
    for (i = 0; i < 16; i++)
        m[i] = TS2_MEMF(mat + 4u * (uint32_t)i);
    ts2_set_c60(m, g_ts2_fov_k);
    view_model();
    {
        uint32_t eax = g_eax;              /* the pass's own result */
        ts2_set_c60(m, 1.0f);
        g_eax = eax;
    }
}

static void ts2_camera_setup(void (*camera_setup)(void), uint32_t player_caller)
{
    float widen = ts2_camera_widen();
    int fov = hle_fov(), fov_set = 0, player = 0;

    if (widen != 1.0f)
        TS2_MEMF(g_esp + 0x0C) *= widen;   /* [esp] is the return address */
    if (player_caller && TS2_MEM32_EARLY(g_esp) == player_caller) {
        player = 1;
        if (fov > 0 && TS2_MEMF(g_esp + 0x10) == TS2_FOV_DEFAULT) {
            TS2_MEMF(g_esp + 0x10) = (float)fov;
            fov_set = fov != (int)TS2_FOV_DEFAULT;
        }
    }
    /* Read before the call, which may pop them (for the log below). */
    uint32_t log_caller = TS2_MEM32_EARLY(g_esp);
    float log_arg = TS2_MEMF(g_esp + 0x0C), log_fovy = TS2_MEMF(g_esp + 0x10);
    camera_setup();
    g_ts2_frame_camera = 1;                /* see ts2_present below */
    if (player) {
        g_ts2_fov_widened = fov_set;
        if (fov_set)
            g_ts2_fov_k = (float)(tan((double)fov * 3.14159265358979 / 360.0) /
                                  0.57735026918962573);
    }
    /* RECOMP_TS2_CAMLOG=1: the aspect each camera ends up with -- the
     * horizontal half-width the game keeps over the vertical one -- each
     * time it changes for a caller, with the frame. 16:9 on screen wants
     * 1.78, 4:3 1.33. */
    {
        static int on = -1, n, lines;
        static struct { uint32_t caller; float aspect; } last[16];
        uint32_t cam;

        if (on < 0)
            on = getenv("RECOMP_TS2_CAMLOG") != NULL;
        cam = on && lines < 200 ? TS2_MEM32_EARLY(0x004B2F60u) : 0;
        if (cam) {
            float t = TS2_MEMF(cam + 0x31C), a = t != 0.0f ? TS2_MEMF(cam + 0x320) / t : 0.0f;
            int i;

            for (i = 0; i < n && last[i].caller != log_caller; i++)
                ;
            if (i == n && n < 16) {
                last[n].caller = log_caller;
                last[n].aspect = -1.0f;
                n++;
            }
            if (i < n && fabsf(last[i].aspect - a) >= 0.01f) {
                last[i].aspect = a;
                lines++;
                fprintf(stderr, "[TS2] camera from 0x%08X: aspect %.3f (arg %.3f, fovy %.1f, "
                        "widen %.3f) at tick %u\n", log_caller, a, log_arg, log_fovy, widen,
                        recomp_lockstep_tick());
            }
        }
    }
}

/*
 * build_projection(out, aspect, fovy, near, far) for everything but the
 * in-game camera, whose aspect camera_setup has already widened: the front
 * end's own 3D -- the character select's model, the menus' figures -- kept
 * its 4:3 projection, so in widescreen it was stretched by 4/3 inside panels
 * the 2D placement keeps in proportion (24 Nov 2026: the character select's
 * Sgt Cortez measured 26% wider by area at 16:9 than at 4:3, the same
 * height). Widening the aspect makes x shrink by 3/4 about the middle of the
 * screen, which is what the squeeze does to the panel around it, so the two
 * stay together. Not while the front end is shown at 4:3 (RECOMP_TS2_MENUS=43).
 * RECOMP_TS2_CAMLOG=1 also logs each caller here once.
 */
static int ts2_menus_wide(void);

static void ts2_build_projection(void (*build_projection)(void), uint32_t camera_caller,
                                 uint32_t decal_caller)
{
    static int camlog = -1;
    uint32_t caller = TS2_MEM32_EARLY(g_esp);
    float widen = ts2_camera_widen();
    int widened = 0, fov;

    if (caller != camera_caller && widen != 1.0f && ts2_menus_wide()) {
        TS2_MEMF(g_esp + 0x08) *= widen;   /* [esp] return, +4 out, +8 aspect */
        widened = 1;
    }
    /* decal_caller (sub_00058510 in the US release) builds a projection of
     * its own each time it draws -- 60 degrees times the camera's zoom
     * (camera +0x324) -- for what it draws over the level: bullet holes,
     * scorch marks, blood. At a widened field of view they sat where they
     * would have at 60 and slid off the walls as the view turned. They get
     * the chosen field of view as the camera does; a scope's narrower one is
     * the game's own and stays. build_projection takes radians (60 degrees
     * arrives as 1.0472, the product of the zoom and a constant). */
    fov = hle_fov();
    if (decal_caller && caller == decal_caller && fov > 0 &&
        fabsf(TS2_MEMF(g_esp + 0x0C) - (float)(TS2_FOV_DEFAULT * 3.14159265358979 / 180.0)) < 1e-4f)
        TS2_MEMF(g_esp + 0x0C) = (float)(fov * 3.14159265358979 / 180.0);   /* +0xC fovy */
    if (camlog < 0)
        camlog = getenv("RECOMP_TS2_CAMLOG") != NULL;
    if (camlog) {
        static uint32_t seen[16];
        static int n;
        int i;

        for (i = 0; i < n && seen[i] != caller; i++)
            ;
        if (i == n && n < 16) {
            seen[n++] = caller;
            fprintf(stderr, "[TS2] projection from 0x%08X: aspect %.3f%s, fovy %.1f, near %g, far %g "
                    "at tick %u\n", caller, TS2_MEMF(g_esp + 0x08), widened ? " (widened)" : "",
                    TS2_MEMF(g_esp + 0x0C), TS2_MEMF(g_esp + 0x10), TS2_MEMF(g_esp + 0x14),
                    recomp_lockstep_tick());
        }
    }
    build_projection();
}

/*
 * The front end at 4:3, if asked (RECOMP_TS2_MENUS=43 below). It is laid
 * out for 4:3 and mixes 3D backdrops with 2D panels; left to the
 * renderer's width guess its pieces juddered between stretched and
 * squeezed as they animated. The placement table below fixes that, and
 * this is the fallback: the front end shown at 4:3 between bars, as the
 * console drew it, and the levels and their cutscenes at 16:9.
 *
 * Which screen a frame belongs to, traced frame by frame through a run:
 *
 *   menus, story level select   in-game camera + front_end_scene
 *   in-engine cutscenes         in-game camera
 *   playing                     in-game camera
 *   loading screens             neither
 *
 * front_end_scene sets up the front end's own 3D scene (it builds a
 * camera of its own). The front end draws its backdrop through the
 * in-game camera as well, hence the pair.
 *
 * present is the game's once-a-frame present (it calls
 * D3DDevice_Swap). After a frame is presented, the next is given the shape
 * the finished one called for: a frame's own draws are not all in yet
 * when it starts, and a screen lasts many frames, so the only cost is one
 * frame at each change, which falls on a fade or a load.
 */
static void ts2_front_end_scene(void (*front_end_scene)(void))
{
    g_ts2_frame_front_end = 1;
    front_end_scene();
}

/*
 * RECOMP_TS2_MENUS / ts2_menus = wide (the default) lays the front end out
 * for 16:9 with the placement table below, so every screen is widescreen;
 * 43 keeps the front end and the loading screens at 4:3 between bars, as
 * above.
 */
extern const char *recomp_config_lookup(const char *env_name, const char *key);

static int ts2_menus_wide(void)
{
    static int wide = -1;

    if (wide < 0) {
        const char *v = recomp_config_lookup("RECOMP_TS2_MENUS", "ts2_menus");

        wide = !(v && (!strcmp(v, "43") || !strcmp(v, "4:3")));
        fprintf(stderr, "[TS2-UI] menus %s (RECOMP_TS2_MENUS=wide|43)\n",
                wide ? "laid out for 16:9" : "at 4:3");
    }
    return wide;
}

/*
 * Frame interpolation (recompose hle_d3d8_interp.c, RECOMP_FRAME_INTERP)
 * blends the matrices in TS2's vertex constants, measured from captures:
 * c60-c63 hold the projection alone, set once or twice a frame; c64-c67
 * the model-view of each object; c68-c75 the second and third matrices of
 * a skinned piece's palette. All affine, rows with (0,0,0,1) last. Said
 * once, at the first present, which is before any level is drawn.
 */
extern void xbox_D3D8SetInterpRegisters(int projection, int affine_first, int affine_count);

/*
 * Online co-op (recompose src/kernel/recomp_lockstep.h): each player has
 * the whole screen, as in GoldenEye's network co-op. Both machines run the
 * whole two-player game, so both must lay it out the same way, and they do:
 * every player's view is laid out as the whole screen, as in one-player play,
 * on both machines (the game itself is then the same on both). Each machine
 * still runs every player's pass, as the game needs, and draws only its own
 * player's: the renderer leaves out every draw and clear made while the
 * game's current viewport is another player's (xbox_D3D8SetDrawFilter).
 *
 * TS2 lays a player's view out with viewport_rect(vp, x0, y0, x1, y1) (USA
 * sub_001B49C0, ts2_viewport_rect below), each frame in player order (player
 * 1, the top half, first), and points its current-viewport word at a
 * player's viewport object for that player's pass. When the game shows a
 * player nothing of their own (a level's fly-by, which both watch), this
 * machine shows what the game shows.
 *
 *   coop_view = own (default) | split          [RECOMP_COOP_VIEW]
 *   RECOMP_TS2_VIEW_PORT=0|1  plays a local game as that player would see it
 *                             online (the layout changes, so a replay of a
 *                             recording made without it can go its own way)
 */
extern int recomp_lockstep_local_guest_port(void);
extern const char *recomp_config_lookup(const char *env_name, const char *key);
extern void xbox_D3D8SetDrawFilter(int (*keep)(void));

static uint32_t g_ts2_current_viewport;     /* the game's current-viewport word */
/* This frame's players, in the order the game lays them out (player 1
 * first): the viewport object current during each player's pass, and
 * whether the game's own layout shows that player at all. */
static struct { uint32_t pass_vp; int visible; } g_ts2_frame_player[2];
static int      g_ts2_frame_players;
static uint32_t g_ts2_other_vp;             /* the other player's: its pass is not drawn */

/* Every player's view laid out as the whole screen: on in an online session
 * unless coop_view = split, the same on every machine in it. */
static int ts2_coop_full_views(void)
{
    static int on = -1;

    if (on < 0) {
        const char *v = recomp_config_lookup("RECOMP_COOP_VIEW", "coop_view");
        const char *t = getenv("RECOMP_TS2_VIEW_PORT");
        on = !(v && strcmp(v, "split") == 0) &&
             (recomp_lockstep_local_guest_port() >= 0 || (t && *t));
    }
    return on;
}

/* This machine's player: online, the session's; for a local check,
 * RECOMP_TS2_VIEW_PORT. -1 when every pass is drawn. */
static int ts2_coop_own_port(void)
{
    static int test_port = -2;
    int port = recomp_lockstep_local_guest_port();

    if (test_port == -2) {
        const char *t = getenv("RECOMP_TS2_VIEW_PORT");
        test_port = t && *t ? atoi(t) : -1;
    }
    if (port < 0)
        port = test_port;
    return port >= 0 && port <= 1 ? port : -1;
}

static int ts2_coop_keep_draw(void)
{
    return !g_ts2_other_vp || TS2_MEM32_EARLY(g_ts2_current_viewport) != g_ts2_other_vp;
}

/*
 * viewport_rect from the places that lay a player's view out: the player's
 * own viewport, every frame (player_caller: the split mid-level), the
 * camera's, every frame of a level's opening (the split sliding in) and when
 * the player takes control (camera_callers), and at a level's setup
 * (setup_callers). A rectangle that is part
 * of the screen becomes the whole of it; an empty one stays empty, since the
 * game shows that player nothing (in a level's intro player 2's camera's is
 * empty and both players watch player 1's fly-by), and so does a whole one.
 */
/* The scissors (ts2_present): the mode set, and whether a player's view in
 * this frame is only part of the frame. */
static int g_ts2_scissor_mode = -1, g_ts2_frame_partial;

static void ts2_views_partial(void)
{
    g_ts2_frame_partial = 1;
    if (g_ts2_scissor_mode != 0) {
        g_ts2_scissor_mode = 0;
        xbox_D3D8SetScissorsOff(0);
    }
}

static int ts2_caller_in(uint32_t from, const uint32_t *list, int n)
{
    int i;

    for (i = 0; i < n; i++)
        if (list[i] == from)
            return 1;
    return 0;
}

static void ts2_viewport_rect(void (*viewport_rect)(void), uint32_t player_caller,
                              const uint32_t *camera_callers, int camera_count,
                              const uint32_t *setup_callers, int setup_count,
                              uint32_t current_viewport)
{
    uint32_t from = TS2_MEM32_EARLY(g_esp);     /* the return address: who lays it out */
    int camera_caller = ts2_caller_in(from, camera_callers, camera_count);

    if (ts2_coop_full_views() && (from == player_caller || camera_caller ||
                                  ts2_caller_in(from, setup_callers, setup_count))) {
        static int said;
        int x0 = (int)TS2_MEM32_EARLY(g_esp + 8), y0 = (int)TS2_MEM32_EARLY(g_esp + 12);
        int x1 = (int)TS2_MEM32_EARLY(g_esp + 16), y1 = (int)TS2_MEM32_EARLY(g_esp + 20);
        int visible = x1 - x0 >= 2 && y1 - y0 >= 2;

        if (!said++) {
            g_ts2_current_viewport = current_viewport;
            if (ts2_coop_own_port() >= 0)
                xbox_D3D8SetDrawFilter(ts2_coop_keep_draw);
            fprintf(stderr, "[TS2] online co-op: every player's view laid out as the whole "
                    "screen%s\n", ts2_coop_own_port() >= 0 ? "; only this player's drawn" : "");
        }
        if (from == player_caller && g_ts2_frame_players < 2) {
            g_ts2_frame_player[g_ts2_frame_players].pass_vp = TS2_MEM32_EARLY(current_viewport);
            g_ts2_frame_player[g_ts2_frame_players].visible = visible;
            g_ts2_frame_players++;
        } else if (camera_caller) {
            /* In a level's opening a player's own rectangle can be whole
             * while the camera's is empty: the camera's says whether the
             * game shows that player anything yet. */
            uint32_t vp = TS2_MEM32_EARLY(g_esp + 4);
            int i;

            for (i = 0; i < g_ts2_frame_players; i++)
                if (g_ts2_frame_player[i].pass_vp == vp)
                    g_ts2_frame_player[i].visible &= visible;
        }
        if (visible) {
            TS2_MEM32_EARLY(g_esp + 8) = 0;        /* x0 */
            TS2_MEM32_EARLY(g_esp + 12) = 0;       /* y0 */
            TS2_MEM32_EARLY(g_esp + 16) = 639;     /* x1 */
            TS2_MEM32_EARLY(g_esp + 20) = 479;     /* y1: the whole 640x480 frame */
        }
    }
    /* A player's or camera's view that is part of the frame -- a split
     * screen -- is kept to its rectangle with a scissor as well: the
     * scissors go back on at once (ts2_present). (The letterboxed end of a
     * match keeps a whole view and letterboxes with a scissor band, which
     * Recompose keeps: xbox_D3D8SetScissorsOff.) */
    {
        int x0 = (int)TS2_MEM32_EARLY(g_esp + 8), y0 = (int)TS2_MEM32_EARLY(g_esp + 12);
        int x1 = (int)TS2_MEM32_EARLY(g_esp + 16), y1 = (int)TS2_MEM32_EARLY(g_esp + 20);
        static int log = -1, said;

        /* RECOMP_TS2_VPLOG=<from tick>: the players' and cameras' view
         * rectangles from that frame on, 300 lines. */
        if (log < 0) {
            const char *v = getenv("RECOMP_TS2_VPLOG");
            log = v ? atoi(v) : -2;
        }
        if (log >= 0 && said < 300 && recomp_lockstep_tick() >= (uint32_t)log &&
            (from == player_caller || camera_caller || ts2_caller_in(from, setup_callers, setup_count))) {
            said++;
            fprintf(stderr, "[TS2-VP] tick %u from 0x%08X (%s) %d,%d-%d,%d\n", recomp_lockstep_tick(),
                    from, from == player_caller ? "player" : camera_caller ? "camera"
                    : "setup", x0, y0, x1, y1);
        }
        if ((from == player_caller || camera_caller) && x1 - x0 >= 2 && y1 - y0 >= 2 &&
            !(x0 <= 0 && y0 <= 0 && x1 >= 639 && y1 >= 479))
            ts2_views_partial();
    }
    viewport_rect();
}

/*
 * Mouse look as a mouse (recompose input_bindings.h, native mouse look): the
 * mouse turns the player by an angle in proportion to how far it moved, with
 * none of the stick's ramp, dead zone or top speed in the way -- what a PC
 * shooter does. The game reads the player's sticks once a player a frame
 * (sub_00148160, config/<region>/overrides.inc); after that read, the
 * player's yaw and pitch (degrees) are turned by the mouse's look for that
 * player's controller, and the game's own turning by the stick, if any, adds
 * to it. recomp_input_look gives the latched look online, so both machines
 * turn the joiner's player alike, and nothing at all to a controller with no
 * mouse.
 *
 * Directions, measured: the yaw grows turning left and is kept in [0, 360)
 * as the game keeps it (2.33 -> 359.67 turning right); a positive pitch looks
 * up (+40 shows the ceiling) and the game keeps it within +-40. The mouse
 * goes the PC way -- forward looks up -- whatever the profile's Inverse Look
 * (on by default, so the stick is a flight stick); the toolkit's own
 * mouse_invert turns it over for a player who wants that.
 *
 *   RECOMP_TS2_LOOKLOG=<n>  the first n turns, with the yaw the game kept
 */
extern int recomp_input_look(unsigned port, float *dx_deg, float *dy_deg);

/*
 * A PC shooter's number keys and wheel (recompose input_bindings.h).
 *
 * TS2 cycles a player's weapons in one fixed order: the game's own table of
 * all 41 (USA default.xbe, file offset 0x2BABC4, 4 bytes each), then 0 (bare
 * hands). The arcade's weapons tapped through with the d-pad came in that
 * order (24 Nov 2026), and story Siberia's sniper rifle (11) and pistol (36)
 * too, 25 Nov 2026 -- the arcade has neither, and a list measured there
 * left them out, so a number key skipped them. A number key picks the n-th
 * weapon the player owns in that order -- 1 the first, as a PC shooter's
 * slots go -- through the game's own switch (the wanted weapon, as when one
 * is picked up), from the number key as latched for the frame, so online
 * both machines switch alike. A weapon the game will not take (out of ammo)
 * it switches back from, as it does for one picked up.
 *
 * The wheel: aiming (right mouse, which toggles it) a weapon that zooms, it
 * zooms in (away) and out (towards), as the d-pad up and down do; otherwise
 * it swaps weapons, as the d-pad left and right do. A weapon that zooms is
 * one whose aim narrows the camera: the sniper rifles (story 11, arcade 12)
 * and 16 and 31 do, the rest leave it as it is. Asked of the game rather
 * than a list of ids, which had only the arcade's and so missed the story's
 * sniper rifle (the maintainer, 25 Nov 2026: the wheel did not zoom).
 */
extern int recomp_input_number_key(unsigned port);
/* recompose XBOX_GAMEPAD, as far as this needs it */
typedef struct { uint16_t wButtons; uint8_t bAnalogButtons[8]; int16_t sThumb[4]; } Ts2Gamepad;
extern void recomp_bindings_set_wheel_filter(void (*fn)(int wheel, Ts2Gamepad *pad));

static const uint8_t k_ts2_weapon_order[] = {
    1, 2, 5, 6, 3, 4, 7, 8, 37, 12, 11, 13, 32, 33, 9, 15, 16, 28, 29, 18,
    21, 17, 22, 30, 31, 10, 23, 19, 20, 24, 25, 26, 27, 14, 34, 35, 38, 36, 39, 40,
    41
};
static volatile int g_ts2_p1_zoom;          /* controller 1 aims a weapon that zooms */

static void ts2_wheel_filter(int wheel, Ts2Gamepad *pad)
{
    if (!wheel)
        return;
    if (g_ts2_p1_zoom)
        pad->wButtons |= wheel > 0 ? 0x0001 : 0x0002;   /* d-pad up: in; down: out */
    else
        pad->wButtons |= wheel > 0 ? 0x0004 : 0x0008;   /* d-pad left, right: swap */
}

/* Whether controller 1's player aims a weapon that zooms: aiming (the aim
 * word, set by the player update each frame) with the camera narrower than
 * it was the last time the player was not aiming. Read each frame the player
 * is updated; the wheel acts on it as the frame's pad is sampled, and that
 * pad is what is latched, so online every machine acts on the same one. */
static void ts2_zoom_state(uint32_t ctx)
{
    static float unaimed;                   /* tan(fov/2) when last not aiming */
    uint32_t cam = TS2_MEM32_EARLY(0x004B2F60u);
    float t = cam >= 0x80000000u && cam < 0x84000000u ? TS2_MEMF(cam + 0x31C) : 0.0f;
    int aimed = TS2_MEM32_EARLY(ctx + 0x884) != 0u;

    if (!(t > 0.0f && t < 100.0f)) {
        g_ts2_p1_zoom = 0;
        return;
    }
    if (!aimed)
        unaimed = t;
    g_ts2_p1_zoom = aimed && unaimed > 0.0f && t < unaimed * 0.95f;
}

/* The player's weapons (char+0x124), or 0. */
static uint32_t ts2_player_weapons(uint32_t ctx)
{
    uint32_t chr = TS2_MEM32_EARLY(ctx + 0x1BC), pw;

    if (chr < 0x80000000u || chr >= 0x84000000u)
        return 0;
    pw = TS2_MEM32_EARLY(chr + 0x124);
    return pw >= 0x80000000u && pw < 0x84000000u ? pw : 0;
}

static uint32_t g_ts2_p1_ctx;               /* controller 1's player context */

static void ts2_weapon_keys(uint32_t ctx, uint32_t port)
{
    uint32_t pw = ts2_player_weapons(ctx);
    int n = recomp_input_number_key(port), seen = 0;
    size_t i;

    if (port == 0u) {
        g_ts2_p1_ctx = ctx;
        ts2_zoom_state(ctx);
    }
    if (!pw)
        return;
    if (n <= 0)
        return;
    for (i = 0; i < sizeof k_ts2_weapon_order; i++) {
        uint32_t id = k_ts2_weapon_order[i];

        if (TS2_MEM32_EARLY(pw + 0x984 + 4u * id) && ++seen == n) {
            TS2_MEM32_EARLY(pw + 0xC8) = id;
            return;
        }
    }
}

#define TS2_PITCH_LIMIT 40.0f

/* A controller whose mouse has turned its player: from then on that player
 * plays with a mouse (ts2_look_spring). Decided from the look the game was
 * given, which online is the latched one, so every machine decides alike. */
static unsigned char g_ts2_mouse_player[4];

/* The player being updated and the controller it reads, or 0. */
static int ts2_look_player(uint32_t current_player, uint32_t player_controller,
                           uint32_t *ctx_out, uint32_t *port_out)
{
    uint32_t ctx = TS2_MEM32_EARLY(current_player), player, port;

    if (ctx < 0x10000u || ctx >= 0x84000000u || (ctx & 3u))
        return 0;
    player = TS2_MEM32_EARLY(ctx);
    if (player > 3u)
        return 0;
    port = TS2_MEM32_EARLY(player_controller + player * 4u);
    if (port > 3u)
        return 0;
    *ctx_out = ctx;
    *port_out = port;
    return 1;
}

/*
 * A test that plays the game (RECOMP_TS2_SWEEP=<script file>), for finding
 * what goes wrong in the picture while a player turns fast, fires and
 * switches weapons: it moves controller 1's player, hands it weapons, keeps
 * it alive and turns it as a mouse would, by lockstep tick, so a run with
 * RECOMP_LOCKSTEP=1 does the same at the same frames every time. Nothing of
 * it runs without the variable. One step a line ('#' starts a comment):
 *
 *   give <tick> <weapon id> ...           own these weapons, every ammo full
 *   look <from> <to> <yaw> <pitch>        turn by that much a frame (degrees;
 *                                         a positive yaw turns right)
 *   swing <from> <to> <deg> <frames>      turn right <deg> a frame for
 *                                         <frames> frames, then back, again
 *   weapon <tick> <weapon id>             switch to that weapon (the game's own
 *                                         switch, as when one is picked up)
 *   god <from> <to>                       health kept full
 *   pin <from> <to>                       kept where it stood at <from> (the
 *                                         bots' shots push a player about)
 *   log <file>                            each frame of play: tick, position,
 *                                         yaw, pitch, weapon, ammo, health
 *
 * Where the player is comes from the match: under lockstep with the same
 * menu script it starts at the same place every time (Mexican Mission's
 * Arcade script in the docs: inside the mission, in the cloister). Writing a
 * new position does not move it there: the game keeps which room the
 * player is in apart from the position, so a player written into another
 * room stood on the old room's floor and saw almost nothing of the level.
 *
 * The player, found by logging and memory dumps of an Arcade match (USA, 24
 * Nov 2026): the player context (0x00497100 while it is updated) holds the
 * yaw and pitch (+0x148, +0x14C) and copies of the position (+0xF0 the feet,
 * +0xFC the eyes); +0x1BC is its character, which holds the position
 * (+0x58, again at +0xA0), health (+0x19C, its most +0x1A0) and at +0x124
 * the player's weapons: the weapon in hand (+0xC8), one word a weapon id
 * for each weapon owned (+0x984) and the ammo of each kind (+0xA2C; 1 is
 * pistol ammo, 6 shotgun shells). A match's five weapons are a count and
 * five ids (Mexican Mission's Recommended: 6, 32, 22, 13, 20).
 */
#define TS2_SWEEP_MAX 512
enum { TS2_SW_GIVE, TS2_SW_LOOK, TS2_SW_SWING, TS2_SW_GOD, TS2_SW_PIN, TS2_SW_WEAPON };
typedef struct { int kind; uint32_t from, to; float v[8]; int n; } Ts2SweepStep;
static Ts2SweepStep g_ts2_sweep[TS2_SWEEP_MAX];
static int g_ts2_sweep_n = -1;
static FILE *g_ts2_sweep_log;

static void ts2_sweep_load(void)
{
    const char *path = getenv("RECOMP_TS2_SWEEP");
    char line[512];
    FILE *f;

    g_ts2_sweep_n = 0;
    if (!path || !*path || !(f = fopen(path, "r")))
        return;
    while (fgets(line, sizeof line, f) && g_ts2_sweep_n < TS2_SWEEP_MAX) {
        Ts2SweepStep *s = &g_ts2_sweep[g_ts2_sweep_n];
        char word[16], *p = line, *end;
        unsigned a = 0, b = 0;
        int used = 0;

        if (sscanf(p, "%15s%n", word, &used) != 1 || word[0] == '#')
            continue;
        p += used;
        memset(s, 0, sizeof *s);
        if (!strcmp(word, "log")) {
            char file[400];
            if (sscanf(p, " %399[^\r\n]", file) == 1 && !g_ts2_sweep_log)
                g_ts2_sweep_log = fopen(file, "w");
            if (g_ts2_sweep_log)
                fprintf(g_ts2_sweep_log, "tick,x,y,z,yaw,pitch,wanted,held,ammo,health,fovy,aim\n");
            continue;
        }
        if (!strcmp(word, "give") || !strcmp(word, "weapon")) {
            s->kind = word[0] == 'g' ? TS2_SW_GIVE : TS2_SW_WEAPON;
            a = (unsigned)strtoul(p, &end, 10);
            b = a;
        } else {
            s->kind = !strcmp(word, "look") ? TS2_SW_LOOK : !strcmp(word, "swing") ? TS2_SW_SWING
                    : !strcmp(word, "god") ? TS2_SW_GOD : !strcmp(word, "pin") ? TS2_SW_PIN : -1;
            if (s->kind < 0)
                continue;
            a = (unsigned)strtoul(p, &end, 10);
            b = (unsigned)strtoul(end, &end, 10);
        }
        s->from = a;
        s->to = b;
        for (p = end; s->n < 8; s->n++) {
            float x = strtof(p, &end);
            if (end == p)
                break;
            s->v[s->n] = x;
            p = end;
        }
        g_ts2_sweep_n++;
    }
    fclose(f);
    fprintf(stderr, "[TS2] sweep test: %d steps from %s\n", g_ts2_sweep_n, path);
}

/* The steps due this frame for controller 1's player; the turn it asks for,
 * in the mouse's terms (positive x turns right, positive y looks down). */
static int ts2_sweep(uint32_t ctx, uint32_t port, float *dx, float *dy)
{
    static uint32_t last_tick = ~0u;
    uint32_t tick = recomp_lockstep_tick(), chr, pw;
    int i, turned = 0;

    *dx = *dy = 0.0f;
    if (g_ts2_sweep_n < 0)
        ts2_sweep_load();
    if (!g_ts2_sweep_n || port != 0u || tick == last_tick)
        return 0;
    last_tick = tick;
    chr = TS2_MEM32_EARLY(ctx + 0x1BC);
    if (chr < 0x80000000u || chr >= 0x84000000u)
        return 0;
    pw = TS2_MEM32_EARLY(chr + 0x124);
    if (pw < 0x80000000u || pw >= 0x84000000u)
        pw = 0;
    for (i = 0; i < g_ts2_sweep_n; i++) {
        const Ts2SweepStep *s = &g_ts2_sweep[i];

        if (tick < s->from || tick > s->to)
            continue;
        switch (s->kind) {
        case TS2_SW_GIVE:
            if (pw) {
                int k;
                for (k = 0; k < s->n; k++)
                    if (s->v[k] >= 0.0f && s->v[k] < 64.0f)
                        TS2_MEM32_EARLY(pw + 0x984 + 4u * (uint32_t)s->v[k]) = 1;
                for (k = 1; k <= 22; k++)
                    TS2_MEM32_EARLY(pw + 0xA2C + 4u * (uint32_t)k) = 200;
                fprintf(stderr, "[TS2] sweep: tick %u, %d weapons given\n", tick, s->n);
            }
            break;
        case TS2_SW_LOOK:
            *dx += s->v[0];
            *dy -= s->v[1];
            turned = 1;
            break;
        case TS2_SW_SWING:
            if (s->n >= 2 && s->v[1] >= 1.0f) {
                uint32_t leg = (tick - s->from) / (uint32_t)s->v[1];
                *dx += (leg & 1u) ? -s->v[0] : s->v[0];
                turned = 1;
            }
            break;
        case TS2_SW_WEAPON:
            if (pw && s->n >= 1)
                TS2_MEM32_EARLY(pw + 0xC8) = (uint32_t)s->v[0];
            break;
        case TS2_SW_GOD:
            /* Well over full: an explosion takes more than a full bar in
             * one frame (the player's own mines killed it at full). */
            TS2_MEMF(chr + 0x19C) = TS2_MEMF(chr + 0x1A0) * 50.0f;
            break;
        case TS2_SW_PIN: {
            /* Within the room it starts in, so the room the game keeps
             * stays right (see above). */
            Ts2SweepStep *w = &g_ts2_sweep[i];
            if (tick == s->from) {
                w->v[0] = TS2_MEMF(chr + 0x58);
                w->v[1] = TS2_MEMF(chr + 0x5C);
                w->v[2] = TS2_MEMF(chr + 0x60);
                w->n = 3;
            } else if (w->n == 3 &&
                       fabsf(TS2_MEMF(chr + 0x58) - w->v[0]) + fabsf(TS2_MEMF(chr + 0x60) - w->v[2]) < 2.0f) {
                /* (not after a respawn somewhere else) */
                TS2_MEMF(chr + 0x58) = TS2_MEMF(chr + 0xA0) = TS2_MEMF(ctx + 0xF0) = w->v[0];
                TS2_MEMF(chr + 0x5C) = TS2_MEMF(chr + 0xA4) = TS2_MEMF(ctx + 0xF4) = w->v[1];
                TS2_MEMF(chr + 0x60) = TS2_MEMF(chr + 0xA8) = TS2_MEMF(ctx + 0xF8) = w->v[2];
                TS2_MEMF(ctx + 0xFC) = w->v[0];
                TS2_MEMF(ctx + 0x104) = w->v[2];
            }
            break;
        }
        }
    }
    if (g_ts2_sweep_log) {
        int ammo = 0, k;

        for (k = 1; pw && k <= 22; k++)
            ammo += (int)TS2_MEM32_EARLY(pw + 0xA2C + 4u * (uint32_t)k);
        uint32_t cam = TS2_MEM32_EARLY(0x004B2F60u);
        float t = cam ? TS2_MEMF(cam + 0x31C) : 0.0f;

        fprintf(g_ts2_sweep_log, "%u,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%d,%d,%.3f,%.2f,%u\n", tick,
                TS2_MEMF(chr + 0x58), TS2_MEMF(chr + 0x5C), TS2_MEMF(chr + 0x60),
                TS2_MEMF(ctx + 0x148), TS2_MEMF(ctx + 0x14C),
                pw ? (int)TS2_MEM32_EARLY(pw + 0xC8) : -1,
                pw ? (int)TS2_MEM32_EARLY(pw + 0xCC) : -1, ammo, TS2_MEMF(chr + 0x19C),
                t > 0.0f ? 2.0 * atan((double)t) * 57.29578 : 0.0, TS2_MEM32_EARLY(ctx + 0x884));
        fflush(g_ts2_sweep_log);
    }
    return turned;
}

static void ts2_mouse_look(uint32_t current_player, uint32_t player_controller)
{
    static int log_left = -1;
    static float logged_yaw;
    static int log_pending;
    uint32_t ctx, port;
    float dx, dy, yaw, pitch, sx, sy;
    int scripted;

    if (log_left < 0) {
        const char *v = getenv("RECOMP_TS2_LOOKLOG");
        log_left = v && *v ? atoi(v) : 0;
    }
    if (!ts2_look_player(current_player, player_controller, &ctx, &port))
        return;
    if (log_pending && port == 0u) {
        fprintf(stderr, "[TS2-LOOK]   the next frame starts at yaw %.3f (set %.3f)\n",
                TS2_MEMF(ctx + 0x148), logged_yaw);
        log_pending = 0;
    }
    g_ts2_frame_play = 1;                  /* a player was updated: play (ts2_present) */
    ts2_weapon_keys(ctx, port);
    scripted = ts2_sweep(ctx, port, &sx, &sy);
    if (!recomp_input_look(port, &dx, &dy) && !scripted)
        return;
    dx += sx;
    dy += sy;
    if (!g_ts2_mouse_player[port]) {
        g_ts2_mouse_player[port] = 1;
        fprintf(stderr, "[TS2] controller %u plays with a mouse: its Auto Lookahead is off\n",
                port + 1u);
    }
    yaw = TS2_MEMF(ctx + 0x148) - dx;
    while (yaw >= 360.0f)
        yaw -= 360.0f;
    while (yaw < 0.0f)
        yaw += 360.0f;
    pitch = TS2_MEMF(ctx + 0x14C) - dy;     /* dy is down the screen */
    if (pitch > TS2_PITCH_LIMIT)
        pitch = TS2_PITCH_LIMIT;
    if (pitch < -TS2_PITCH_LIMIT)
        pitch = -TS2_PITCH_LIMIT;
    if (log_left > 0) {
        log_left--;
        fprintf(stderr, "[TS2-LOOK] player %u controller %u: %+.3f,%+.3f deg, yaw %.3f -> %.3f, "
                "pitch %.3f -> %.3f\n", TS2_MEM32_EARLY(ctx), port, dx, dy,
                TS2_MEMF(ctx + 0x148), yaw, TS2_MEMF(ctx + 0x14C), pitch);
        logged_yaw = yaw;
        log_pending = port == 0u;
    }
    TS2_MEMF(ctx + 0x148) = yaw;
    TS2_MEMF(ctx + 0x14C) = pitch;
}

/*
 * The aiming crosshair always on for a mouse player (recompose's crosshair
 * setting, Esc menu > Mouse). The HUD's crosshair (USA sub_000C83B0, drawn
 * at 0x000C87EC through the 2D sprite call 0x001B75E0) is skipped while the
 * player's aim word (+0x884) is 0; the player update sets that word each
 * frame, before it reads the sticks, from whether the player aims. For a
 * mouse player not aiming it is set for this call and put back after, so
 * the crosshair is drawn as it is while aiming: the weapon's own, at the
 * aim offset (+0x894, +0x898), which is 0 -- the middle -- when not aiming.
 * Controller 1's player only (its context, from the player update).
 */
extern int hle_crosshair_always(void);

static void ts2_crosshair(void (*crosshair)(void))
{
    uint32_t ctx = TS2_MEM32_EARLY(0x00497100u);

    if (ctx && ctx == g_ts2_p1_ctx && g_ts2_mouse_player[0] && hle_crosshair_always() &&
        TS2_MEM32_EARLY(ctx + 0x884) == 0u) {
        TS2_MEM32_EARLY(ctx + 0x884) = 1u;
        crosshair();
        TS2_MEM32_EARLY(ctx + 0x884) = 0u;
        return;
    }
    crosshair();
}

/*
 * No look-spring with a mouse. The profile's Auto Lookahead (Preferences, on
 * by default) levels the view while the player walks with no look input:
 * the look step (sub_00148A60) takes 5% of the pitch a frame when the look
 * state (+0x150) is 2 and bit 8 of byte 2 of the profile's preferences (the
 * pointer at +0x14) is set. Right for a stick, which springs back to the
 * middle; wrong for a mouse, which stays where it was put. For a mouse
 * player the bit is cleared while that step runs and put back straight
 * after, so the profile -- and what the game saves of it -- is untouched,
 * and a pad player in the same game keeps the lookahead.
 */
static void ts2_look_spring(void (*look_step)(void), uint32_t current_player,
                            uint32_t player_controller)
{
    uint32_t ctx, port, prefs = 0;
    uint8_t was = 0;

    if (ts2_look_player(current_player, player_controller, &ctx, &port) &&
        g_ts2_mouse_player[port]) {
        prefs = TS2_MEM32_EARLY(ctx + 0x14);
        if (prefs < 0x10000u || prefs >= 0x84000000u)
            prefs = 0;
    }
    if (prefs) {
        volatile uint8_t *b = (volatile uint8_t *)((uintptr_t)(prefs + 2u) + g_xbox_mem_offset);

        was = *b;
        *b = (uint8_t)(was & ~8u);
        look_step();
        *b = was;
        return;
    }
    look_step();
}

/* At the end of a frame: whose pass the next frame leaves undrawn. */
static void ts2_coop_frame_done(void)
{
    int own = ts2_coop_own_port();

    /* The other player's pass is left out only when the game shows this
     * player a view of their own; otherwise this machine shows what the game
     * shows (both players watching one fly-by, say). */
    g_ts2_other_vp = (own >= 0 && g_ts2_frame_players == 2 && g_ts2_frame_player[own].visible)
                     ? g_ts2_frame_player[1 - own].pass_vp : 0u;
    g_ts2_frame_players = 0;
}

static void ts2_present(void (*present)(void))
{
    static int interp_said;

    if (!interp_said) {
        interp_said = 1;
        xbox_D3D8SetInterpRegisters(60, 64, 12);
        recomp_bindings_set_wheel_filter(ts2_wheel_filter);
    }
    present();
    xbox_D3D8SetWideFrames(ts2_menus_wide() ||
                           (g_ts2_frame_camera && !g_ts2_frame_front_end));
    ts2_coop_frame_done();
    /* A mouse cursor in the game's own menus (recompose hle_window_title_menu):
     * once no player has been updated for a quarter of a second -- the front
     * end, the pause menu, a level's results -- the pointer is shown and the
     * mouse works the menu (left A, right B, wheel up and down); the first
     * frame of play takes the pointer back for mouse look. */
    {
        static int quiet = 1000, shown = -1;
        int menu;

        quiet = g_ts2_frame_play ? 0 : quiet < 1000 ? quiet + 1 : quiet;
        menu = quiet >= 15;
        if (menu != shown) {
            shown = menu;
            hle_window_title_menu(menu);
        }
    }
    /* TS2 clips each room it sees through a doorway, and the sky through it,
     * to the doorway's rectangle on screen; in play that only spares drawing
     * (its frames are the same without them), and the rectangles cut slabs
     * of the level out of in-between frames while the player walks and
     * turns, and leave flickering hairlines of sky and sand at 5x (recompose
     * xbox_D3D8SetScissorsOff). The front end's list boxes and character
     * select need theirs, and so does a view that is only part of the frame
     * (a split screen, the letterboxed end of a match: ts2_viewport_rect),
     * which is kept to its rectangle with one: off only for a frame of play
     * whose every player view is the whole frame. */
    {
        int want = g_ts2_frame_play && !g_ts2_frame_partial ? TS2_SCISSORS_IN_PLAY : 0;

        if (want != g_ts2_scissor_mode) {
            g_ts2_scissor_mode = want;
            xbox_D3D8SetScissorsOff(want);
        }
    }
    g_ts2_frame_camera = g_ts2_frame_front_end = g_ts2_frame_play = g_ts2_frame_partial = 0;
}

/* ── TimeSplitters 2: where each piece of 2D goes in widescreen ── */

/*
 * TimeSplitters 2 has no 16:9 mode. Its 2D -- menus, HUD, text, backdrops --
 * is positioned on the CPU in 640x480 pixels, and in widescreen the renderer
 * squeezes it back to 4:3 so the 16:9 stretch leaves it in proportion. Which
 * pieces should instead span the picture (a backdrop, a fade) or sit at an
 * edge (a HUD corner) the renderer can only guess from the vertices, and the
 * guess changes as things animate: the menu header juddered between the two.
 *
 * The code that drew a piece says what it is, the same way every frame. All
 * of the game's 2D reaches the GPU through one call, reserve(primitive,
 * format, ?, count), which reserves vertices in the engine's batch for the
 * caller to fill; flush sends the batch to DrawVertices. So:
 *
 *   - the reservation is wrapped, and reads its caller from the guest stack
 *     (a lifted call pushes the real return address first);
 *   - the engine's shared drawing functions above it are wrapped too, so a
 *     piece drawn through one is credited to the UI code that called it --
 *     the *site* is the caller of the outermost wrapped function;
 *   - k_ts2_ui_places says where each known site goes; unknown ones
 *     are left to the renderer (AUTO), exactly as before;
 *   - a reservation whose placement differs from the batch's flushes the
 *     batch first; the renderer is given the batch's placement as soon as
 *     anything is queued (the engine draws the batch by more than one way),
 *     and flush resets it once the batch is drawn, so a draw that
 *     never went through the batch (the glow passes, a movie) does not
 *     inherit a menu's placement.
 *
 * All wrapping, not replacing (manual_scan.py: extern ..._gen), so the lifted
 * bodies still do the work. Without widescreen nothing here changes a draw.
 *
 *   RECOMP_TS2_UI_SITES=1       flush at every site change and tag each batch
 *                               with its site, and print each site's chain
 *                               the first time it draws; with the renderer's
 *                               RECOMP_D3D8_2D_TAGS=1 that gives each site's
 *                               extent. How the table is built.
 *   RECOMP_TS2_UI_PLACE=<list>  site=placement pairs, comma separated, over
 *                               the table: 0008A0C1=stretch,000AB123=left
 *   RECOMP_TS2_UI_DEFAULT=<p>   placement for sites not in the table (auto)
 */

enum { TS2_UI_AUTO = 0, TS2_UI_STRETCH, TS2_UI_CENTRE, TS2_UI_LEFT, TS2_UI_RIGHT,
       TS2_UI_SIDE };

/* recompose src/hle/hle_d3d8_record.h: xbox_D3D8SetTwoDPlacement, recorded in
 * frame captures so a capture replays with these placements. Same values
 * as XBOX_D3D8_2D_*. */
extern void host_SetTwoDPlacement(int placement, uint32_t tag);
extern int  recomp_config_bool(const char *env_name, const char *key, int fallback);

typedef struct Ts2UiPlace { uint32_t site; int placement; } Ts2UiPlace;

/* Where the game draws what: each release's own table, in its
 * config/<region>/overrides.inc. Sites are return addresses in the game's
 * UI code, so they differ between releases. Ends at site 0.
 *
 * Built from the front end, screen by screen: frames captured with
 * RECOMP_TS2_UI_SITES=1, each site drawn alone and each left out with
 * d3d8_replay --each-tag / --each-tag-hidden, and the table tried on the
 * captures with --place before it went in. The rule: whatever covers
 * the screen spans the picture, the side decorations and the header's
 * left and right ends go to the edges of it, and everything a player
 * reads stays in proportion in the middle. A full-screen pass left to the
 * renderer's width guess was sometimes kept at 4:3, and its edge showed
 * as a seam down both old borders on every screen. */
extern const Ts2UiPlace k_ts2_ui_places[];

static Ts2UiPlace g_ts2_ui_extra[64];   /* RECOMP_TS2_UI_PLACE */
static int        g_ts2_ui_extra_count;
static int        g_ts2_ui_default = TS2_UI_AUTO;
static int        g_ts2_ui_mode = -1;   /* 0 off, 1 placing, 2 placing and tagging sites */

/* The batch: what is queued in it came from this site, with this placement. */
static int      g_ts2_batch_place = TS2_UI_AUTO;
static uint32_t g_ts2_batch_site;

/* The placement the renderer has now, so it is only told of changes (each
 * one is a chunk in a frame capture). */
static int      g_ts2_host_place = -1;
static uint32_t g_ts2_host_tag;
/* Set while a reservation flushes ahead of itself: the flush must not reset
 * the renderer's placement then (ts2_ui_reserve). */
static int      g_ts2_keep_host;

static void ts2_ui_host_place(int place, uint32_t tag)
{
    if (place == g_ts2_host_place && tag == g_ts2_host_tag)
        return;
    g_ts2_host_place = place;
    g_ts2_host_tag = tag;
    host_SetTwoDPlacement(place, tag);
}

/* The callers of the wrapped drawing functions now running, outermost first. */
static RECOMP_MANUAL_TLS uint32_t g_ts2_chain[8];
static RECOMP_MANUAL_TLS int      g_ts2_depth;

#define TS2_MEM32(a) (*(volatile uint32_t *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))

static int ts2_ui_parse_place(const char *s)
{
    if (!strncmp(s, "stretch", 7)) return TS2_UI_STRETCH;
    if (!strncmp(s, "centre", 6) || !strncmp(s, "center", 6)) return TS2_UI_CENTRE;
    if (!strncmp(s, "left", 4)) return TS2_UI_LEFT;
    if (!strncmp(s, "right", 5)) return TS2_UI_RIGHT;
    if (!strncmp(s, "side", 4)) return TS2_UI_SIDE;
    return TS2_UI_AUTO;
}

static int ts2_ui_table_size(void)
{
    int n = 0;

    while (k_ts2_ui_places[n].site)
        n++;
    return n;
}

static int ts2_ui_mode(void)
{
    const char *v;

    if (g_ts2_ui_mode >= 0)
        return g_ts2_ui_mode;
    g_ts2_ui_mode = recomp_config_bool("RECOMP_WIDESCREEN", "widescreen", 0) ? 1 : 0;
    v = getenv("RECOMP_TS2_UI_SITES");
    if (v && *v && strcmp(v, "0") != 0)
        g_ts2_ui_mode = 2;
    v = getenv("RECOMP_TS2_UI_DEFAULT");
    if (v && *v)
        g_ts2_ui_default = ts2_ui_parse_place(v);
    v = getenv("RECOMP_TS2_UI_PLACE");
    while (v && *v && g_ts2_ui_extra_count < (int)(sizeof g_ts2_ui_extra / sizeof g_ts2_ui_extra[0])) {
        char *end = NULL;
        unsigned long site = strtoul(v, &end, 16);

        if (!end || *end != '=')
            break;
        g_ts2_ui_extra[g_ts2_ui_extra_count].site = (uint32_t)site;
        g_ts2_ui_extra[g_ts2_ui_extra_count].placement = ts2_ui_parse_place(end + 1);
        g_ts2_ui_extra_count++;
        v = strchr(end, ',');
        if (v)
            v++;
    }
    if (g_ts2_ui_mode)
        fprintf(stderr, "[TS2-UI] 2D placement by call site: %d table entries, %d from "
                "RECOMP_TS2_UI_PLACE%s\n",
                ts2_ui_table_size(),
                g_ts2_ui_extra_count, g_ts2_ui_mode == 2 ? "; tagging sites" : "");
    return g_ts2_ui_mode;
}

static int ts2_ui_place_for(uint32_t site)
{
    int i;

    for (i = 0; i < g_ts2_ui_extra_count; i++)
        if (g_ts2_ui_extra[i].site == site)
            return g_ts2_ui_extra[i].placement;
    for (i = 0; k_ts2_ui_places[i].site; i++)
        if (k_ts2_ui_places[i].site == site)
            return k_ts2_ui_places[i].placement;
    return g_ts2_ui_default;
}

/* Tagging mode: say once which chain a new site came through. */
static void ts2_ui_note_site(uint32_t site, uint32_t leaf)
{
    static uint32_t seen[512];
    static int seen_count;
    int i;

    for (i = 0; i < seen_count; i++)
        if (seen[i] == site)
            return;
    if (seen_count < (int)(sizeof seen / sizeof seen[0]))
        seen[seen_count++] = site;
    RECOMP_DIAG_LOCK();
    fprintf(stderr, "[TS2-UI] site %08X:", site);
    for (i = 0; i < g_ts2_depth && i < 8; i++)
        fprintf(stderr, " %08X ->", g_ts2_chain[i]);
    /* The frame it first drew in, under lockstep, so a replay can dump it. */
    fprintf(stderr, " %08X -> reserve (tick %u%s)\n", leaf, recomp_lockstep_tick(),
            ts2_ui_place_for(site) == TS2_UI_AUTO ? ", not placed" : "");
    RECOMP_DIAG_UNLOCK();
    fflush(stderr);
}

/* Run the batch flush from here. A lifted function returns with `ret`, so
 * it needs a return address on the guest stack to pop. */
static void ts2_ui_flush(void (*flush)(void))
{
    g_esp -= 4;
    TS2_MEM32(g_esp) = 0;
    flush();
}

static void ts2_ui_reserve(void (*reserve)(void), void (*flush)(void))
{
    if (ts2_ui_mode()) {
        uint32_t leaf = TS2_MEM32(g_esp);
        uint32_t site = g_ts2_depth ? g_ts2_chain[0] : leaf;
        int place = ts2_ui_place_for(site);

        int change = place != g_ts2_batch_place || place == TS2_UI_SIDE ||
                     (g_ts2_ui_mode == 2 && site != g_ts2_batch_site);

        if (g_ts2_ui_mode == 2)
            ts2_ui_note_site(site, leaf);
        if (change) {
            /* The queue holds another site's pieces: draw them under their
             * own placement before this one's join it. A SIDE site's pieces
             * are drawn one by one, since the renderer pins each draw to the
             * edge it is nearer and one draw holding both hands' ammo would
             * be pinned to neither. The renderer keeps the old placement
             * through the reservation below (see there). */
            g_ts2_keep_host = 1;
            ts2_ui_flush(flush);
            g_ts2_keep_host = 0;
        }
        /* The engine keeps more than one batch (by format, it seems), and
         * flush does not always draw the one that holds the last pieces:
         * the reservation itself draws it, when the next piece does not fit
         * it, by its own way (a function under reserve calls the draw). So the
         * renderer holds the old batch's placement until that has happened,
         * and takes the new one after, for the pieces now queued -- whose
         * batch may be drawn by either way. Setting the new one first put
         * the right hand's ammo bars, the last piece before the next site,
         * under that site's placement and left them in the 4:3 layout. */
        reserve();
        if (change) {
            g_ts2_batch_place = place;
            g_ts2_batch_site = site;
        }
        ts2_ui_host_place(g_ts2_batch_place,
                          g_ts2_ui_mode == 2 ? g_ts2_batch_site : 0);
        return;
    }
    reserve();
}

static void ts2_ui_batch_flush(void (*flush)(void))
{
    if (g_ts2_ui_mode <= 0) {
        flush();
        return;
    }
    ts2_ui_host_place(g_ts2_batch_place, g_ts2_ui_mode == 2 ? g_ts2_batch_site : 0);
    flush();
    /* The batch is empty again: a draw that never went through it (a glow
     * pass, a movie) must not inherit its placement -- unless a reservation
     * is flushing ahead of itself, when another batch may still be drawn
     * under this placement (ts2_ui_reserve). */
    if (!g_ts2_keep_host)
        ts2_ui_host_place(TS2_UI_AUTO, 0);
}

/* The engine's shared drawing functions: the helpers that reserve vertices
 * for many callers (quads, sprites, text), and the ones above them that the
 * menu and HUD code call. Whoever called the outermost of them is the site.
 * Each release wraps its own: ts2_ui_enter(), the lifted body, ts2_ui_leave(). */
static void ts2_ui_enter(void)
{
    if (g_ts2_ui_mode > 0) {
        if (g_ts2_depth < 8)
            g_ts2_chain[g_ts2_depth] = TS2_MEM32(g_esp);
        g_ts2_depth++;
    }
}

static void ts2_ui_leave(void)
{
    if (g_ts2_ui_mode > 0 && g_ts2_depth > 0)
        g_ts2_depth--;
}

/* ── TimeSplitters 2: extra playable characters, declared by mods ── */

/*
 * A mod adds a playable character by taking a roster slot and a chr id that
 * has files on the disc but nobody plays (docs/formats/roster.md, "Adding a
 * character (mods)"). It says so in <mod>/ts2/characters.ini, read once at
 * start-up from every folder in RECOMP_MODS that has one, in that order
 * (ts2_chars_resolve says who wins when two want the same thing). Its model
 * goes where that chr id's files are (ob/chrs/chrNN.xbr in chr.pak,
 * ob/chrincs/chrNN.xbr in chrinc.pak), its portrait into the front end's
 * pak, as loose files the game is served from the mod (ts2_paks_mount,
 * below); this is the part the game's tables need:
 *
 *   [Agent Static]
 *   slot = next               ; a spare slot (127-158 on PAL), or 0-126 to
 *                             ; take over the character there
 *   chr = 70                  ; chr id: its model, definition and files
 *   name = Agent Static       ; in every language; name.fr = ... and so on
 *   bio = Nobody knows ...    ; the Gallery's description; bio.fr = ... too
 *   portrait = textures/misc/chrimage_agentstatic.xbt   ; a file in the paks
 *   background = neo          ; the set's chrblank_<set>, shown while locked
 *   unlock = start            ; start, never, or keep (the slot's own rule)
 *   stats = 61                ; optional: Stamina/Agility/Accuracy of this chr id
 *   sounds = 61               ; optional: this chr id's voice set
 *
 * Without such a file nothing below changes anything. All of it is data in
 * the game's own tables, written once before the game's main() runs:
 *
 *   - the roster entry (slot * 0x20): chr id, portrait, background, unlock
 *     kind (1 "always"); every screen that lists characters walks this table
 *     and asks the unlock rule, so the entry appears in Arcade's Select
 *     Character list, the bot list and the Gallery with no code change;
 *   - the name: the definition (chr * 0x44) names its character by a text
 *     id, and every place that shows a character's name (the select screen,
 *     the Gallery, the bot list, the scoreboard) looks that id up in the
 *     language's string table; that id's entry in each of the five tables
 *     is pointed at the new name, in guest memory; the Gallery's description
 *     is text bio_base + chr id, and is repointed the same way;
 *   - the portrait: the roster names it by an index into the texture list,
 *     whose entry holds a path ("host0:textures/misc/chrimage_ped3.raw" for
 *     the .xbt of that name in a pak). The entry's path is pointed at the new
 *     file's name, so the old portrait stays on the disc, untouched;
 *   - optionally the stats (+0x2C class, +0x30-0x38 per difficulty, +0x3C
 *     agility) and the sound set (+0x04) copied from another character.
 *
 * The roster is the disc's 127 entries and, on PAL, 32 spare slots after
 * them: config/pal/xbe_patches.json moves it into a section of its own and
 * repoints the code before the lift. A spare slot is the Consultant's entry
 * (the disc's one hidden character, slot 126) with a portrait of its own:
 * unlock kind 0, which hides it from every list, so without a mod nothing
 * changes. Two things the patches cannot do are done here:
 *
 *   - The Gallery draws the first n entries, n the number whose kind is not
 *     0, so a hidden slot among the shown ones (slot 126, below the spare
 *     slots) would take a shown one's cell. Once a mod's characters are in,
 *     the hidden entries are moved behind the shown ones (ts2_chars_compact);
 *     nothing keeps a roster index past a screen, only chr ids.
 *   - sub_0008FAE0, which draws a Select Character item's portrait, finds
 *     its character by chr id in the first 127 entries only (its count is
 *     an imm8 the patches cannot raise). ts2_chars_item_draw moves an entry
 *     past them into that range for the call.
 *
 * The Gallery (Options > Player Options > View Gallery) shows the roster as
 * one 14 x 9 grid, which 126 characters fill; a 127th would start a tenth
 * row below the panel. ts2_gallery_build widens it to as many columns as
 * nine rows need and ts2_gallery_draw draws its cells smaller to match.
 */
typedef struct Ts2Roster {
    uint32_t roster;          /* 0x20-byte entries: chr id, portrait, background, unlock[5] */
    int      roster_count;    /* with the spare slots */
    int      spare_first;     /* the first spare slot: the disc's count */
    int      search_count;    /* the entries sub_0008FAE0's chr id search covers */
    uint32_t defs;            /* 0x44-byte character definitions, by chr id */
    int      def_count;
    uint32_t textures;        /* 0x10-byte texture list entries, at their +8: the path;
                               * -8 how to load, -4 load flags, +4 the handle */
    int      texture_count;
    int      blank_first;     /* chrblank_<set> textures, in the texture list */
    int      blank_count;
    uint32_t strings;         /* one string table per language */
    int      languages;
    int      string_count;
    uint32_t gallery_columns; /* the Gallery grid's column and row counts */
    uint32_t gallery_rows;
    uint32_t gallery_scale;   /* the float the Gallery scales its cells by */
    int      bio_base;        /* text id of chr id 0's Gallery description */
} Ts2Roster;

/* Each release's, in its config/<region>/overrides.inc; roster 0 means not
 * found in that release yet. */
extern const Ts2Roster k_ts2_roster;

/* recompose src/kernel: kernel_path.c, xbox_memory_layout.c */
extern int         xbox_mods_count(void);
extern const char *xbox_mods_dir(int i);
extern uint32_t xbox_HeapAlloc(uint32_t size, uint32_t alignment);

#define TS2_MEM16(a) (*(volatile int16_t *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))
#define TS2_PTR8(a)  ((char *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))

enum { TS2_CHR_MAX = 64, TS2_LANGS = 5, TS2_SLOT_NEXT = -2 };

typedef struct Ts2Char {
    char title[64];
    int  slot, chr, stats_from, sounds_from, unlock;  /* unlock: -1 keep, else kind */
    int  mod;                                         /* the RECOMP_MODS folder it came from */
    int  skip;                                        /* lost to another, or invalid */
    char name[TS2_LANGS][64];                         /* Latin-1; "" = name[0] */
    char bio[TS2_LANGS][400];
    char portrait[128];
    char background[32];
} Ts2Char;

static Ts2Char g_ts2_chars[TS2_CHR_MAX];
static int     g_ts2_char_count;
static int     g_ts2_gallery_cols;     /* 0: the game's own grid */
static int     g_ts2_gallery_base;     /* the game's own column count */

static char *ts2_trim(char *s)
{
    char *e;

    while (*s == ' ' || *s == '\t')
        s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        *--e = 0;
    return s;
}

/* The game's strings are Latin-1 (e.g. "Pr\xe4zision"); the file is UTF-8. */
static void ts2_to_latin1(char *out, size_t n, const char *in)
{
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)in;

    while (*s && o + 1 < n) {
        unsigned c = *s++;
        if (c >= 0xC0 && c < 0xE0 && (*s & 0xC0) == 0x80) {
            c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
            if (c > 0xFF)
                c = '?';
        } else if (c >= 0x80) {
            while ((*s & 0xC0) == 0x80)
                s++;
            c = '?';
        }
        out[o++] = (char)c;
    }
    out[o] = 0;
}

static void ts2_chars_read(const char *path, int mod)
{
    static const char *const langs[TS2_LANGS] = { "en", "fr", "de", "it", "es" };
    FILE *f = fopen(path, "r");
    char line[512];
    Ts2Char *c = NULL;

    if (!f) {
        fprintf(stderr, "[TS2-CHR] cannot read %s\n", path);
        return;
    }
    while (fgets(line, sizeof line, f)) {
        char *s = ts2_trim(line), *eq, *key, *val, *semi;

        if (!*s || *s == ';' || *s == '#')
            continue;
        if (*s == '[') {
            if (g_ts2_char_count == TS2_CHR_MAX) {
                fprintf(stderr, "[TS2-CHR] more than %d characters; the rest are ignored\n",
                        TS2_CHR_MAX);
                c = NULL;
                continue;
            }
            c = &g_ts2_chars[g_ts2_char_count++];
            memset(c, 0, sizeof *c);
            c->slot = c->chr = c->stats_from = c->sounds_from = -1;
            c->unlock = 1;
            c->mod = mod;
            snprintf(c->title, sizeof c->title, "%s", ts2_trim(s + 1));
            if (strchr(c->title, ']'))
                *strchr(c->title, ']') = 0;
            continue;
        }
        eq = strchr(s, '=');
        if (!c || !eq)
            continue;
        *eq = 0;
        key = ts2_trim(s);
        val = eq + 1;
        semi = strchr(val, ';');       /* a comment after the value */
        if (semi)
            *semi = 0;
        val = ts2_trim(val);
        if (!strcmp(key, "slot"))            c->slot = !strcmp(val, "next") ? TS2_SLOT_NEXT : atoi(val);
        else if (!strcmp(key, "chr"))        c->chr = atoi(val);
        else if (!strcmp(key, "stats"))      c->stats_from = atoi(val);
        else if (!strcmp(key, "sounds"))     c->sounds_from = atoi(val);
        else if (!strcmp(key, "portrait"))   snprintf(c->portrait, sizeof c->portrait, "%s", val);
        else if (!strcmp(key, "background")) snprintf(c->background, sizeof c->background, "%s", val);
        else if (!strcmp(key, "unlock"))
            c->unlock = !strcmp(val, "never") ? 0 : !strcmp(val, "keep") ? -1 : 1;
        else if (!strncmp(key, "name", 4) || !strncmp(key, "bio", 3)) {
            int bio = key[0] == 'b', n = bio ? 3 : 4, l;
            for (l = 0; l < TS2_LANGS; l++)
                if (key[n] == 0 ? l == 0 : (key[n] == '.' && !strcmp(key + n + 1, langs[l])))
                    break;
            if (l < TS2_LANGS && bio)
                ts2_to_latin1(c->bio[l], sizeof c->bio[l] - 1, val);
            else if (l < TS2_LANGS)
                ts2_to_latin1(c->name[l], sizeof c->name[l], val);
        }
    }
    fclose(f);
}

/* A copy of s in guest memory, which the game keeps a pointer to. */
static uint32_t ts2_guest_string(const char *s)
{
    uint32_t va = xbox_HeapAlloc((uint32_t)strlen(s) + 1, 4);

    if (va)
        memcpy(TS2_PTR8(va), s, strlen(s) + 1);
    return va;
}

/* Text id `text` in every language's table, pointed at a copy of the
 * language's own string, else the first one's. */
static void ts2_set_text(const Ts2Roster *r, int text, char (*str)[400], char (*name)[64])
{
    int l;

    if (text <= 0 || text >= r->string_count)
        return;
    for (l = 0; l < r->languages && l < TS2_LANGS; l++) {
        const char *v = str ? (str[l][0] ? str[l] : str[0]) : (name[l][0] ? name[l] : name[0]);
        uint32_t table = TS2_MEM32(r->strings + 4u * (uint32_t)l);
        uint32_t s = ts2_guest_string(v);
        if (table && s)
            TS2_MEM32(table + 4u * (uint32_t)text) = s;
    }
}

static void ts2_char_apply(const Ts2Roster *r, const Ts2Char *c)
{
    uint32_t entry = r->roster + (uint32_t)c->slot * 0x20;
    uint32_t def = r->defs + (uint32_t)c->chr * 0x44;
    int text = TS2_MEM16(def);

    TS2_MEM32(entry) = (uint32_t)c->chr;
    if (c->unlock >= 0)
        TS2_MEM32(entry + 0x0C) = (uint32_t)c->unlock;

    /* The name, by its text id. Another definition naming the same id would
     * be renamed too; none of the unplayed ids shares one (roster.md). */
    if (c->name[0][0])
        ts2_set_text(r, text, NULL, (char (*)[64])c->name);
    /* The Gallery's description ends in a line break, as the game's do. */
    if (c->bio[0][0] && r->bio_base) {
        Ts2Char tmp = *c;
        int l;
        for (l = 0; l < TS2_LANGS; l++)
            if (tmp.bio[l][0] && tmp.bio[l][strlen(tmp.bio[l]) - 1] != '\n')
                strcat(tmp.bio[l], "\n");
        ts2_set_text(r, r->bio_base + c->chr, tmp.bio, NULL);
    }

    /* The portrait: the slot's texture list entry now names the mod's file.
     * The list's paths are "host0:<path in the pak, ending .raw>" and the
     * game finds the .xbt of that name. */
    if (c->portrait[0]) {
        int tex = (int)TS2_MEM32(entry + 4);
        char path[160];
        char *dot;

        snprintf(path, sizeof path, "host0:%s", c->portrait);
        dot = strrchr(path, '.');
        if (dot && strchr(dot, '/') == NULL)
            strcpy(dot, ".raw");
        else
            strncat(path, ".raw", sizeof path - strlen(path) - 1);
        if (tex >= 0 && tex < r->texture_count) {
            uint32_t t = r->textures + (uint32_t)tex * 0x10;
            /* A spare slot's entry has load flags 0, so no level loads it;
             * it takes how and when slot 0's portrait is loaded (the front
             * end's chrimage_* textures, flags 3). */
            if (TS2_MEM32(t - 4) == 0) {
                uint32_t like = r->textures + TS2_MEM32(r->roster + 4) * 0x10;
                TS2_MEM32(t - 8) = TS2_MEM32(like - 8);
                TS2_MEM32(t - 4) = TS2_MEM32(like - 4);
            }
            TS2_MEM32(t) = ts2_guest_string(path);
        }
    }

    /* The set background shown while locked: chrblank_<set>.raw. */
    if (c->background[0]) {
        char want[48];
        int t;

        snprintf(want, sizeof want, "chrblank_%s.raw", c->background);
        for (t = r->blank_first; t < r->blank_first + r->blank_count; t++) {
            const char *p = TS2_PTR8(TS2_MEM32(r->textures + (uint32_t)t * 0x10));
            const char *slash = strrchr(p, '/');
            if (slash && !strcmp(slash + 1, want)) {
                TS2_MEM32(entry + 8) = (uint32_t)t;
                break;
            }
        }
    }

    if (c->stats_from >= 0 && c->stats_from < r->def_count) {
        uint32_t from = r->defs + (uint32_t)c->stats_from * 0x44;
        uint32_t o;
        for (o = 0x2C; o <= 0x3C; o += 4)
            TS2_MEM32(def + o) = TS2_MEM32(from + o);
    }
    if (c->sounds_from >= 0 && c->sounds_from < r->def_count)
        TS2_MEM32(def + 4) = TS2_MEM32(r->defs + (uint32_t)c->sounds_from * 0x44 + 4);

    fprintf(stderr, "[TS2-CHR] %s: roster slot %d = chr id %d (chr%02d.xbr), name text %d "
            "\"%s\", portrait %d \"%s\", background %u, unlock kind %u\n",
            c->title, c->slot, c->chr, c->chr + 1, text, c->name[0],
            (int)TS2_MEM32(entry + 4), c->portrait[0] ? c->portrait : "(the slot's own)",
            (unsigned)TS2_MEM32(entry + 8), (unsigned)TS2_MEM32(entry + 0x0C));
}

/* Every mod's sections, merged. A section is skipped, with a line saying
 * why, when its chr id or slot is out of range, when an earlier section
 * (an earlier mod in RECOMP_MODS, or earlier in the same file) already has
 * its chr id, or when its numbered slot is already an earlier section's.
 * Then `slot = next` sections, in the same order, take the free spare slots
 * no remaining section names, until the 32 run out. Numbered slots are
 * placed first so a later mod's `slot = 130` does not lose to an earlier
 * mod's `next`, which can take another spare slot instead. */
static void ts2_chars_resolve(const Ts2Roster *r)
{
    int i, j, slot;

    for (i = 0; i < g_ts2_char_count; i++) {
        Ts2Char *c = &g_ts2_chars[i];
        if (c->chr < 0 || c->chr >= r->def_count ||
            (c->slot != TS2_SLOT_NEXT && (c->slot < 0 || c->slot >= r->roster_count))) {
            fprintf(stderr, "[TS2-CHR] %s (mod %d): needs slot 0-%d or next (a free spare "
                    "slot, %d-%d) and chr 0-%d; skipped\n", c->title, c->mod,
                    r->roster_count - 1, r->spare_first, r->roster_count - 1, r->def_count - 1);
            c->skip = 1;
            continue;
        }
        for (j = 0; j < i && !c->skip; j++) {
            const Ts2Char *o = &g_ts2_chars[j];
            if (o->skip)
                continue;
            if (o->chr == c->chr) {
                fprintf(stderr, "[TS2-CHR] %s (mod %d, %s): chr id %d is already [%s]'s "
                        "(mod %d, %s); skipped. One of the two needs another chr id.\n",
                        c->title, c->mod, xbox_mods_dir(c->mod), c->chr, o->title, o->mod,
                        xbox_mods_dir(o->mod));
                c->skip = 1;
            } else if (c->slot != TS2_SLOT_NEXT && o->slot == c->slot) {
                fprintf(stderr, "[TS2-CHR] %s (mod %d, %s): roster slot %d is already [%s]'s "
                        "(mod %d, %s); skipped. slot = next takes a free one.\n", c->title,
                        c->mod, xbox_mods_dir(c->mod), c->slot, o->title, o->mod,
                        xbox_mods_dir(o->mod));
                c->skip = 1;
            }
        }
    }
    for (i = 0; i < g_ts2_char_count; i++) {
        Ts2Char *c = &g_ts2_chars[i];
        if (c->skip || c->slot != TS2_SLOT_NEXT)
            continue;
        for (slot = r->spare_first; slot < r->roster_count; slot++) {
            int taken = 0;
            for (j = 0; j < g_ts2_char_count && !taken; j++)
                taken = j != i && !g_ts2_chars[j].skip && g_ts2_chars[j].slot == slot;
            if (!taken)
                break;
        }
        if (slot < r->roster_count) {
            c->slot = slot;
        } else {
            fprintf(stderr, "[TS2-CHR] %s (mod %d, %s): every spare slot (%d-%d) is taken; "
                    "skipped\n", c->title, c->mod, xbox_mods_dir(c->mod), r->spare_first,
                    r->roster_count - 1);
            c->skip = 1;
        }
    }
}

/* The shown entries (unlock kind not 0) first, in their order, then the
 * hidden ones: the Gallery draws the first n entries, n the shown count, so
 * a hidden slot among them (126, the Consultant, before the spare slots)
 * would take a cell from the last shown one. The lists of characters walk
 * the table in order and skip hidden entries, so their order is unchanged;
 * what the game keeps of a character beyond a screen (profile, bot sets,
 * players) is its chr id, not its slot. */
static void ts2_chars_compact(const Ts2Roster *r)
{
    static uint32_t hidden[256 * 8];
    int i, k, shown = 0, n = 0;

    if (r->roster_count > 256)
        return;
    for (i = 0; i < r->roster_count; i++) {
        uint32_t e = r->roster + (uint32_t)i * 0x20;
        if (TS2_MEM32(e + 0x0C)) {
            if (shown != i)
                for (k = 0; k < 8; k++)
                    TS2_MEM32(r->roster + (uint32_t)shown * 0x20 + 4u * k) = TS2_MEM32(e + 4u * k);
            shown++;
        } else {
            for (k = 0; k < 8; k++)
                hidden[n * 8 + k] = TS2_MEM32(e + 4u * k);
            n++;
        }
    }
    for (i = 0; i < n; i++)
        for (k = 0; k < 8; k++)
            TS2_MEM32(r->roster + (uint32_t)(shown + i) * 0x20 + 4u * k) = hidden[i * 8 + k];
    fprintf(stderr, "[TS2-CHR] roster: %d shown, then %d hidden (%d slots)\n",
            shown, n, r->roster_count);
}

static void ts2_paks_init(void);

/* The game's main(argc, argv): the mods are indexed and the tables patched
 * before it reads them. */
static void ts2_chars_main(void (*main_fn)(void))
{
    const Ts2Roster *r = &k_ts2_roster;
    int i, m, files = 0, applied = 0;

    ts2_paks_init();
    for (m = 0; m < xbox_mods_count(); m++) {
        char path[1024];
        FILE *f;
        snprintf(path, sizeof path, "%s/ts2/characters.ini", xbox_mods_dir(m));
        f = fopen(path, "r");
        if (!f)
            continue;
        fclose(f);
        files++;
        if (!r->roster) {
            fprintf(stderr, "[TS2-CHR] %s: the roster has not been found in this "
                    "release; no characters added\n", path);
            continue;
        }
        fprintf(stderr, "[TS2-CHR] characters from %s (mod %d)\n", path, m);
        ts2_chars_read(path, m);
    }
    if (g_ts2_char_count) {
        ts2_chars_resolve(r);
        for (i = 0; i < g_ts2_char_count; i++) {
            if (g_ts2_chars[i].skip)
                continue;
            ts2_char_apply(r, &g_ts2_chars[i]);
            applied++;
        }
        if (applied)
            ts2_chars_compact(r);
        fprintf(stderr, "[TS2-CHR] %d of %d characters, from %d mods, added\n", applied,
                g_ts2_char_count, files);
    }
    fflush(stderr);
    main_fn();
}

/* sub_0008FAE0(list, item, rect) draws one item of the Select Character
 * list: it looks the item's chr id (+0x18) up in the roster for the
 * portrait, among the first 127 entries only (the bound is an imm8, which
 * the XBE patches cannot raise; config/pal/xbe_patches.json). For an item
 * whose character is further on, its entry and the last one in reach trade
 * places for the call. The draw reads that one entry, by chr id, and keeps
 * nothing. Without a mod's characters this only calls the game. */
static void ts2_chars_item_draw(void (*draw)(void))
{
    const Ts2Roster *r = &k_ts2_roster;
    uint32_t item, chr, a, b, t;
    int i, k = -1;

    if (!g_ts2_char_count || !r->roster || r->search_count >= r->roster_count) {
        draw();
        return;
    }
    item = TS2_MEM32(g_esp + 8);            /* [esp] is the return address */
    chr = item ? TS2_MEM32(item + 0x18) : 0xFFFFFFFFu;
    for (i = 0; i < r->roster_count && k < 0; i++)
        if (TS2_MEM32(r->roster + (uint32_t)i * 0x20) == chr)
            k = i;
    if (k < r->search_count) {
        draw();
        return;
    }
    a = r->roster + (uint32_t)k * 0x20;
    b = r->roster + (uint32_t)(r->search_count - 1) * 0x20;
    for (i = 0; i < 0x20; i += 4) {
        t = TS2_MEM32(a + i); TS2_MEM32(a + i) = TS2_MEM32(b + i); TS2_MEM32(b + i) = t;
    }
    draw();
    for (i = 0; i < 0x20; i += 4) {
        t = TS2_MEM32(a + i); TS2_MEM32(a + i) = TS2_MEM32(b + i); TS2_MEM32(b + i) = t;
    }
}

/* The Gallery's grid: the build sets 14 columns and 9 rows after the fact.
 * With more shown entries (unlock kind not 0) than cells, it gets as many
 * columns as 9 rows need; the cursor code already copes with a part-filled
 * last row (it wraps by rows * columns - count). */
static void ts2_gallery_build(void (*build)(void))
{
    const Ts2Roster *r = &k_ts2_roster;
    uint32_t cols, rows;
    int i, shown = 0;

    build();
    if (!g_ts2_char_count || !r->roster)
        return;
    for (i = 0; i < r->roster_count; i++)
        if (TS2_MEM32(r->roster + (uint32_t)i * 0x20 + 0x0C))
            shown++;
    cols = TS2_MEM32(r->gallery_columns);
    rows = TS2_MEM32(r->gallery_rows);
    if (cols && rows && (uint32_t)shown > cols * rows) {
        g_ts2_gallery_base = (int)cols;
        g_ts2_gallery_cols = (int)((shown + rows - 1) / rows);
        TS2_MEM32(r->gallery_columns) = (uint32_t)g_ts2_gallery_cols;
    }
}

/* The cells are a fixed fraction (a float in .rdata, 0.45 of a portrait's
 * size) of the portrait apart, so a fifteenth column runs past the panel's
 * right edge. For the draw alone, that fraction is made 14/15 of itself
 * (the game's columns over the new count):
 * the grid keeps its width and every cell its place in it. Other code reads
 * the same float, hence put back straight after. */
static void ts2_gallery_draw(void (*draw)(void))
{
    const Ts2Roster *r = &k_ts2_roster;
    float scale;

    if (!g_ts2_gallery_cols || !r->gallery_scale ||
        TS2_MEM32(r->gallery_columns) != (uint32_t)g_ts2_gallery_cols) {
        draw();
        return;
    }
    scale = TS2_MEMF(r->gallery_scale);
    TS2_MEMF(r->gallery_scale) = scale * (float)g_ts2_gallery_base / (float)g_ts2_gallery_cols;
    draw();
    TS2_MEMF(r->gallery_scale) = scale;
}

/* ── TimeSplitters 2: loose mod files inside the paks ────────── */

/*
 * Every file the game reads (models, textures, sounds, levels) is inside a
 * .pak on the disc, and a level does not share them: each story and arcade
 * level pak carries its own copy of every character in it. The toolkit's
 * RECOMP_MODS replaces whole files, so a mod used to be a set of rebuilt
 * paks, and two mods that both touched chr.pak could not both apply. Here a
 * mod folder may also hold single files from inside paks, laid out as the
 * tools/ts2mod.py source is:
 *
 *   files/<path in a pak>                that file, in whichever pak holds it
 *   paks/<pak under data>/<path in a pak>  that file in that pak only
 *                                         (paks/chr.pak/ob/chrs/chr71.xbr)
 *
 * and every RECOMP_MODS folder's are served at once. For one name in one
 * pak the first mod in RECOMP_MODS that supplies it wins, a mod's paks/<pak>
 * before its files/, then the pak's own copy (which may itself be a whole
 * pak from a mod: the loose files stack on top of it).
 *
 * How the game finds a file (code, PAL): sub_00085DB0 mounts a pak -- opens
 * it, reads its directory into memory and fills one 32-byte record of the
 * table at 0x358A38 (count at 0x358A18): +0 the open file, +0xC the entry
 * count, +0x10 the whole pak's address when it is read into memory (the
 * animation paks), +0x14 a P4CK directory (60-byte entries: name[48],
 * position, length, packed length) or +0x18 a P8CK one (12-byte entries:
 * name pointer, length, position, sorted by name: it is binary searched),
 * +0x1C the pak's path. sub_00086300 and sub_000860A0 look a name up in
 * every mounted P4CK and P8CK directory and return the entry, leaving the
 * record that held it in 0x358A30. Everything that reads a file takes its
 * length and position from that entry, through four functions only:
 * sub_00086430 (the length, for the buffer), sub_000863C0 (the address in
 * memory, for a pak read into memory), sub_000864B0 (seek and read) and
 * sub_00086880 (an overlapped read, for the character-select previews and
 * streamed loads). Nothing else touches the table.
 *
 * So a mod's file goes into the directory itself, as the pak is mounted
 * (ts2_paks_mount): a pak's entry for it gets the mod file's length (so the
 * size the game allocates is right everywhere) and a position that is no
 * offset in the pak; a name the pak lacks gets a new entry (a copy of the
 * directory with it inserted in order). A pak read into memory gets a
 * position that points at a copy of the file in guest memory, so
 * sub_000863C0 hands that out with no hook. The two read functions are
 * wrapped (ts2_paks_read, ts2_paks_read_async): they ask the game's own
 * lookups which entry the name resolves to, and serve the mod's file when it
 * is one of these.
 *
 * Where files/ applies. Texture numbers are global, but textures/0478.xbt
 * is another picture in story/l_20_ST.pak and arcade/l_43_AR.pak than in
 * chr.pak (the only clash among the disc's textures and models: every other
 * name has one content across all 68 paks). A files/ entry therefore
 * replaces a pak's copy only when that copy is as long as chr.pak's (read
 * from chr.pak's directory once at start-up); a name chr.pak lacks is
 * replaced everywhere. For a clashing name, use paks/<pak>/. A files/ name
 * a pak lacks is added to every P8CK pak not read into memory (level paks,
 * chr, gun, sounds), so the game finds it whichever level is loaded; P4CK
 * paks are searched before P8CK ones whatever their mount order, so a copy
 * added to them would hide a level's own. paks/<pak>/ adds to that pak
 * whatever its kind.
 *
 * The mods are indexed once, at start-up (recompose xbox_mods_walk); a
 * mount only compares the pak's directory against that index, and a read
 * opens the one host file it needs.
 */
typedef struct Ts2Paks {
    uint32_t table;          /* the mounted paks: 32-byte records (above) */
    uint32_t count;          /* dword: records in use */
    int      max;            /* records the table holds */
    uint32_t current;        /* dword: the record of the last lookup's file */
    uint32_t read_pending;   /* dword: sub_00086880 issued a read the game still polls */
    void   (*find_p4)(void); /* (name): its P4CK entry in any mounted pak, or 0 */
    void   (*find_p8)(void); /* (name): its P8CK entry, or 0 */
} Ts2Paks;

/* Each release's, in its config/<region>/overrides.inc; table 0 means not
 * found in that release yet, and nothing here runs. */
extern const Ts2Paks k_ts2_paks;

/* recompose src/kernel/kernel.h */
typedef void (*xbox_mods_walk_fn)(const char *rel, const char *host_path,
                                  unsigned long long size, void *ctx);
extern int         xbox_mods_walk(int mod, const char *sub, xbox_mods_walk_fn fn, void *ctx);
#ifdef _WIN32
extern int xbox_translate_path(const char *xbox_path, wchar_t *host_path_buf, unsigned long buf_size);
#else
extern int xbox_translate_path(const char *xbox_path, char *host_path_buf, uint32_t buf_size);
#endif

enum {
    TS2_PAK_NAME = 48,          /* a P4CK name's room, and as much as the lookups compare */
    TS2_PAK_RECORDS = 32,       /* at least the game's table (25) */
    TS2_PAK_FILE_MAX = 64 << 20
};
#define TS2_PAK_MOD_POS 0x80000000u   /* a mod file's position: no offset in any pak */

typedef struct Ts2ModFile {
    char     name[TS2_PAK_NAME];   /* its path in a pak, as the mod spells it */
    char     lower[TS2_PAK_NAME];  /* the same, lower case: what is compared */
    char     pak[96];              /* paks/<this>: "chr.pak", "arcade/l_101.pak" (lower
                                    * case); "" for files/ */
    char    *host;
    uint32_t size;
    int      mod;
    int      ref_len;              /* files/: chr.pak's copy's length; -1 if it has none */
    uint32_t guest_name;           /* copies in guest memory, made when first needed */
    uint32_t guest_data;
} Ts2ModFile;

typedef struct Ts2PakRec {
    uint32_t  dir, count;         /* the directory and count as last patched */
    uint32_t  buf, buf_bytes;     /* guest copy of a directory that gained entries */
    int       n, cap;             /* entries served from mods */
    uint32_t *entry;
    int      *file;
    uint32_t *pos;                /* what was written to each, to tell a re-read apart */
} Ts2PakRec;

static Ts2ModFile *g_ts2_mf;
static int         g_ts2_mf_count, g_ts2_mf_cap;
static int         g_ts2_paks_ready;
static int         g_ts2_paks_live;      /* some mounted entry is a mod's */
static Ts2PakRec   g_ts2_recs[TS2_PAK_RECORDS];

static void ts2_lower(char *out, size_t n, const char *in)
{
    size_t i;
    for (i = 0; in[i] && i + 1 < n; i++)
        out[i] = (char)(in[i] >= 'A' && in[i] <= 'Z' ? in[i] - 'A' + 'a' : in[i]);
    out[i] = 0;
}

static void ts2_mf_add(const char *name, const char *pak, const char *host,
                       unsigned long long size, int mod)
{
    Ts2ModFile *f;

    if (strlen(name) >= TS2_PAK_NAME || strlen(pak) >= sizeof f->pak) {
        fprintf(stderr, "[TS2-MODS] %s: a name in a pak is at most %d characters; left out\n",
                host, TS2_PAK_NAME - 1);
        return;
    }
    if (size > TS2_PAK_FILE_MAX) {
        fprintf(stderr, "[TS2-MODS] %s: over %d MB; left out\n", host, TS2_PAK_FILE_MAX >> 20);
        return;
    }
    if (g_ts2_mf_count == g_ts2_mf_cap) {
        int cap = g_ts2_mf_cap ? g_ts2_mf_cap * 2 : 256;
        Ts2ModFile *grown = (Ts2ModFile *)realloc(g_ts2_mf, (size_t)cap * sizeof *grown);
        if (!grown)
            return;
        g_ts2_mf = grown;
        g_ts2_mf_cap = cap;
    }
    f = &g_ts2_mf[g_ts2_mf_count];
    memset(f, 0, sizeof *f);
    snprintf(f->name, sizeof f->name, "%s", name);
    ts2_lower(f->lower, sizeof f->lower, name);
    ts2_lower(f->pak, sizeof f->pak, pak);
    f->host = (char *)malloc(strlen(host) + 1);
    if (!f->host)
        return;
    strcpy(f->host, host);
    f->size = (uint32_t)size;
    f->mod = mod;
    f->ref_len = -1;
    g_ts2_mf_count++;
}

static void ts2_mf_walk_files(const char *rel, const char *host, unsigned long long size, void *ctx)
{
    ts2_mf_add(rel, "", host, size, *(const int *)ctx);
}

/* paks/<pak path under data, ending .pak>/<path in that pak> */
static void ts2_mf_walk_paks(const char *rel, const char *host, unsigned long long size, void *ctx)
{
    const char *p = rel;

    for (;;) {
        const char *slash = strchr(p, '/');
        if (!slash)
            break;
        if (slash - p >= 4) {
            char ext[5];
            ts2_lower(ext, sizeof ext, slash - 4);
            if (!strncmp(ext, ".pak", 4)) {
                char pak[128];
                snprintf(pak, sizeof pak, "%.*s", (int)(slash - rel), rel);
                ts2_mf_add(slash + 1, pak, host, size, *(const int *)ctx);
                return;
            }
        }
        p = slash + 1;
    }
    fprintf(stderr, "[TS2-MODS] %s: under paks/ but not in a <name>.pak folder; left out\n", host);
}

/* By name, then mod (the first in RECOMP_MODS first), then paks/ before files/. */
static int ts2_mf_order(const void *pa, const void *pb)
{
    const Ts2ModFile *a = (const Ts2ModFile *)pa, *b = (const Ts2ModFile *)pb;
    int c = strcmp(a->lower, b->lower);

    if (c)
        return c;
    if (a->mod != b->mod)
        return a->mod < b->mod ? -1 : 1;
    if (!a->pak[0] != !b->pak[0])
        return a->pak[0] ? -1 : 1;
    return strcmp(a->pak, b->pak);
}

/* The first mod file of that (lower-case) name, or -1. */
static int ts2_mf_first(const char *lower)
{
    int lo = 0, hi = g_ts2_mf_count;

    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (strcmp(g_ts2_mf[mid].lower, lower) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < g_ts2_mf_count && !strcmp(g_ts2_mf[lo].lower, lower) ? lo : -1;
}

/* Which mod file serves `lower` in `pak`: the first, in RECOMP_MODS order,
 * that is paks/<pak>/'s, or files/'s where files/ applies. have: the pak
 * holds that name already, have_len long. may_add: files/ may add a name
 * to this pak. -1 for none. */
static int ts2_mf_pick(int first, const char *pak, int have, uint32_t have_len, int may_add)
{
    int i;

    for (i = first; i >= 0 && i < g_ts2_mf_count &&
                    !strcmp(g_ts2_mf[i].lower, g_ts2_mf[first].lower); i++) {
        const Ts2ModFile *f = &g_ts2_mf[i];
        if (f->pak[0]) {
            if (!strcmp(f->pak, pak))
                return i;
        } else if (have ? (f->ref_len < 0 || (uint32_t)f->ref_len == have_len) : may_add) {
            return i;
        }
    }
    return -1;
}

static int ts2_file_same(const char *a, const char *b, uint32_t size)
{
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    char ba[65536], bb[65536];
    int same = fa && fb;

    while (same && size) {
        size_t n = size < sizeof ba ? size : sizeof ba;
        same = fread(ba, 1, n, fa) == n && fread(bb, 1, n, fb) == n && !memcmp(ba, bb, n);
        size -= (uint32_t)n;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    return same;
}

/* chr.pak's lengths, as the game will see it (a mod's whole chr.pak if one
 * has it), for the files/ rule above. */
static void ts2_paks_reference(void)
{
    unsigned char head[20];
    uint32_t dir_off, count, names_off, names_len, k;
    unsigned char *names = NULL, *dir = NULL;
    FILE *f = NULL;
    int i, any = 0;

    for (i = 0; i < g_ts2_mf_count && !any; i++)
        any = !g_ts2_mf[i].pak[0];
    if (!any)
        return;
    {
#ifdef _WIN32
        wchar_t host[1024];
        if (xbox_translate_path("D:\\data\\chr.pak", host, 1024))
            f = _wfopen(host, L"rb");
#else
        char host[1024];
        if (xbox_translate_path("D:\\data\\chr.pak", host, sizeof host))
            f = fopen(host, "rb");
#endif
    }
    if (!f || fread(head, 1, sizeof head, f) != sizeof head || memcmp(head, "P8CK", 4)) {
        fprintf(stderr, "[TS2-MODS] cannot read chr.pak's directory: files/ replaces every "
                "copy of a name\n");
        if (f)
            fclose(f);
        return;
    }
    memcpy(&dir_off, head + 4, 4);
    memcpy(&count, head + 8, 4);
    memcpy(&names_off, head + 12, 4);
    memcpy(&names_len, head + 16, 4);
    names = (unsigned char *)malloc((size_t)names_len + 1);
    dir = (unsigned char *)malloc((size_t)count * 12 + 1);
    if (names && dir && count < 0x100000 && names_len < 0x1000000 &&
        !fseek(f, (long)names_off, SEEK_SET) && fread(names, 1, names_len, f) == names_len &&
        !fseek(f, (long)dir_off, SEEK_SET) && fread(dir, 1, (size_t)count * 12, f) == count * 12) {
        names[names_len] = 0;
        for (k = 0; k < count; k++) {
            uint32_t name_off, len;
            char lower[TS2_PAK_NAME];
            int first;
            memcpy(&name_off, dir + 12 * k, 4);
            memcpy(&len, dir + 12 * k + 4, 4);
            if (name_off >= names_len)
                continue;
            ts2_lower(lower, sizeof lower, (const char *)names + name_off);
            for (first = ts2_mf_first(lower); first >= 0 && first < g_ts2_mf_count &&
                                              !strcmp(g_ts2_mf[first].lower, lower); first++)
                if (!g_ts2_mf[first].pak[0])
                    g_ts2_mf[first].ref_len = (int)len;
        }
    }
    free(names);
    free(dir);
    fclose(f);
}

/* Two mods that supply the same name for the same pak with different
 * contents: the earlier one wins. New textures take ids from a hash of the
 * picture (ts2gltf, ts2kitbash), so for them this is a rare collision rather
 * than a choice, and worth a line. */
static void ts2_paks_collisions(void)
{
    int i, j;

    for (i = 0; i < g_ts2_mf_count; i++) {
        for (j = i + 1; j < g_ts2_mf_count && !strcmp(g_ts2_mf[j].lower, g_ts2_mf[i].lower); j++) {
            const Ts2ModFile *a = &g_ts2_mf[i], *b = &g_ts2_mf[j];
            int k, shown = 0, id;
            if (a->mod == b->mod || (a->pak[0] && b->pak[0] && strcmp(a->pak, b->pak)))
                continue;
            for (k = i + 1; k < j && !shown; k++)   /* reported against an earlier one */
                shown = g_ts2_mf[k].mod == a->mod && g_ts2_mf[k].mod != b->mod &&
                        !strcmp(g_ts2_mf[k].pak, a->pak);
            if (shown || (a->size == b->size && ts2_file_same(a->host, b->host, a->size)))
                continue;
            fprintf(stderr, "[TS2-MODS] %s: mod %d (%s) and mod %d (%s) both supply it for %s, "
                    "and they differ; mod %d's is used\n", a->lower, a->mod, xbox_mods_dir(a->mod),
                    b->mod, xbox_mods_dir(b->mod), a->pak[0] ? a->pak : b->pak[0] ? b->pak : "every pak",
                    a->mod);
            if (sscanf(a->lower, "textures/%d.xbt", &id) == 1 && id >= 8000 && id <= 9999)
                fprintf(stderr, "[TS2-MODS]   texture %d is a new id picked by hash in both: "
                        "rebuild one of the two mods to move it\n", id);
        }
    }
}

/* Index every mod's files/ and paks/, once. */
static void ts2_paks_init(void)
{
    int m, mods;

    if (g_ts2_paks_ready)
        return;
    g_ts2_paks_ready = 1;
    if (!k_ts2_paks.table)
        return;
    mods = xbox_mods_count();
    for (m = 0; m < mods; m++) {
        int before = g_ts2_mf_count, in_files;
        xbox_mods_walk(m, "paks", ts2_mf_walk_paks, &m);
        in_files = g_ts2_mf_count;
        xbox_mods_walk(m, "files", ts2_mf_walk_files, &m);
        if (g_ts2_mf_count > before)
            fprintf(stderr, "[TS2-MODS] mod %d (%s): %d files in paks/, %d in files/\n", m,
                    xbox_mods_dir(m), in_files - before, g_ts2_mf_count - in_files);
    }
    if (!g_ts2_mf_count)
        return;
    qsort(g_ts2_mf, (size_t)g_ts2_mf_count, sizeof *g_ts2_mf, ts2_mf_order);
    ts2_paks_reference();
    ts2_paks_collisions();
    fflush(stderr);
}

/* The mod file's bytes, up to n, into guest memory at dst. */
static uint32_t ts2_mf_load(const Ts2ModFile *f, uint32_t dst, uint32_t n)
{
    FILE *fp = fopen(f->host, "rb");
    size_t got = 0;

    if (n > f->size)
        n = f->size;
    if (fp) {
        got = fread(TS2_PTR8(dst), 1, n, fp);
        fclose(fp);
    }
    if (got != n)
        fprintf(stderr, "[TS2-MODS] %s: read %u of %u bytes\n", f->host, (unsigned)got, (unsigned)n);
    return (uint32_t)got;
}

typedef struct Ts2DirEnt {
    char     name[TS2_PAK_NAME];
    uint32_t name_va, len, pos, packed;
    int      file;               /* the mod file it serves, or -1 */
} Ts2DirEnt;

static int ts2_dirent_order(const void *pa, const void *pb)
{
    /* As the game's lookup compares (strncmp, so by unsigned bytes). */
    return strcmp(((const Ts2DirEnt *)pa)->name, ((const Ts2DirEnt *)pb)->name);
}

/* "host0:data/arcade/l_101.pak" -> "arcade/l_101.pak", lower case. */
static void ts2_pak_rel(const char *path, char *out, size_t n)
{
    char lower[160];

    ts2_lower(lower, sizeof lower, path);
    path = lower;
    if (!strncmp(path, "host0:", 6))
        path += 6;
    while (*path == '/' || *path == '\\')
        path++;
    if (!strncmp(path, "data/", 5) || !strncmp(path, "data\\", 5))
        path += 5;
    snprintf(out, n, "%s", path);
}

/* The record's directory still holds what was written to it. */
static int ts2_paks_intact(const Ts2PakRec *pr, uint32_t dir, uint32_t count, int p4)
{
    int k;

    if (pr->dir != dir || pr->count != count)
        return 0;
    for (k = 0; k < pr->n; k++)
        if (TS2_MEM32(pr->entry[k] + (p4 ? 0x30 : 8)) != pr->pos[k])
            return 0;
    return 1;
}

/* Puts the mods' files into record r's directory (r: a pak just mounted). */
static void ts2_paks_patch(int r)
{
    const Ts2Paks *P = &k_ts2_paks;
    uint32_t rec = P->table + 32u * (uint32_t)r;
    uint32_t count = TS2_MEM32(rec + 0x0C), base = TS2_MEM32(rec + 0x10);
    uint32_t p4dir = TS2_MEM32(rec + 0x14), p8dir = TS2_MEM32(rec + 0x18);
    int p4 = p4dir != 0, resident = base != 0;
    uint32_t dir = p4 ? p4dir : p8dir, esz = p4 ? 60u : 12u, target, k;
    Ts2PakRec *pr = &g_ts2_recs[r];
    Ts2DirEnt *ents;
    unsigned char *seen;
    char pak[160];
    int n = 0, replaced = 0, added = 0, i;

    if (!dir || count > 0x40000)
        return;
    if (pr->n && ts2_paks_intact(pr, dir, count, p4))
        return;
    ts2_pak_rel(TS2_PTR8(TS2_MEM32(rec + 0x1C)), pak, sizeof pak);
    ents = (Ts2DirEnt *)malloc(((size_t)count + (size_t)g_ts2_mf_count) * sizeof *ents);
    seen = (unsigned char *)calloc((size_t)g_ts2_mf_count + 1, 1);
    if (!ents || !seen) {
        free(ents);
        free(seen);
        return;
    }
    pr->n = 0;

    for (k = 0; k < count; k++) {
        uint32_t e = dir + k * esz;
        Ts2DirEnt *d = &ents[n++];
        char lower[TS2_PAK_NAME];
        int first;
        if (p4) {
            memcpy(d->name, TS2_PTR8(e), TS2_PAK_NAME);
            d->name[TS2_PAK_NAME - 1] = 0;
            d->name_va = 0;
            d->pos = TS2_MEM32(e + 0x30);
            d->len = TS2_MEM32(e + 0x34);
            d->packed = TS2_MEM32(e + 0x38);
        } else {
            d->name_va = TS2_MEM32(e);
            snprintf(d->name, sizeof d->name, "%s", TS2_PTR8(d->name_va));
            d->len = TS2_MEM32(e + 4);
            d->pos = TS2_MEM32(e + 8);
            d->packed = 0;
        }
        d->file = -1;
        ts2_lower(lower, sizeof lower, d->name);
        first = ts2_mf_first(lower);
        if (first >= 0) {
            seen[first] = 1;
            d->file = ts2_mf_pick(first, pak, 1, d->len, 0);
        }
    }
    /* Names the pak lacks. */
    for (i = 0; i < g_ts2_mf_count; i++) {
        int f;
        if (seen[i] || (i && !strcmp(g_ts2_mf[i].lower, g_ts2_mf[i - 1].lower)))
            continue;
        f = ts2_mf_pick(i, pak, 0, 0, !p4 && !resident);
        if (f < 0)
            continue;
        if (!p4 && !g_ts2_mf[f].guest_name)
            g_ts2_mf[f].guest_name = ts2_guest_string(g_ts2_mf[f].name);
        if (!p4 && !g_ts2_mf[f].guest_name)
            continue;
        memset(&ents[n], 0, sizeof ents[n]);
        snprintf(ents[n].name, sizeof ents[n].name, "%s", g_ts2_mf[f].name);
        ents[n].name_va = g_ts2_mf[f].guest_name;
        ents[n].file = f;
        n++;
        added++;
    }
    /* What each served entry says: the mod file's length, no packing, and a
     * position that is no offset in the pak (a pak read into memory: the
     * file's copy in guest memory, as an offset from the pak's). */
    for (i = 0; i < n; i++) {
        Ts2ModFile *f;
        if (ents[i].file < 0)
            continue;
        f = &g_ts2_mf[ents[i].file];
        if (resident) {
            if (!f->guest_data) {
                f->guest_data = xbox_HeapAlloc(f->size ? f->size : 16, 16);
                if (f->guest_data)
                    ts2_mf_load(f, f->guest_data, f->size);
            }
            if (!f->guest_data || ((f->guest_data - base) & 0xF)) {
                fprintf(stderr, "[TS2-MODS] data/%s: no room for %s in memory; left out\n",
                        pak, f->name);
                ents[i].file = -1;
                if ((uint32_t)i >= count) {    /* an added one: dropped */
                    ents[i--] = ents[--n];
                    added--;
                }
                continue;
            }
            ents[i].pos = f->guest_data - base;
        } else {
            ents[i].pos = TS2_PAK_MOD_POS | ((uint32_t)ents[i].file << 4);
        }
        ents[i].len = f->size;
        ents[i].packed = 0;
        if ((uint32_t)i < count)
            replaced++;
    }

    target = dir;
    if (added) {
        uint32_t bytes = (uint32_t)n * esz;
        if (pr->buf_bytes < bytes) {
            uint32_t buf = xbox_HeapAlloc(bytes + 64 * esz, 16);
            if (!buf) {
                fprintf(stderr, "[TS2-MODS] data/%s: no memory for %d added files\n", pak, added);
                n = (int)count;
                added = 0;
            } else {
                pr->buf = buf;
                pr->buf_bytes = bytes + 64 * esz;
            }
        }
        if (added) {
            target = pr->buf;
            if (!p4)
                qsort(ents, (size_t)n, sizeof *ents, ts2_dirent_order);
        }
    }
    for (i = 0; i < n; i++) {
        uint32_t e = target + (uint32_t)i * esz;
        if (target == dir && ents[i].file < 0)
            continue;              /* unchanged */
        if (p4) {
            if (target != dir) {
                memset(TS2_PTR8(e), 0, TS2_PAK_NAME);
                memcpy(TS2_PTR8(e), ents[i].name, strlen(ents[i].name));
            }
            TS2_MEM32(e + 0x30) = ents[i].pos;
            TS2_MEM32(e + 0x34) = ents[i].len;
            TS2_MEM32(e + 0x38) = ents[i].packed;
        } else {
            TS2_MEM32(e) = ents[i].name_va;
            TS2_MEM32(e + 4) = ents[i].len;
            TS2_MEM32(e + 8) = ents[i].pos;
        }
        if (ents[i].file >= 0) {
            if (pr->n == pr->cap) {
                int cap = pr->cap ? pr->cap * 2 : 64;
                uint32_t *ne = (uint32_t *)realloc(pr->entry, (size_t)cap * sizeof *ne);
                uint32_t *np = ne ? (uint32_t *)realloc(pr->pos, (size_t)cap * sizeof *np) : NULL;
                int *nf = np ? (int *)realloc(pr->file, (size_t)cap * sizeof *nf) : NULL;
                if (ne) pr->entry = ne;
                if (np) pr->pos = np;
                if (!nf)
                    break;
                pr->file = nf;
                pr->cap = cap;
            }
            pr->entry[pr->n] = e;
            pr->file[pr->n] = ents[i].file;
            pr->pos[pr->n] = ents[i].pos;
            pr->n++;
        }
    }
    if (target != dir) {
        TS2_MEM32(rec + (p4 ? 0x14 : 0x18)) = target;
        TS2_MEM32(rec + 0x0C) = (uint32_t)n;
    }
    pr->dir = target;
    pr->count = TS2_MEM32(rec + 0x0C);
    if (pr->n)
        g_ts2_paks_live = 1;
    if (replaced || added) {
        static int verbose = -1;
        if (verbose < 0)
            verbose = getenv("RECOMP_TS2_MODS_TRACE") && atoi(getenv("RECOMP_TS2_MODS_TRACE"));
        fprintf(stderr, "[TS2-MODS] data/%s: %d files from mods, %d of them added%s\n",
                pak, replaced + added, added, verbose ? "" : " (RECOMP_TS2_MODS_TRACE=1 lists them)");
        for (i = 0; verbose && i < pr->n; i++) {
            const Ts2ModFile *f = &g_ts2_mf[pr->file[i]];
            fprintf(stderr, "[TS2-MODS]   %s from mod %d (%s%s%s)\n", f->name, f->mod,
                    f->pak[0] ? "paks/" : "files/", f->pak, f->pak[0] ? "/" : "");
        }
        fflush(stderr);
    }
    free(ents);
    free(seen);
}

/* sub_00085DB0(path, read_into_memory, heap) mounts a pak and returns its
 * record (the last one; a P4CK pak mounted again reuses its own record and
 * still returns the last). Every record holding that path is looked at
 * afterwards; one whose directory still holds what was written is left. */
static void ts2_paks_mount(void (*mount)(void))
{
    const Ts2Paks *P = &k_ts2_paks;
    char path[160];
    uint32_t eax, count;
    int r;

    if (!g_ts2_paks_ready)
        ts2_paks_init();
    if (!g_ts2_mf_count || !P->table) {
        mount();
        return;
    }
    snprintf(path, sizeof path, "%s", TS2_PTR8(TS2_MEM32(g_esp + 4)));
    mount();
    eax = g_eax;
    count = TS2_MEM32(P->count);
    for (r = 0; r < (int)count && r < P->max && r < TS2_PAK_RECORDS; r++) {
        uint32_t name = TS2_MEM32(P->table + 32u * (uint32_t)r + 0x1C);
        if (name && !strcmp(TS2_PTR8(name), path))
            ts2_paks_patch(r);
    }
    g_eax = eax;
}

/* The mod file a directory entry serves, or -1: the record the lookup
 * named first, then the others. */
static int ts2_paks_file_of(uint32_t entry)
{
    const Ts2Paks *P = &k_ts2_paks;
    uint32_t count = TS2_MEM32(P->count), cur = TS2_MEM32(P->current);
    int first = cur >= P->table ? (int)((cur - P->table) / 32u) : -1, pass, r, k;

    for (pass = 0; pass < 2; pass++)
        for (r = pass ? 0 : first; r >= 0 && r < (int)count && r < TS2_PAK_RECORDS; r++) {
            const Ts2PakRec *pr = &g_ts2_recs[r];
            for (k = 0; k < pr->n; k++)
                if (pr->entry[k] == entry)
                    return pr->file[k];
            if (!pass)
                break;
        }
    return -1;
}

/* The entry the game's lookups give a name: P4CK paks first, as every
 * reader asks them. */
static uint32_t ts2_paks_find(uint32_t name)
{
    const Ts2Paks *P = &k_ts2_paks;
    uint32_t e;
    int pass;

    for (pass = 0; pass < 2; pass++) {
        g_esp -= 4;
        TS2_MEM32(g_esp) = name;
        g_esp -= 4;
        TS2_MEM32(g_esp) = 0;              /* return address: none */
        (pass ? P->find_p8 : P->find_p4)();
        g_esp += 4;                        /* the argument; the callee popped the return */
        e = g_eax;
        if (e)
            return e;
    }
    return 0;
}

/* sub_000864B0(name, buffer, size) reads a file from the mounted paks: up
 * to size bytes (all of size from a P4CK pak), the count read returned. A
 * mod's file is read from the mod instead. */
static void ts2_paks_read(void (*read)(void))
{
    uint32_t name, buf, size, e;
    int f;

    if (!g_ts2_paks_live || !TS2_MEM32(k_ts2_paks.count)) {
        read();
        return;
    }
    name = TS2_MEM32(g_esp + 4);
    buf = TS2_MEM32(g_esp + 8);
    size = TS2_MEM32(g_esp + 12);
    e = ts2_paks_find(name);
    f = e ? ts2_paks_file_of(e) : -1;
    if (f < 0) {
        read();
        return;
    }
    g_eax = ts2_mf_load(&g_ts2_mf[f], buf, size);
    g_esp += 4;                            /* ret */
}

/* sub_00086880(name, buffer, size) starts an overlapped read of a file in
 * the mounted paks (size rounded up to 2048) and returns non-zero once it
 * is under way; sub_00086970 polls it, and reports it done when no read is
 * pending. A mod's file is read there and then. */
static void ts2_paks_read_async(void (*start)(void))
{
    uint32_t name, buf, size, e;
    int f;

    if (!g_ts2_paks_live || !TS2_MEM32(k_ts2_paks.count)) {
        start();
        return;
    }
    name = TS2_MEM32(g_esp + 4);
    buf = TS2_MEM32(g_esp + 8);
    size = TS2_MEM32(g_esp + 12);
    e = ts2_paks_find(name);
    f = e ? ts2_paks_file_of(e) : -1;
    if (f < 0) {
        start();
        return;
    }
    ts2_mf_load(&g_ts2_mf[f], buf, (size + 0x7FFu) & ~0x7FFu);
    TS2_MEM32(k_ts2_paks.read_pending) = 0;
    g_eax = 1;
    g_esp += 4;                            /* ret */
}

/* ── Online co-op: one step per frame on every machine ────────── */

/*
 * Online co-op runs the whole game on every machine and sends only the
 * controllers (recompose src/kernel/recomp_lockstep.h), so every copy must
 * step the game by the same amount each frame. TS2 does not step by one: its
 * frame clock (frame_clock, USA sub_001ADF80) reads a vblank counter that its
 * vblank callback bumps on the host's vblank thread, and steps the game by
 * the vblanks that passed since the last frame -- 1 at 60 fps, clamped to 3
 * when a frame ran long. Two machines would step differently whenever one
 * runs a frame late. With lockstep on, the counter frame_clock reads
 * (vblank_count, USA sub_001C8190) answers the lockstep tick instead, and
 * frame_clock's entry is the frame boundary where the tick advances and the
 * controllers are latched: every frame is one step everywhere, and a machine
 * that falls behind slows the game rather than skipping ahead. The other
 * reader of vblank_count (USA sub_000DCE30) only asks whether it changed,
 * which the tick answers once a frame, as 60 fps does.
 *
 * The state the trace hashes each tick is the release's data section (its
 * globals and the zero-filled pools after them), named in overrides.inc,
 * less the words in it that are not game state (entries with no name).
 */
typedef struct Ts2StateRegion { uint32_t va, size; const char *name; } Ts2StateRegion;
extern void recomp_lockstep_ignore(uint32_t va, uint32_t size);
extern int recomp_lockstep_active(void);
extern void recomp_lockstep_frame(void);
extern uint32_t recomp_lockstep_tick(void);
extern void recomp_lockstep_add_region(uint32_t va, uint32_t size, const char *name);

/*
 * RECOMP_TS2_MEMDUMP=<prefix> with RECOMP_TS2_MEMDUMP_AT=<tick>,<tick>,...: the
 * game's heap (the contiguous window, 0x80000000 up, every mapped 64 KB of
 * it; RECOMP_TS2_MEMDUMP_RANGE=<va>-<va> for another) written at those
 * lockstep ticks to <prefix>t<tick>.bin, in the lockstep dump's format (py -m
 * tools.lockstep), for finding where the game keeps something the .data
 * dumps do not hold: the players, their weapons. A tool for finding things;
 * nothing reads it back.
 */
extern int xbox_guest_range_mapped(uint32_t va, uint32_t bytes);

static void ts2_memdump(uint32_t tick)
{
    static int ready, n;
    static uint32_t at[32], lo = 0x80000000u, hi = 0x84000000u;
    static const char *prefix;
    char path[512];
    FILE *f;
    uint32_t va, runs = 0;
    int i;

    if (!ready) {
        const char *v = getenv("RECOMP_TS2_MEMDUMP_AT"), *r = getenv("RECOMP_TS2_MEMDUMP_RANGE");

        ready = 1;
        prefix = getenv("RECOMP_TS2_MEMDUMP");
        while (prefix && v && *v && n < 32) {
            at[n++] = (uint32_t)strtoul(v, (char **)&v, 10);
            if (*v == ',')
                v++;
            else
                break;
        }
        if (r && *r) {
            lo = (uint32_t)strtoul(r, (char **)&r, 0);
            if (*r == '-')
                hi = (uint32_t)strtoul(r + 1, NULL, 0);
        }
    }
    for (i = 0; i < n && at[i] != tick; i++)
        ;
    if (i == n)
        return;
    snprintf(path, sizeof path, "%st%u.bin", prefix, tick);
    f = fopen(path, "wb");
    if (!f)
        return;
    /* Count the runs of mapped 64 KB first: the format leads with it. */
    for (va = lo; va < hi; ) {
        uint32_t end = va;

        while (end < hi && xbox_guest_range_mapped(end, 0x10000u))
            end += 0x10000u;
        if (end > va) {
            runs++;
            va = end;
        } else {
            va += 0x10000u;
        }
    }
    fwrite("LSDUMP1\n", 1, 8, f);
    fwrite(&runs, 4, 1, f);
    for (va = lo; va < hi; ) {
        uint32_t end = va;

        while (end < hi && xbox_guest_range_mapped(end, 0x10000u))
            end += 0x10000u;
        if (end > va) {
            uint32_t hdr[2] = { va, end - va };
            char name[32] = "heap";

            fwrite(hdr, 4, 2, f);
            fwrite(name, 1, 32, f);
            fwrite((const void *)((uintptr_t)va + g_xbox_mem_offset), 1, end - va, f);
            va = end;
        } else {
            va += 0x10000u;
        }
    }
    fclose(f);
    fprintf(stderr, "[TS2] memory dump at tick %u: %s\n", tick, path);
}

static void ts2_frame_clock(void (*gen)(void), const Ts2StateRegion *state)
{
    static int named;

    if (recomp_lockstep_active()) {
        if (!named) {
            named = 1;
            for (; state->size; state++)
                if (state->name)
                    recomp_lockstep_add_region(state->va, state->size, state->name);
                else
                    recomp_lockstep_ignore(state->va, state->size);
        }
        recomp_lockstep_frame();
        ts2_memdump(recomp_lockstep_tick());
    }
    gen();
}

static void ts2_vblank_count(void (*gen)(void))
{
    if (recomp_lockstep_active()) {
        g_eax = recomp_lockstep_tick();
        g_esp += 4;                        /* ret */
        return;
    }
    gen();
}

/* ── TimeSplitters 2: where this release's functions are ─────── */

/*
 * Everything above is the same in every release of the game; where it
 * attaches is not. config/<region>/overrides.inc, one per release, wraps
 * that release's functions with the hooks above (its camera_setup with
 * ts2_camera_setup, and so on) and holds its k_ts2_ui_places. Which release
 * src/recomp/gen was lifted from is in src/recomp/ts2_region.h, which
 * scripts/build.py writes with the lift.
 *
 * The lifter decides what not to generate by reading this file as text
 * (recompose tools/recomp/manual_scan.py) and does not follow the #include
 * below, so scripts/build.py hands it this file and the release's
 * overrides.inc as one: each release's functions, and only those, are
 * wrapped. A function goes into a release's overrides.inc only once it has
 * been found in that release by what it does. A release that has not found
 * one leaves its hook unused, and the lifted function runs as it is.
 */
#include "ts2_region.h"

#if defined(TS2_REGION_PAL)
#include "../config/pal/overrides.inc"
#elif defined(TS2_REGION_US)
#include "../config/us/overrides.inc"
#else
#error "src/recomp/ts2_region.h names no release this file knows; lift with scripts/build.py"
#endif
