# cruor-wm

Minimal, low-RAM Wayland desktop environment built for **CruorLinux** (`C99` + `wlroots 0.20`, current release `v0.3.1`).

![cruor-wm crimson-noir desktop](screens/desktop-crimson.png)

## Components

- `cruorwm` — tiling & floating Wayland compositor (6 workspaces, `XWayland`, UNIX socket IPC)
- `cruorbar` — native Wayland SHM + Cairo/Pango bar (`APPS` launcher, workspaces `1..6`, CPU & RAM `used/total`, clock; configurable `bottom`, `top`, `left`, or `right` placement)
- `cruor-theme` — switches `cruorwm`, `cruorbar`, `labwc`, `foot`, `fuzzel`, and `fastfetch` across 5 dark palettes:
  - `crimson-noir` (default)
  - `forest-abyss`
  - `midnight-slate`
  - `amber-ember`
  - `plum-obsidian`
- `cruor-browser` — launches `$BROWSER` or the first installed browser (`firefox`, `ungoogled-chromium`, `chromium`, `epiphany`)
- `fastfetch` ASCII spire logo installed to `/usr/share/cruor-wm/fastfetch/logo.txt`

## More Themes

| `forest-abyss` (`bar_position = left`) | `midnight-slate` (`fuzzel`) |
|---|---|
| ![forest-abyss](screens/desktop-forest.png) | ![midnight-slate](screens/desktop-midnight.png) |

## Configuration & Keybindings

Config file: `~/.config/cruor-wm/cruorwm.conf` (default template: `/usr/share/cruor-wm/cruorwm.conf`).
Reload live with `Mod + Shift + r`.

```ini
mod = Alt|Super
bar_position = bottom
bar_show_cpu = true
bar_size = 0
repeat_rate = 25
repeat_delay = 450
focus_follows_mouse = false

bind = Mod+Return, exec, foot
bind = Mod+f, exec, fuzzel
bind = Mod+b, exec, cruor-browser
bind = Mod+q, close
```

Default bindings (`Mod` = `Alt` or `Super`):

| Key | Action |
|---|---|
| `Mod + Return` | Open `foot` terminal |
| `Mod + Shift + Return` | Promote window to master |
| `Mod + f` | App launcher (`fuzzel`) |
| `Mod + b` | Browser (`cruor-browser`) |
| `Mod + t` / `Mod + n` | Theme menu / next theme |
| `Print` | Region screenshot to clipboard (`grim` + `slurp` + `wl-copy`) |
| `Shift + Print` | Full screenshot to clipboard |
| `XF86AudioRaiseVolume` / `LowerVolume` / `Mute` | Volume control (`wpctl`) |
| `XF86MonBrightnessUp` / `Down` | Brightness control (`brightnessctl`) |
| `Mod + 1..6` | Switch workspace `1..6` |
| `Mod + Shift + 1..6` | Move window to workspace `1..6` |
| `Mod + Space` | Toggle floating mode |
| `Mod + Shift + f` | Fullscreen |
| `Mod + j` / `Mod + k` / `Mod + Tab` | Cycle windows |
| `Mod + Shift + r` | Reload config and theme |
| `Mod + q` / `Mod + F4` | Close window |
| `Mod + Shift + e` | Exit `cruorwm` |
