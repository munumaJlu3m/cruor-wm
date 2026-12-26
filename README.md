# cruor-wm

Minimal, low-RAM Wayland desktop environment built for **CruorLinux** (`C99` + `wlroots 0.20`, current release `v0.4.0`).

![cruor-wm crimson-noir desktop](screens/desktop-crimson.png)

## Components

- `cruorwm` — tiling & floating Wayland compositor (6 workspaces, `tile`/`monocle`/`grid`/`center` per-workspace layouts, scratchpad, sticky windows, window rules, output rules, resize mode, `XWayland`, `ext-session-lock-v1`, `wlr-screencopy-v1`, `wlr-data-control-v1`/`ext-data-control-v1`, `primary-selection`, `xdg-output`, `output-management`, `pointer-constraints`, `relative-pointer`, `idle-notify`/`idle-inhibit`, `gamma-control`, `linux-drm-syncobj`, `tearing-control`, authenticated UNIX socket IPC)
- `cruorbar` — double-buffered Wayland SHM + Cairo/Pango bar (`APPS` launcher, workspaces `1..6` with urgent indicators and scroll switching, active window bottom underline, modular `gpu`/`kb`/`bat`/`cpu`/`ram`/`clock`/`vol` segments, IPC OSD overlay; configurable `bottom`, `top`, `left`, or `right` placement)
- `cruorctl` — lightweight IPC CLI (`ws`, `layout`, `focus`, `resize`, `osd`, `outputs`, `clients`, `state`, `kb_next`, `subscribe`, `reload`, `quit`)
- `cruor-theme` — switches `cruorwm`, `cruorbar`, `labwc`, `foot`, `fuzzel`, `mako`, `swaylock`, `btop`, GTK3/GTK4 preferences, TTY ANSI palette, and `fastfetch` across 5 dark palettes:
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
Reload live with `Mod + Shift + r`. Custom `bind =` lines merge with defaults; use `clear_binds = true` to start blank or `unbind = MOD+KEY` to drop one binding.

```ini
mod = Alt|Super
bar_position = bottom
bar_show_cpu = true
bar_size = 0
bar_modules = gpu kb bat cpu ram clock
bar_sep =
master_ratio = 0.55
nmaster = 1
smart_gaps = false
smart_borders = false
kb_layout = us
# kb_options = grp:alt_shift_toggle
repeat_rate = 25
repeat_delay = 450
focus_follows_mouse = false
natural_scroll = false
tap_to_click = true
xcursor_size = 24

# output = DP-1, 1920x1080@144, 0x0, 1, vrr
# rule = pavucontrol, float|center
# exec_once = mako
```

Default bindings (`Mod` = `Alt` or `Super`):

| Key | Action |
|---|---|
| `Mod + Return` | Open `foot` terminal |
| `Mod + Shift + Return` | Promote window to master |
| `Mod + f` / `Mod + p` | App launcher (`fuzzel`) / system hub (`cruor-menu`) |
| `Mod + b` | Browser (`cruor-browser`) |
| `Mod + t` / `Mod + n` | Theme menu / next theme |
| `Mod + Ctrl + l` | Lock screen (`swaylock`) |
| `Print` / `Shift + Print` | Region / full screenshot to clipboard (`grim` + `slurp` + `wl-copy`) |
| `XF86Audio*` / `XF86MonBrightness*` | Volume (`wpctl`) / brightness (`brightnessctl`) |
| `Mod + 1..6` / `Mod + Shift + 1..6` | Switch / move window to workspace `1..6` |
| `Mod + h` / `Mod + l` | Shrink / grow master ratio |
| `Mod + i` / `Mod + d` | Increase / decrease master count |
| `Mod + m` | Cycle layout (`tile`, `monocle`, `grid`, `center`) |
| `Mod + s` / `Mod + Shift + s` | Toggle scratchpad / sticky window |
| `Mod + r` | Enter resize submap (`h/j/k/l`, `Esc`/`Enter` to exit) |
| `Mod + ,` / `Mod + .` | Focus next output |
| `Mod + Space` | Toggle floating mode |
| `Mod + Shift + f` | Fullscreen |
| `Mod + j` / `Mod + k` / `Mod + Tab` | Cycle windows |
| `Mod + Shift + r` | Reload config and theme |
| `Mod + q` / `Mod + F4` | Close window |
| `Mod + Shift + e` | Exit `cruorwm` |
