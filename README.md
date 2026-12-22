# better-selector

![Static Badge](https://img.shields.io/badge/CLAUDE-VIBECODED?style=for-the-badge&logo=claude&label=VIBECODED&labelColor=%23333333&color=%23de7356) [![AUR Version](https://img.shields.io/aur/version/better-selector-bin?style=for-the-badge&logo=archlinux)](https://aur.archlinux.org/packages/better-selector-bin) [![AUR Version](https://img.shields.io/aur/version/better-selector-git?style=for-the-badge&logo=archlinux)](https://aur.archlinux.org/packages/better-selector-git)

A screen-share picker for [xdg-desktop-portal-hyprland][xdph] (and, untested so far,
[xdg-desktop-portal-wlr][xdpw]) that remembers. It replaces the dialog that
OBS, Discord, browsers and every other Wayland app open when they want to capture a window or a screen, and
answers for you when it already knows the answer, the way capture works on Windows.

![The picker asking what to share with OBS, with the window it got the last time preselected](docs/screenshots/picker.png)

## Sections

- **[What it does](#what-it-does)**
- **[How it works](#how-it-works)**
- **[Installation](#installation)**
- **[Setup](#setup)**
- **[Usage](#usage)**
- **[Configuration](#configuration)**
- **[Limits](#limits)**
- **[Building](#building)**
- **[License](#license)**

## What it does

- **OBS keeps its sources.** Every capture source is bound to its window (or screen, workspace, or region) the
  first time you pick it. After that the source gets its window without a dialog: after an OBS restart, after the window
  was closed and opened again, after a reboot.
- **A closed window is not a question.** When OBS starts and a bound window is not open, no dialog comes up
  and the binding is kept. When the window opens, you get a notification; reloading the source then picks it
  without asking.
- **Discord asks once per share.** Apps that do not keep sources are asked every time you start a share, but
  only once: Discord's second and third request for the same share get the same answer. The window you
  shared the last time is preselected, so <kbd>Enter</kbd> is enough.
- **Workspaces can be shared** where the compositor and the portal can capture them (Hyprland with a recent
  xdph): the picker then has a Workspaces tab. Without that support the tab is not there. A workspace is
  remembered by its name.
- **Windows are found again by what they are**, not by a handle that changes: window class, program
  (`/proc/<pid>/exe`), title, initial class and title, and the exact window while it stays open. With several
  windows of one program, the title decides.
- **Follows the GTK theme**: square corners, no title bar, theme colours.

## How it works

xdph starts the picker without saying which application asks. So better-selector has two parts in one binary:

| Part | Started by | What it does |
|---|---|---|
| Picker | xdph, for each request it cannot restore itself | Asks the daemon; prints the answer, or shows the dialog |
| Daemon (`--daemon`) | you (or the picker, on first use) | Watches the portal's D-Bus traffic to learn who asks, with which restore token; keeps the bindings; watches Hyprland for windows that close and open |

The daemon only listens on the session bus (as a D-Bus monitor); it never answers portal calls itself. An app
that passes `persist_mode = 2` to the portal (OBS does) is treated as "keeps its sources", everything else is
asked. You can override that per program.

## Installation

Requirements: Hyprland with xdg-desktop-portal-hyprland, GTK 3. `slurp` is optional (region sharing).
Sway, river, labwc and other compositors that use xdg-desktop-portal-wlr: see
[Other compositors](#other-compositors).

| Package | Contents |
|---|---|
| [`better-selector-bin`](https://aur.archlinux.org/packages/better-selector-bin) | the release binary from GitHub |
| [`better-selector-git`](https://aur.archlinux.org/packages/better-selector-git) | built from the latest commit |

Other distributions: download `better-selector-<version>-linux-x86_64.tar.gz` from the [releases][releases] and
copy its `bin/`, `lib/` and `share/` folders into `/usr`, or [build it](#building).

## Setup

1. Tell xdph to use it. In `~/.config/hypr/xdph.conf` (the portal's own file, still in the hyprlang format):

   ```ini
   screencopy {
       custom_picker_binary = better-selector
   }
   ```

2. Start the daemon with your session. In your Hyprland config (`~/.config/hypr/hyprland.lua`):

   ```lua
   hl.on("hyprland.start", function()
       hl.exec_cmd("better-selector --daemon")
   end)
   ```

   or `systemctl --user enable --now better-selector.service`. Without either, the picker starts the daemon
   on the first request; that first request is then a plain dialog.

3. Restart the portal: `systemctl --user restart xdg-desktop-portal-hyprland`. Running shares end.

More about the portal side is in [docs/xdph.md](docs/xdph.md).

### Other compositors

**xdg-desktop-portal-wlr** (Sway, river, labwc, Wayfire, ...) can start a chooser of your choice. In
`~/.config/xdg-desktop-portal-wlr/config`:

```ini
[screencast]
chooser_type = simple
chooser_cmd = better-selector --wlr
```

Start the daemon with your session (`better-selector --daemon` or the systemd unit) and restart the portal.
Windows are offered when the compositor has `ext-foreign-toplevel-list-v1` and your xdpw can share windows
(`man 5 xdg-desktop-portal-wlr` then lists `Window:` for choosers). There is no Region and no Workspaces
tab: xdpw takes a screen or a window. This mode is written from xdpw's documentation and has not run under
xdpw yet; `better-selector --wlr --list` shows what it would offer.

**Plasma, GNOME, niri with the GNOME portal, COSMIC**: their portals bring their own dialog and have no
setting for another picker, so better-selector does not work there.

## Usage

```
Usage: better-selector [OPTION]
Screen-share picker for xdg-desktop-portal-hyprland and xdg-desktop-portal-wlr that remembers
what each app shares. Without an option it is the picker of xdph: it prints
"[SELECTION]<flags>/<target>" to stdout, or nothing when cancelled.

  -w, --wlr             be the chooser of xdg-desktop-portal-wlr (chooser_type=simple):
                        prints "Monitor: <output>" or "Window: <identifier>"
  -l, --list            print the screens, windows and workspaces the picker would offer
      --screenshot FILE render the picker with sample data to a PNG file
      --allow-token     accepted for xdph (allow_token_by_default); restoring is on by default
  -v, --version         show the version
  -h, --help            show this help
```

```console
$ better-selector --bindings
ID        APP            STATE    LAST USED   TARGET
3f9a12c4  obs            sharing  2026-12-18  window kitty — logs
a01b77de  obs            waiting  2026-12-18  window steam_app_1245620 — ELDEN RING
```

`sharing` means the source captures its window right now, `waiting` that the window is not open, `idle` that
the app is not running. `better-selector --forget a01b77de` removes a binding; the source is asked again the
next time.

The picker shows the same list in its **Remembered** tab, with a **Forget** button on every source:

![The Remembered tab: three remembered sources of OBS and Discord, each with a Forget button](docs/screenshots/remembered.png)

In the dialog: <kbd>Enter</kbd> or a double click shares the selected row, <kbd>Esc</kbd> cancels.

## Configuration

Optional, in `~/.config/better-selector/config.ini`. The file is not created for you; a commented copy is
installed as `/usr/share/better-selector/config.ini.example`. Restart the daemon after a change.

| Key | Default | Description |
|---|---|---|
| `mode` | `auto` | `auto`: remember for apps that keep sources, ask the others. `ask`, `remember`: force one |
| `reuse_seconds` | `15` | Ask mode: requests of the same app within this time after an answer get the same answer |
| `when_missing` | `wait` | Remember mode, window not open: `wait` answers nothing and notifies when it opens, `ask` shows the dialog |
| `prune_days` | `180` | `[defaults]` only: forget sources not used for this long; `0` keeps them forever |

`[defaults]` applies to every program, `[app:<name>]` to one. The name is the basename of the program's
executable, as `better-selector --status` shows it:

```ini
[defaults]
reuse_seconds = 15

[app:Discord]
reuse_seconds = 30

[app:obs]
when_missing = ask
```

The bindings are in `~/.local/state/better-selector/state.json`.

## Limits

- **A running capture cannot be moved to another window.** When a bound window opens while OBS is running,
  OBS has to ask again: open the source's properties and press its reload button. The request that follows
  is answered without a dialog for 2 minutes after the notification.
- **Reloading a source in OBS resets its token.** A reload that is not the one above counts as a new source
  and is asked.
- The requesting program is only known while the daemon runs. A request the daemon did not see is a plain
  dialog.
- **An empty workspace does not exist in Hyprland.** A source bound to a workspace waits, like one for a
  closed window, until a window is on that workspace again.
- **Workspaces need a compositor that can capture one.** Today that is Hyprland. Plasma (its "workspace" is
  all screens together), niri, GNOME and the wlr portal have no such capture, so no picker can offer it there.
- **Outside Hyprland** a window is known by its class and title only (no program, no exact window), and
  there is no notification when a remembered window opens again.
- Window thumbnails are not implemented.

## Building

You need CMake, Ninja, a C++20 compiler, GTK 3, `wayland-client` and `nlohmann-json`
(`sudo pacman -S cmake ninja gtk3 wayland nlohmann-json`).

```sh
git clone https://github.com/TheElevatedOne/better-selector.git
cd better-selector
cmake -S . -B build -G Ninja -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
ctest --test-dir build        # unit tests, and an end-to-end test on a private D-Bus session
sudo cmake --install build
```

## License

[GPL-3.0-or-later](LICENSE).

[xdph]: https://github.com/hyprwm/xdg-desktop-portal-hyprland
[xdpw]: https://github.com/emersion/xdg-desktop-portal-wlr
[releases]: https://github.com/TheElevatedOne/better-selector/releases
