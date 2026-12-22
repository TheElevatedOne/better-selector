## Unreleased

- New: a **Remembered** tab in the picker lists every source that is kept for an app (what it is bound to, the
  app, when it was last used, whether it is being shared) with a **Forget** button, so a wrong binding can be
  dropped without the command line.

## 0.1.0

The first version.

- Added: picker for xdg-desktop-portal-hyprland (`custom_picker_binary`) with screens, windows and regions (through `slurp`)
- Added: a Workspaces tab where the portal can share a workspace (Hyprland with a recent xdph); a workspace is remembered by its name
- Added: `--wlr`, a chooser for xdg-desktop-portal-wlr (`chooser_type=simple`) with screens and windows; not run under xdpw yet
- Added: a daemon (`--daemon`) that watches the portal's D-Bus traffic, so the picker knows which program asks and with which restore token
- Added: sources of apps that keep them (OBS) are bound to their window, screen or region and picked without a dialog; a window is found again by class, program, title and initial class and title
- Added: a bound window that is not open gets no dialog; a notification tells when it opens, and the reload that follows is answered without asking
- Added: apps that are asked (Discord, browsers) get one dialog per share; repeated requests within 15 seconds get the same answer, and the last choice is preselected
- Added: `--status`, `--bindings`, `--forget ID`, `--list`, `--screenshot FILE`; per-program settings in `~/.config/better-selector/config.ini`
- Added: systemd user unit `better-selector.service`, bash, zsh and fish completions
