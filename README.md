# cruor-wm

Minimalist Wayland compositor (`cruorwm`), configurable layer-shell bar (`cruorbar`), IPC CLI (`cruorctl`), wallpaper manager (`cruor-wallpaper` / `wallpaper`), settings panel (`cruor-settings`), and unified theme engine (`cruor-theme`) built on `wlroots-0.20`.

## Version

`v0.7.1`

## Highlights

- **Compositor (`cruorwm`)**
  - Clean two-mode window workflow: `tile` (master/stack) and `float` (free floating windows with Cairo/Pango server-side titlebars, move/resize/min/max/close buttons, and edge snapping). Toggle workspace mode with `Mod+m` or individual windows with `Mod+Space`.
  - Per-output workspaces (`ws_idx` per monitor), `output_focus_next` / `output_move_next`, orphan view adoption on hotplug, `swallow` support preserving window rules, cross-monitor floating window dragging, true MRU focus order.
  - Separate top-level `popup_tree` so `xdg_popup` menus and tooltips align with `v->content` and never clip under SSD borders/titlebars.
  - Hardened `ext-session-lock-v1` (session stays locked on locker crash, lock surfaces resize/refocus on hotplug and clicks), atomic `wlr-output-management-v1` apply/test with rollback, VT switching (`Ctrl+Alt+F1..F12`), and active `wlr-output-power-management-v1` (DPMS).
  - Active `wlr-idle-inhibit-v1`, active `wlr-tearing-control-v1` (with VSync fallback), XWayland support, `xdg-shell`, `layer-shell`, `xdg-decoration`, `xdg-activation-v1`, `cursor-shape-v1`, `viewporter`, `fractional-scale-v1`, `text-input-v3` + `input-method-v2`, `ext-workspace-v1`, `wlr-foreign-toplevel-management-v1`, `wlr-screencopy-v1`, `wlr-data-control-v1` + `ext-data-control-v1`, `wlr-primary-selection-v1`, `wlr-gamma-control-v1`, `wlr-pointer-constraints-v1`, `wlr-relative-pointer-v1`, `wlr-virtual-pointer-v1` + `wlr-virtual-keyboard-v1`, `wlr-linux-drm-syncobj-v1`.
  - Wallpaper engine: PNG loading capped at `8192x8192`, modes (`fill`, `fit`, `stretch`, `center`, `tile`), per-output overrides (`wallpaper_output = DP-1, "path", mode`), live IPC (`cruorctl wallpaper <path|clear> [mode] [output]`), and separate `~/.config/cruor-wm/wallpaper.conf`.
  - Default output setup picks the highest refresh rate at the output's `preferred` resolution (falling back to highest resolution and refresh rate if unavailable).
  - CapsLock state reported via IPC (`+C` suffix on keyboard layout), fail-closed `SO_PEERCRED` IPC authentication, non-blocking buffered IPC writes, dynamic JSON responses including `"minimized"`, and `cruorctl unminimize [all|<idx>]`.
- **Status Bar (`cruorbar`)**
  - Multi-monitor bar instances (one layer-shell surface per `wl_output`, survives single-output disconnect).
  - Fully async non-blocking subprocess execution (`pipe2` + `execvp` + `poll`, zero `popen()` blocking) and proper `wl_display_prepare_read()` event loop.
  - Clean minimal default `bar_modules = tray bat temp cpu ram clock` (optional modules `net`, `bt`, `dnd`, `vol`, `kb`, `mpris`, and `mode` remain available via `cruorwm.conf` or `cruor-settings`).
  - Configurable placement (`bottom`, `top`, `left`, `right`) with clean vertical rail layout, clickable minimized counter (`+N`) when windows are minimized, horizontal overlap clamping, and touchpad scroll accumulator.
  - Dynamic multi-battery (`BAT*`) aggregation and `hwmon` (`k10temp`/`coretemp`/`zenpower`) temperature probing with thermal-zone fallback.
  - Interactive anchored popups with transparent click-outside backdrop and `Escape` dismissal: monthly calendar on **clock**, scrollable PipeWire sink/source switcher on **vol** (right-click toggles mute, scroll adjusts volume).
  - Async `StatusNotifierItem` tray with `AboutToShow`, recursive `DBusMenu` (`fuzzel --dmenu`), SVG icon lookup (via `rsvg-convert`/`magick` when available), UTF-8 fallback glyphs, and ownership-transfer handling.
- **Wallpaper CLI (`cruor-wallpaper` / `wallpaper`)**
  - Converts JPEG (`djpeg` single-pass SOF-aware scaling), PPM, and WebP/AVIF/BMP (when `Pillow`/`magick`/`ffmpeg` is installed), bilinear pure-Python fallback downscaling, PNG >`8192px` handling, persistent cache under `~/.local/share/cruor-wm/wallpapers`, `--mode`, `--output`, `--random`, `--pick`, `--blur`, `--theme`, and `--clear`.
- **Settings Menu (`cruor-settings`)**
  - `fuzzel --dmenu` overlay menu for theme, wallpaper, display mode/Hz (preserving existing `pos`, `scale`, `vrr`), bar position, bar module toggles, default window mode (`tile`/`float`), keyboard layouts (reads `/usr/share/X11/xkb/rules/base.lst`), and restoring minimized windows.
- **Theme Engine (`cruor-theme`)**
  - 14 built-in themes: `dark-wine`, `dust-rose`, `iron-rust`, `burnt-amber`, `old-brass`, `dry-moss`, `dark-pine`, `sea-glass`, `cold-mist`, `storm-slate`, `deep-cobalt`, `dark-plum`, `smoke-mauve`, `ash-mono`.
  - Non-destructively updates color keys across `foot`, `fuzzel`, `mako`, `swaylock` (preserving `image=`/`scaling=`), `btop`, `labwc`, GTK3/4 (`@import url("cruor-theme.css")`), Qt5/Qt6, `fastfetch`, `tty-palette.sh`, and `limine`/`ly` reference snippets.
  - Supports `import-base16 <file.yaml>` and `new <name>`.

## Keybindings (default)

- `Mod+Return` — terminal (`foot`)
- `Mod+Shift+Return` — promote window to master
- `Mod+f` — launcher (`fuzzel`)
- `Mod+p` — control hub (`cruor-menu`)
- `Mod+b` — browser (`cruor-browser`)
- `Mod+t` — theme menu (`cruor-theme menu`)
- `Mod+Ctrl+l` — lock screen (`swaylock`)
- `Print` / `Shift+Print` — full / region screenshot (`cruor-screenshot`)
- `Mod+q` / `Alt+F4` — close window
- `Mod+m` — toggle workspace mode (`tile` / `float`)
- `Mod+Space` — toggle floating on focused window
- `Mod+Shift+f` — toggle fullscreen
- `Mod+Tab` / `Mod+j` / `Mod+k` — cycle focus
- `Mod+h` / `Mod+l` — shrink / grow master ratio
- `Mod+period` / `Mod+Shift+period` — focus / move window to next monitor
- `Mod+1..6` / `Mod+Shift+1..6` — switch / move window to workspace
- `Mod+Shift+r` — reload config & theme
- `Mod+Shift+e` — exit compositor
- `Ctrl+Alt+F1..F12` — switch VT

## Build

```sh
meson setup build --prefix=/usr --buildtype=release -Dxwayland=enabled
meson compile -C build
meson install -C build
```

## License

MIT
