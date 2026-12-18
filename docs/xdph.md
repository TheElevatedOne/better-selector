# Using better-selector with xdg-desktop-portal-hyprland

Add to `~/.config/hypr/xdph.conf`, then restart the portal
(`systemctl --user restart xdg-desktop-portal-hyprland`):

```
screencopy {
    custom_picker_binary = better-selector
}
```

## What xdph gives the picker

xdph starts the picker for every `SelectSources` call it cannot answer from a restore token, waits for it
to exit and reads one line from its stdout:

```
[SELECTION]<flags>/screen:<output>
[SELECTION]<flags>/window:<handle>
[SELECTION]<flags>/region:<output>@<x>,<y>,<w>,<h>
[SELECTION]<flags>/workspace-id:<id>
```

The flag `r` allows a restore token. No line means "cancelled". The windows come in the environment
variable `XDPH_WINDOW_SHARING_LIST` as `<handle>[HC>]<class>[HT>]<title>[HE>]<address>[HA>]…`; `<address>`
is the Hyprland window address as a decimal number.

Where the compositor can capture a workspace (`hyprland_workspace_image_capture_source_manager_v1`), xdph
also sets `XDPH_WORKSPACE_SHARING_LIST_V3` to `<id>[HN>]<len>:<name>[HM>]<count>:<len>:<output>…[HE>]…` with
the lengths in bytes (the older `_V2` is `<len>:<name>:<id>;…`). The variable is empty without that
support, and better-selector then shows no Workspaces tab. `<id>` is only valid while xdph runs, so
bindings keep the name.

xdph does not tell the picker which application asks. better-selector's daemon learns it from the session
bus, as a monitor:

| Message | What it tells |
|---|---|
| `org.freedesktop.portal.ScreenCast.SelectSources` (app → portal) | The asking program (through the sender's PID), its `restore_token` and `persist_mode` |
| `org.freedesktop.impl.portal.ScreenCast.SelectSources` (portal → xdph) and its reply | Which request xdph is working on: it handles one at a time, so the oldest call without a reply is the one the running picker belongs to |
| `org.freedesktop.portal.ScreenCast.Start` and the request's `Response` | The new restore token of a share that started |
| `org.freedesktop.portal.Session.Close` / `Closed` | A share ended |

With `allow_token_by_default = true` xdph passes `--allow-token`; better-selector accepts it and allows
restoring by default anyway.
