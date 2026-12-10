<p align="center"><img src="art/logo-dark.png" alt="Timeslip" width="760"></p>

# Timeslip

TimeSplitters 2 and TimeSplitters: Future Perfect for the original Xbox,
recompiled into native programs for Windows, macOS and Linux (including SteamOS
and the Steam Deck). You bring your own copy of each game, and it is built from
that copy on your computer. This repository and its releases contain no game
code or data. Future Perfect is in [`fp/`](fp/README.md); the two games share
the toolkit, the launcher and the tools.

Timeslip is built on [Recompose](https://github.com/Joshspeakman/recompose),
its recompilation toolkit. Both began as forks of phobos665's work; see
[Credits](#credits).

<p align="center">
<img src="docs/screenshots/mexican-mission.jpg" width="49%" alt="Mexican Mission, Arcade">
<img src="docs/screenshots/siberia-dam.jpg" width="49%" alt="Siberia's fly-by">
<img src="docs/screenshots/sparks.jpg" width="49%" alt="Firing at a wall">
<img src="docs/screenshots/handheld.jpg" width="49%" alt="The handheld scanner in Siberia's tunnel">
<img src="docs/screenshots/siberia-base.jpg" width="49%" alt="Siberia's base">
<img src="docs/screenshots/sniper.jpg" width="49%" alt="The sniper rifle at the tunnel's mouth">
</p>

Rendered at 5 times the console's resolution in widescreen, captured from the
game as it runs (the two recordings in `tests/lockstep`).

<p align="center">
<img src="docs/screenshots/launcher.png" width="45%" alt="The launcher: TimeSplitters 2's key art, its menu across the bottom">
<img src="docs/screenshots/launcher-setup.png" width="45%" alt="The first start: drop the game on it">
</p>

## Status (29 November 2026)

The latest release is
[v1.0.0-beta.4](https://github.com/Joshspeakman/timeslip/releases/tag/v1.0.0-beta.4),
a pre-release. Every release so far is **source only**: the downloads described
under [Play](#play) are not built yet. To play now, build from a clone and
install it with the install scripts ([Build it yourself](#build-it-yourself)).
Players in an online game need the same build; for beta.4 that is
`ts2 1ed430b xbr a59f743` (build the `v1.0.0-beta.4` tag; the repository's history was cleaned on 30 November 2026, which renamed the commits, so a copy built from the tag before then reports `ts2 02f7fde xbr 2dd6026` and has to be rebuilt to play online).

| | TimeSplitters 2 | Future Perfect |
| --- | --- | --- |
| Discs accepted | PAL, USA | USA |
| Played | The front end, story mode, Arcade, System Link deathmatch | The front end, story mode's first level (2401), Arcade on five maps, System Link |
| Little or no testing | Challenge, MapMaker | The other story levels, Challenge, MapMaker, vehicles and mounted guns |
| Online co-op | Story co-op | Story co-op, two-player Arcade |
| More | [What works](#what-works) | [fp/README.md](fp/README.md#where-it-is-29-november-2026-v100-beta4) |

Tested on Windows 11 (Vulkan and Direct3D 11), macOS on an M1 Pro (Metal), and
Linux in WSL on the same Windows PC (Ubuntu, Vulkan on the llvmpipe software
renderer). Linux on real hardware and the Steam Deck have not been tested.

Between machines:

- Windows and macOS: online co-op and System Link in both games, directly on a
  LAN and through an online server on the LAN; through a server on Fly.io for
  v1.0.0-beta.1.
- Windows and Linux: online co-op directly, through a server on the LAN and
  through Fly.io; TimeSplitters 2's System Link directly and through Fly.io.
- macOS and Linux: Future Perfect's online co-op through a server.

Each release's notes list what was tested for it. Not tested yet: a Mac hosting
a live game (only recordings replayed online, with the Mac hosting through a
server), hosting friends over the internet through UPnP, play against xemu or a
real console, and people playing online co-op live with controllers (the
online tests are recordings and scripts).

- [Play](#play): download, point it at your disc, play.
- [Build it yourself](#build-it-yourself): for developers working on the port.

# Play

## What you need

- TimeSplitters 2, PAL or USA: a disc image (`.iso` or `.xiso`) or a folder
  with the disc's files in it. Other releases are refused (see
  [Releases of the game](#releases-of-the-game)).
- 64-bit Windows 10 or 11, a Mac with Apple Silicon (macOS 13 or later), or
  x86-64 Linux, SteamOS included, with Vulkan drivers.
- About 450 MB of space, plus room for the game's files if you give it a disc
  image (an image is unpacked once; a folder is used where it is).

Nothing else needs installing: the download carries everything it builds the
game with.

## Download and start

These downloads are not built yet: every release so far is source only (see
[Status](#status-29-november-2026)), and GitHub Actions, which would build
them, is turned off on this repository. Until they are, build it yourself and
install it with `tools\install_windows.ps1` or `mac/install.sh` ([Installing
it, and updates](#installing-it-and-updates)). Once they are built:

Download the file for your system from the
[latest release](https://github.com/Joshspeakman/timeslip/releases/latest):

| System | File | Start |
| --- | --- | --- |
| Windows | `timeslip-<version>-windows-x86_64.zip` | Unzip it and run `timeslip.exe` |
| macOS | `timeslip-<version>-macos-arm64.tar.xz` | Unpack it, then see [macOS](#macos) below |
| Linux, SteamOS | `timeslip-<version>-linux-x86_64.tar.xz` | Unpack it and run `./timeslip` |

The first time it starts, it asks for your copy of the game: drop the disc
image or the game's folder onto its window (or onto its icon), choose **Disc
image...** or **Folder...**, or paste a path. It then builds the game, which
takes a minute or two (longer on a Steam Deck), and opens the settings. Press
**Play**. After that it opens straight to the settings.

**Windows** may say it protected your PC, because the release is not signed:
choose More info, then Run anyway.

### macOS

Move `TimeSplitters 2.app` to Applications. It is not signed with an Apple
Developer ID, so before opening it the first time, open Terminal and run

```sh
xattr -dr com.apple.quarantine "/Applications/TimeSplitters 2.app"
```

That clears the flag macOS puts on everything downloaded, from the app and the
tools it builds the game with. Then open it.

### Steam Deck and SteamOS

Unpack the release in desktop mode and run `timeslip` once to build the game.
To play from Game Mode, add `timeslip` to Steam (Add a Non-Steam Game) and give
the shortcut `icon.png` from the release folder as its icon.

## What works

For both games unless noted; Future Perfect's own list is in
[fp/README.md](fp/README.md).

- TimeSplitters 2: the front end, story mode, Arcade and System Link deathmatch
  have been played. Challenge and MapMaker have had little testing.
- 60 fps, paced the way the console paced it.
- Widescreen. The camera is widened rather than stretched, and the menus and
  HUD are laid out for 16:9.
- Rendering at up to 8x the console's 640x480.
- Frame interpolation: 120 or more frames a second on screen while the game
  itself runs at 60.
- Fullscreen and variable refresh rate (G-SYNC, FreeSync).
- Controllers and keyboard, both rebindable. Mouse look turns the player
  directly, the number keys pick weapons, and the field of view can be widened
  with the weapon in hand kept at its size.
- The PC menu (Esc, or the controller's Guide button): pause, settings and
  Quit to desktop while playing.
- [System Link](#system-link) on Windows, macOS and Linux, between them, over a
  LAN or the internet.
- [Online co-op](#online-co-op): story co-op with each player on their own
  machine and the whole screen, directly or through an online server.

## Controls

Controllers work as an Xbox pad, any kind (Xbox, PlayStation, others SDL
knows): the sticks and triggers reach the game exactly as the controller
reads them, as on the console and in xemu, with the game's own dead zone and
turning and nothing added -- at full tilt both games turn at the speed xemu
turns them (TimeSplitters 2 160 degrees a second, Future Perfect 280). White
is the left shoulder and Black the right, as Microsoft's backward
compatibility and xemu put them. The keyboard and mouse play as controller 1,
laid out like a modern PC shooter:

| Action | Keyboard and mouse |
| --- | --- |
| Move, side step | W A S D |
| Look | The mouse |
| Fire | Left mouse button |
| Aim | Right mouse button (on, and again for off) |
| Alternate fire | G, middle mouse button |
| Reload | R |
| Use (activate) | F, E, Space |
| Crouch | C, left Ctrl |
| Pick a weapon | 1 to 9: the weapons you carry, in the game's own order |
| Next / previous weapon | Mouse wheel (except while aiming a scoped weapon), Q, left and right arrows |
| Zoom in / out | Aiming a sniper rifle or another scoped weapon: the mouse wheel; also Z / X, the mouse's side buttons, up and down arrows |
| Pause the game, objectives | Enter, Tab |
| Menus | W A S D or arrows to move, Enter, Space or F to choose, Backspace to go back; or the mouse: the pointer shows in the game's menus, the wheel moves, the left button chooses, the right goes back |

These are the game's own "Default" control configuration (Options > Player
Options > Controls); change the keys in the launcher's Controls.

While playing:

| Key | |
| --- | --- |
| Esc | The PC menu: pause, settings (display, frame rate, picture, mouse) and Quit to desktop. Changes are kept when you leave it, or at once with Apply |
| F9 | Show or hide the frame rate |
| F10 | Change the frame cap: adaptive, 60, 30, off |
| F11 | Save a screenshot and a capture of the frame, for bug reports |
| Alt+Enter | Switch between fullscreen and a window |

From a controller the PC menu opens and closes on the Guide button (Xbox, PS,
Home), or on Back and Start pressed together where the system keeps the
Guide button for itself (Windows' Game Bar, Steam). In it the d-pad or the
left stick moves, A chooses (on a slider, A and then left and right change
it), B goes back or closes it, LB and RB change the tab and Start resumes;
the button that closed it does nothing in the game until it is let go.

## Settings

The launcher is one for both games. It shows the picked game's key art behind
a menu across the bottom: Play, Graphics, Controls, Play Together, Saves,
Extras, Updates (when the install has an updater) and Quit. Left and right (or
the d-pad) move along the menu, Enter or A chooses, Tab or LB/RB changes the
game, and so does a click on the other game's logo at the menu's right. It
remembers the last game picked. Everything in the menu is that game's, each
with its own settings file and its own keys (`titles\<id>.input.json` once
you change one). The renderer is in Graphics > Advanced on Windows: Vulkan (the
default) or Direct3D 11; so is the in-game menu's (Esc > Display > Advanced >
Renderer, from the next start). Linux draws with Vulkan. The Mac draws with
Metal by default; Vulkan through MoltenVK can be chosen in Graphics > Advanced.
Its Graphics:

| Setting | What it does |
| --- | --- |
| Resolution | Renders at 1 to 8 times 640x480 and filters down. 2 is much sharper and costs little |
| Widescreen | 16:9, with the wider camera and menus |
| Texture sharpness | Anisotropic filtering, 1 to 16 |
| Frame rate | Adaptive (the default), 60, 30, or uncapped |
| Show frame rate | Start with the counter on |
| Fullscreen | Borderless fullscreen |
| Variable refresh rate | In fullscreen, an even 60 on a high refresh display. It has to be on in the display's driver too |
| Frame interpolation | 2 shows twice the game's frames, up to 4. 1 is off. Best with variable refresh |

The game runs its logic once a frame, so an uncapped frame rate makes it run
fast. Use frame interpolation for smoother motion instead.

To keep the front end at 4:3 between bars while the levels are 16:9, add
`ts2_menus = 43` to the settings file (see [Where things are
kept](#where-things-are-kept)).

### Extras

The launcher's Extras shows manuals, videos, pictures and links you put in a
game's Extras folder, and opens each with the program your system has for it
(a PDF reader, a video player, the browser). When the folder is empty, Extras
shows where it is, and Y (or O) opens it:

| | TimeSplitters 2 | Future Perfect |
| --- | --- | --- |
| Windows | `%APPDATA%\xboxrecomp\extras\4553000A` | `%APPDATA%\xboxrecomp\extras\45410066` |
| macOS | `~/Library/Application Support/xboxrecomp/extras/4553000A` | `.../extras/45410066` |
| Linux | `~/.local/share/xboxrecomp/extras/4553000A` | `.../extras/45410066` |

An install can bring its own too, in `extras\<id>` beside the launcher; those
are listed first. Every file and folder is one item:

- PDF, EPUB and XPS files are manuals; MP4, MKV, WebM, MOV and AVI files are
  videos; JPEG, PNG, GIF and WebP files are pictures; `.url` files are links;
  a folder opens in the file browser.
- A picture with the same name as another file (`manual.jpg` beside
  `manual.pdf`) is that file's tile picture. A folder's is the first picture
  in it. Without one, the tile shows the game's key art.

An `extras.json` in the folder names, orders and sorts them, and adds links
that are not files. Items it names come first, in its order; the rest follow
by name:

```json
{ "items": [
    { "title": "Instruction manual", "file": "manual.pdf", "section": "Manuals",
      "picture": "manual-cover.jpg", "about": "The manual from the game's case." },
    { "title": "Making of", "url": "https://example.com/making-of", "section": "Behind the scenes" }
] }
```

`section` is the tab it is under (by default Manuals, Videos, Gallery, Links
or Other, from the kind of file); `about` is the line shown when it is
selected.

## System Link

Both games, on Windows, macOS and Linux, and between them (tests and details
in [docs/multiplayer.md](docs/multiplayer.md)).

One player hosts a session and everyone else joins it. Up to 16 copies can be
in one session. In the launcher's Play Together:

- Host a session. The launcher shows the address to give the others: your PC's
  address on your own network, and your internet address once your router
  answers. With Open the router on (the default), the game asks your router
  (over UPnP) to forward UDP port 27610 while you host. If your router does not
  support UPnP, forward that port to your PC yourself.
- Join a session. Enter the host's address, with `:port` at the end if they do
  not use 27610. A joining player does not need to open anything.
- Join code. Optional. If the host sets one, only players who enter the same
  word can join.

Then everyone presses **Start Game**, the last row of Play Together, and opens
System Link from the game's own menus, as on a console. (Play, on the main
menu, always starts a game on your own.) Any player can host the game there, not only the one who hosts the
session. The session ends when its host quits.

### Through an online server

Instead of the host opening a port, everyone can connect to one online server.
In Play Together, set Connect to Through an online server, type the Server
address and a Session code of four or more characters; everyone playing types
the same two. It works for System Link and for online co-op. With a server,
Host and Join both connect to it, and the game decides who hosts the match.

One person sets the server up, once. Press up from the first row of Play
Together, to Set up a server: the launcher shows the steps for Fly.io and opens
the server's folder. The setup script there (`deploy.ps1` on Windows,
`deploy.sh` on macOS and Linux) signs in to Fly, makes the server and prints
its address. At Fly's prices it costs about $4.20 a month (a small machine and
the dedicated IPv4 address UDP needs), on Fly's Pay As You Go plan: the Free
plan has no dedicated IPv4 addresses. The server can also run on any machine
your friends can reach on UDP port 27630, with Python 3. The toolkit's
[online_server/README.md](https://github.com/Joshspeakman/recompose/blob/main/tools/online_server/README.md)
has the details and the steps by hand.

Copies of this port can play each other without anything else. To play
against xemu or a real console, you also need your console's `XboxLANKey` in
`%APPDATA%\xboxrecomp\keys.ini` as `lan_key = ...`. The details are in the
toolkit's
[system-link.md](https://github.com/Joshspeakman/recompose/blob/main/docs/technical/system-link.md).

## Online co-op

Two players, each on their own machine, play the game's split-screen co-op:
TimeSplitters 2's Story co-op, and Future Perfect's Story co-op and two-player
Arcade. Both machines run the whole game and send each other only the
controllers, and each player has the whole screen. In Play Together one player
chooses **Host online co-op** and the other **Join online co-op** with the
host's address (UDP port 27620, opened on the host's side as for System Link),
or both connect through an online server as above, and both press **Start
Game** in Play Together. Then choose two players in the game's own menus, as on
one console.

Both copies must be the same build. The settings that change the game
(widescreen, field of view, crosshair, the co-op view) are the host's for the
session; a joiner's own settings file is not changed. How it works and what
was measured: [docs/multiplayer.md](docs/multiplayer.md#online-co-op) and
[fp/README.md](fp/README.md#online-co-op).

## Where things are kept

The built game, its saves and the logs are in one folder per user:

| | |
| --- | --- |
| Windows | `%LOCALAPPDATA%\xboxrecomp\builds\4553000A\` |
| macOS | `~/Library/Application Support/xboxrecomp/builds/4553000A/` |
| Linux | `~/.local/share/xboxrecomp/builds/4553000A/` |

In it, `game/UDATA/4553000a/` holds your saves, `build.log` is the build's
log and `timeslip.log` the game's. Your own disc or folder is never
written to.

The settings and controls are kept apart from the build:

| | Settings | Controls |
| --- | --- | --- |
| Windows | `%APPDATA%\xboxrecomp\titles\4553000A.conf` | `%APPDATA%\xboxrecomp\input_bindings.json` |
| macOS | `~/Library/Application Support/xboxrecomp/titles/4553000A.conf` | `~/Library/Application Support/xboxrecomp/input_bindings.json` |
| Linux | `~/.config/xboxrecomp/titles/4553000A.conf` | `~/.config/xboxrecomp/input_bindings.json` |

Future Perfect's are the same with `45410066` in place of `4553000A`. Keys
changed in the launcher are kept per game, in `titles/<id>.input.json` beside
the settings file, and read before `input_bindings.json`.

## Updating

Download the new release and start it. It sees that the game was built by an
older release and offers **Build again**, with your disc remembered. Saves and
settings carry over. An install made from a clone (the only kind until the
downloads are built) updates from the launcher's **Updates** instead; see
[Installing it, and updates](#installing-it-and-updates).

## Problems

- The disc is refused: it is not one of the releases below. Please open an
  issue with the title, region and SHA-1 the message shows.
- The build fails: open an issue and attach `build.log` (see [Where things
  are kept](#where-things-are-kept)).
- A black window and nothing else: attach `timeslip.log` from the same
  folder.
- A rendering bug in one place: press F11 there, and attach the `.bmp` and
  `.d3dcap` files it writes beside the game.

## Releases of the game

The game is recognised by the SHA-1 of its `default.xbe`:

| Release | `default.xbe` SHA-1 |
| --- | --- |
| PAL | `2809eb147385723eaa90c425be89ee4db033fc5a` |
| USA (NTSC) | `3ec95fe3ae9e7794d83a5b489ad8583f352e0c18` |
| Future Perfect, USA | `daf0bcc57b6e93a7ebf5498074c8a9e7dc90381e` |

Any other disc, such as the Japanese release or another revision, is refused.

# Build it yourself

For working on the port. This builds the same game by hand, from a clone,
against the [Recompose](https://github.com/Joshspeakman/recompose)
toolkit (`recompose/` here): the build translates the game's code to C, then
compiles it.

## What you need to build

TimeSplitters 2, PAL or USA, extracted from your disc. The build reads
`default.xbe` to tell which release it is, and stops if it is neither.

Windows 10 or 11, 64-bit:

- Visual Studio 2022 or 2019 with the Desktop development with C++ workload
- [CMake](https://cmake.org/download/) 3.20 or newer, on PATH
- Python 3.10 or newer with `capstone`: `py -3 -m pip install capstone`
- Git

macOS on Apple Silicon:

- Xcode's command line tools: `xcode-select --install`
- CMake, Ninja and OpenSSL from Homebrew: `brew install cmake ninja openssl@3`
- The [LunarG Vulkan SDK](https://vulkan.lunarg.com/sdk/home#mac), installed
  system-wide. It provides the shader compiler and SPIRV-Cross, which the
  Metal renderer uses, and the Vulkan loader and MoltenVK the app bundles for
  the renderer kept under Graphics > Advanced (Metal is the Mac's default).
- Python 3.10 or newer with `capstone`, and `pillow` for the app's icon
  (made from your disc). Homebrew's Python will not install packages
  globally, so use a virtual environment:
  `python3 -m venv ~/.venvs/recomp && ~/.venvs/recomp/bin/pip install capstone pillow`

Linux, x86-64:

- GCC or Clang, CMake 3.20 or newer, Ninja, pkg-config, Git, curl
- Development headers for X11 and Wayland, PulseAudio or PipeWire, OpenSSL,
  FreeType and fontconfig
- Vulkan drivers (Mesa's RADV, ANV, or NVIDIA's own)
- Python 3.10 or newer with `capstone`, in a virtual environment as on macOS:
  `python3 -m venv ~/.venvs/recomp && ~/.venvs/recomp/bin/pip install capstone`

On Debian or Ubuntu that is

```sh
sudo apt install build-essential cmake ninja-build pkg-config git curl python3-venv \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev \
    libxfixes-dev libxtst-dev libxkbcommon-dev libwayland-dev wayland-protocols \
    libegl-dev libdrm-dev libgbm-dev libpulse-dev libasound2-dev libudev-dev \
    libssl-dev libfreetype-dev libfontconfig-dev
```

SteamOS has no compiler, and its system is read-only, so build inside the
Freedesktop SDK, which runs as a Flatpak and has all of the above. It is
often installed already, because Flatpak apps such as VS Code use it; if
`flatpak list` does not show `org.freedesktop.Sdk` 25.08, install it with
`flatpak install flathub org.freedesktop.Sdk//25.08`. Open a shell in it from
Konsole:

```sh
flatpak run --filesystem=home --share=network --device=dri \
    --socket=wayland --socket=fallback-x11 --socket=pulseaudio \
    --command=bash org.freedesktop.Sdk//25.08
```

and do everything below in that shell, venv included. The game it builds also
runs outside it, straight from SteamOS.

## Build

```sh
git clone --recursive https://github.com/Joshspeakman/timeslip.git
cd timeslip
```

Copy the extracted disc into a folder called `game`, so that `game/default.xbe`
exists with `data/`, `music/` and the rest beside it.

On Linux, fetch the shader compiler first (once; distributions do not package
it):

```sh
bash recompose/tools/linux/fetch_dxc.sh
```

Then:

```sh
py -3 scripts/build.py                        # Windows
~/.venvs/recomp/bin/python scripts/build.py   # macOS and Linux
```

The first run translates the game, which takes a few minutes, then compiles
it, which takes longer. Later runs only recompile. The program ends up in
`build/Release/`:

| | Windows | macOS and Linux |
| --- | --- | --- |
| The game | `timeslip.exe` | `timeslip` |
| Settings window for both games, then the one picked | `timeslip_launcher.exe` | `timeslip_launcher` |

If your extracted games live somewhere else, `game` can be a link to the folder
(`ln -s "/path/to/TimeSplitters 2" game`), or pass `--game DIR` to the build and
set `RECOMP_GAME_DIR` when you play.

If you cloned without `--recursive`, run `git submodule update --init --recursive`.

### Installing it, and updates

On Windows, `tools\install_windows.ps1` installs what you built into
`%LOCALAPPDATA%\Programs\Timeslip` with Start menu and desktop shortcuts (their
icon a square of the game's key art, which the game's and the launcher's windows
and taskbar buttons show too) and an entry in Settings > Apps; on a Mac, `mac/install.sh` makes one app, `Timeslip.app`, with both
games in its launcher (mac/README.md). `tools\build_windows.ps1` builds
again with the same toolchain. Future Perfect (`fp/`) installs beside it with
`-Title fp` on both (`tools\build_windows.ps1 -Title fp`, then
`tools\install_windows.ps1 -Title fp`, into
`%LOCALAPPDATA%\Programs\Timeslip Future Perfect` as "TimeSplitters Future
Perfect"), with its own shortcuts, icon and updater; on a Mac it is in
`Timeslip.app` already (`mac/install.sh --title fp` still makes it an app of
its own).

The launcher's **Updates** offers the newest
[release](https://github.com/Joshspeakman/timeslip/releases) (pre-releases
included) when it is newer than what is installed, and installs it: it moves
your clone to that release, lifts and builds the game again from your own disc,
and reinstalls, keeping your saves and settings. It never builds over changes
of your own, and a clone already past the release stays where it is.

## Running a build of your own

The controls and settings are the ones in [Play](#play). Every setting is also
a line in the settings file and an environment variable, which wins over the
file:

| Setting | File | Environment |
| --- | --- | --- |
| Resolution | `resolution_scale` | `RECOMP_RES_SCALE` |
| Widescreen | `widescreen` | `RECOMP_WIDESCREEN` |
| Renderer | `renderer` (`auto`: Vulkan on Windows and Linux; `d3d11`, `vulkan`; a Mac: `metal`, the default, or `moltenvk`) | `RECOMP_D3D8_BACKEND` |
| Texture sharpness | `anisotropy` | `RECOMP_ANISO` |
| Post-processing (the game's soften pass) | `post_soften` (`sharp`, `console`, `off`) | `RECOMP_POST_SOFTEN` |
| Crosshair always on with the mouse (Esc menu > Mouse) | `crosshair` (1, 0: only while aiming) | `RECOMP_CROSSHAIR` |
| Brightness (Esc menu > Picture, changed while playing) | `picture_brightness` (-50 to 50; 0, the game's) | `RECOMP_PICTURE_BRIGHTNESS` |
| Contrast | `picture_contrast` (percent, 50 to 150; 100) | `RECOMP_PICTURE_CONTRAST` |
| Saturation | `picture_saturation` (percent, 0 grey to 200; 100) | `RECOMP_PICTURE_SATURATION` |
| Gamma | `picture_gamma` (x 100, 50 to 200; 100; higher brightens the mid-tones) | `RECOMP_PICTURE_GAMMA` |
| Frame rate | `frame_cap` (0 for uncapped) | `RECOMP_FPS_CAP` |
| Show frame rate | `fps_overlay` | `RECOMP_FPS_OVERLAY` |
| Fullscreen | `fullscreen` | `RECOMP_FULLSCREEN` |
| Variable refresh rate | `vrr` | `RECOMP_VRR` |
| Frame interpolation | `frame_interp` | `RECOMP_FRAME_INTERP` |
| 4:3 front end | `ts2_menus = 43` | `RECOMP_TS2_MENUS=43` |

The settings and controls files are as in [Where things are
kept](#where-things-are-kept);
the controls' format is in `recompose/docs/technical/input-binding.md`. What
differs from a release:

| | Windows | macOS and Linux |
| --- | --- | --- |
| Saves | `game\UDATA\4553000a\` | `game/UDATA/4553000a/` |
| Log, when not started from a terminal | `build\Release\timeslip.log` | `build/Release/timeslip.log` |

System Link without the launcher:

```text
host: RECOMP_SYSLINK=host [RECOMP_SYSLINK_PORT=27610] [RECOMP_SYSLINK_CODE=word]
join: RECOMP_SYSLINK=join RECOMP_SYSLINK_HOST=81.2.3.4[:port] [RECOMP_SYSLINK_CODE=word]
```

## Other releases of the game

Each release the build accepts has a folder of addresses inside its
`default.xbe`: function entry points, XDK functions and the places this
repository's fixes attach to.

| Release | Addresses |
| --- | --- |
| PAL | `config/pal/` |
| USA (NTSC) | `config/us/` |

Another disc needs a folder of its own. The build stops and prints the SHA-1;
please open an issue with it.

## Updating a clone

```sh
git pull
git submodule update --init --recursive
py -3 scripts/build.py --relift
```

On macOS and Linux, use `~/.venvs/recomp/bin/python` in place of `py -3`. `--relift`
translates the game again, which is needed whenever the toolkit or `config/`
changes.

## Making a release

Pushing a version tag (`git tag v1.0 && git push origin v1.0`) runs
`.github/workflows/release.yml`, which builds the Windows, macOS and Linux
downloads from `release/timeslip.json` and attaches them to the tag's GitHub
release. No game files are involved. GitHub Actions is turned off on this
repository for now, so a tag only makes a source release; no tag here has
built the downloads yet. How the downloads work is in the toolkit's
[self-build-release.md](https://github.com/Joshspeakman/recompose/blob/main/docs/technical/self-build-release.md).

## Build problems

- "no default.xbe in ...": the disc's files are not in `game/`.
- Linux, "DXC (the shader compiler) is missing": run
  `bash recompose/tools/linux/fetch_dxc.sh`, then build again.

# Credits

Timeslip began as a fork of [split2-recomp](https://github.com/phobos665/split2-recomp)
by phobos665, and Recompose as a fork of
[DirectXbox-Recomp](https://github.com/phobos665/DirectXbox-Recomp) by
phobos665 and its contributors. Their history is kept in both repositories.
Since November 2026 the two are developed separately and nothing is sent
back upstream. Thank you to phobos665 and everyone who worked on the
originals; phobos665 can be supported on [Ko-fi](https://ko-fi.com/phobos665).

Timeslip's own icon, logo and box art (`art/`), for the app, its shortcuts
and this repository, are drawn by `tools/art/make_art.py` and set in
[Exo 2](https://github.com/googlefonts/Exo-2.0) (SIL Open Font License,
`tools/art/fonts/OFL.txt`).

The launcher's pictures are the games' key art and clear logos, and the
desktop icon a square of the key art, from the
[LaunchBox Games Database](https://gamesdb.launchbox-app.com/):
`tools/fetch_art.py` downloads them into the launcher's art folder when the
game is installed (`tools/install_windows.ps1`; `-NoArt` leaves them out). Its
list says which pictures and where they are; the pictures themselves are not
in this repository or its releases. `tools/make_disc_art.py` (and
`mac/make_art.sh` on a Mac) also makes a logo from your own copy of the game,
which the launcher uses when the key art could not be fetched, and Future
Perfect's controller button pictures, which its hints show with a controller.
Without any of them the launcher writes the game's name.

# Legal

TimeSplitters 2 and TimeSplitters: Future Perfect are trademarks of their
owners; Timeslip is not affiliated with or endorsed by them. You need your own
copy of each game. Do not share the
game's files, the built game, a clone's `src/recomp/` (it is the game's
translated code) or anything in `build/`. This repository, its releases and
Recompose contain no game code or assets.

The code in this repository is licensed under the GNU General Public License
v3.0, as the original was; see [LICENSE](LICENSE). That covers the files
committed here, not the game.
