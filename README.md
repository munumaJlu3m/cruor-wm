# cruor-wm

Minimal, low-RAM Wayland desktop environment built for **CruorLinux** (`C99` + `wlroots 0.20`, current release `v0.5.1`).

![cruor-wm crimson-noir scrolling desktop](screens/desktop-crimson.png)

## Components

- `cruorwm` — tiling & floating Wayland compositor (`v0.5.1`):
  - True **per-output workspaces** (`1..6` per monitor) with working `output_move_next`, orphan window adoption on monitor replug, and `foreign-toplevel`/`fractional-scale` sync on output moves and scratchpad transfers
  - Layouts: `tile`, `monocle`, `grid`, `center`, and niri-style horizontal **`scrolling`** (clipped to monitor `usable_area`)
  - **Overview / Alt-Tab switcher** (`Mod+o`), **named scratchpads** (`Mod+s`, `scratchpad <name>`), **window swallowing** (preserves floating geometry when swallowing floating terminals), sticky windows, window/output rules, resize submap, and built-in **PNG wallpaper** rendering in `wlr_scene` (`stat()` mtime/size reload)
  - Protocols: `XWayland`, `ext-session-lock-v1` (`locked` sent only after all outputs map lock frames; pointer hit-testing restricted to lock tree while locked), `wlr-screencopy-v1`, `wlr-data-control-v1`/`ext-data-control-v1`, `primary-selection`, `xdg-activation-v1`, `fractional-scale-v1` + `viewporter`, `text-input-v3` + `input-method-v2` (with focused-surface enable guard), `cursor-shape-v1`, `xdg-toplevel-icon-v1`, `wlr-foreign-toplevel-management-v1`, `ext-workspace-v1`, `wlr-virtual-pointer-v1`, `wlr-virtual-keyboard-v1`, `xdg-output`, `output-management`, `pointer-constraints` (with `CONFINE` clamping and focus/workspace/lock deactivation), `relative-pointer`, `idle-notify`/`idle-inhibit`, `gamma-control`, `linux-drm-syncobj`, `tearing-control`
  - Authenticated UNIX socket IPC (`cruorctl`), clean `SIGTERM` shutdown including XWayland listener teardown
- `cruorbar` — double-buffered Wayland SHM + Cairo/Pango bar:
  - Plain `APPS` trigger (no box highlight), workspaces `1..6` with urgent indicators and scroll switching, active window bottom underline, `[scrolling]` / `[OVERVIEW]` / `[RESIZE]` mode badges, live `bar_position` recreation on reload
  - Real modular segments: `tray` (async D-Bus `StatusNotifierItem` watcher with unique owner tracking, `StatusNotifierItemUnregistered`, `NewIcon`/`NewTitle`/`NewStatus`, `IconName` PNG lookup, `com.canonical.dbusmenu` menu via `fuzzel`, overflow guards, and revision-based redraw), `gpu` (interactive `doas -n` / terminal askpass fallback), `net`/`wifi`, `bt`, `dnd` (`do-not-disturb`), `vol` (`wpctl` click mute + scroll adjust), `kb`, `bat`, `temp`, `mpris`, `cpu`, `ram`, `clock`
- `cruorctl` — lightweight IPC CLI (`ws`, `layout`, `overview`, `scroll left|right`, `scratchpad [name]`, `move_output`, `focus`, `resize`, `osd`, `outputs`, `clients`, `state`, `kb_next`, `subscribe`, `reload`, `quit`)
- `cruor-theme` — switches `cruorwm`, `cruorbar`, `labwc`, `foot`, `fuzzel`, `mako` (with `[mode=do-not-disturb]`), `swaylock`, `btop`, **GTK3/GTK4 `gtk.css`**, **Qt5ct/Qt6ct color schemes**, full 16-color TTY ANSI palette (`P0..PF`), `Limine` snippet, and `fastfetch` across 5 built-in dark palettes (`crimson-noir`, `forest-abyss`, `midnight-slate`, `amber-ember`, `plum-obsidian`) plus user themes via `new <name>` and `import-base16 <file>` (`--system` leaves `ly 0.6.0` numeric palette indices intact)
- `cruor-wm-session` — automatically wraps launch in `dbus-run-session` when started directly from a TTY without `DBUS_SESSION_BUS_ADDRESS`
- `cruor-browser` — launches `$BROWSER` or the first installed browser (`firefox`, `ungoogled-chromium`, `chromium`, `epiphany`)
- `fastfetch` ASCII spire logo installed to `/usr/share/cruor-wm/fastfetch/logo.txt`

## More Views

| `overview` grid (`Mod+o`) | `forest-abyss` live theme switch |
|---|---|
| ![overview](screens/desktop-overview.png) | ![forest-abyss](screens/desktop-forest.png) |

## Configuration & Keybindings

Config file: `~/.config/cruor-wm/cruorwm.conf` (default template: `/usr/share/cruor-wm/cruorwm.conf`).
Reload live with `Mod + Shift + r`. Custom `bind =` lines merge with defaults; use `clear_binds = true` to start blank or `unbind = MOD+KEY` to drop one binding.

```ini
mod = Alt|Super
bar_position = bottom
bar_show_cpu = true
bar_size = 0
bar_modules = tray gpu net bt dnd vol kb bat temp cpu ram clock
bar_sep =
# wallpaper = ~/Pictures/wallpaper.png
master_ratio = 0.55
nmaster = 1
smart_gaps = false
smart_borders = false
swallow = true
swallow_terms = foot,Alacritty,kitty,st
swallow_apps = mpv,imv,swayimg,zathura
kb_layout = us
# kb_options = grp:alt_shift_toggle
repeat_rate = 25
repeat_delay = 450
focus_follows_mouse = false
natural_scroll = false
tap_to_click = true
xcursor_size = 24

# output = DP-1, 1920x1080@144, 0x0, 1.25, vrr
# rule = pavucontrol, float|center
# exec_once = mako
```

Default bindings (`Mod` = `Alt` or `Super`, unified between keyboard and pointer move/resize):

| Key | Action |
|---|---|
| `Mod + F1` | Keybinding cheat-sheet (`cruor-shortcuts`) |
| `Mod + Return` | Open `foot` terminal |
| `Mod + Shift + Return` | Promote window to master |
| `Mod + f` / `Mod + p` | App launcher (`fuzzel`) / system hub (`cruor-menu`) |
| `Mod + b` | Browser (`cruor-browser`) |
| `Mod + t` / `Mod + n` | Theme menu / next theme |
| `Mod + Ctrl + l` | Lock screen (`swaylock`) |
| `Print` / `Shift + Print` | Region / full screenshot to clipboard (`grim` + `slurp` + `wl-copy`) |
| `XF86Audio*` / `XF86MonBrightness*` | Volume (`wpctl`) / brightness (`brightnessctl`) |
| `Mod + 1..6` / `Mod + Shift + 1..6` | Switch / move window to workspace `1..6` on active output |
| `Mod + h` / `Mod + l` | Shrink / grow master ratio / scroll column width |
| `Mod + i` / `Mod + d` | Increase / decrease master count |
| `Mod + m` | Cycle layout (`tile`, `monocle`, `grid`, `center`, `scrolling`) |
| `Mod + [` / `Mod + ]` | Scroll strip left / right (`scrolling` layout) |
| `Mod + o` | Toggle overview switcher (`j/k/h/l/Tab`, `Enter`, `Esc`) |
| `Mod + s` / `Mod + Shift + s` | Toggle default scratchpad / sticky window |
| `Mod + r` | Enter resize submap (`h/j/k/l`, `Esc`/`Enter` to exit) |
| `Mod + ,` / `Mod + .` | Focus next output |
| `Mod + Shift + ,` / `Mod + Shift + .` | Move focused window to next output |
| `Mod + Space` | Toggle floating mode |
| `Mod + Shift + f` | Fullscreen |
| `Mod + j` / `Mod + k` / `Mod + Tab` | Cycle windows |
| `Mod + Shift + r` | Reload config, wallpaper, and theme |
| `Mod + q` / `Mod + F4` | Close window |
| `Mod + Shift + e` | Exit `cruorwm` |

## Build

```sh
meson setup build --prefix=/usr --libdir=lib --buildtype=release -Dxwayland=enabled
meson compile -C build
```

Optional dependencies: `libinput` (touchpad settings), `dbus-1` (`StatusNotifierItem` tray in `cruorbar`).
