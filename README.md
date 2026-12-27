# cruor-wm

Minimalist Wayland compositor (`cruorwm`), configurable layer-shell bar (`cruorbar`), IPC CLI (`cruorctl`), wallpaper manager (`cruor-wallpaper` / `wallpaper`), settings panel (`cruor-settings`), and unified theme engine (`cruor-theme`) built on `wlroots-0.20`.

## Version

`v0.6.6`

## Highlights

- **Compositor (`cruorwm`)**
  - Layouts: `tile`, `monocle`, `grid`, `center-master`, `scrolling` (clipped to each monitor's usable area).
  - Honest per-output workspaces (`ws_idx` per monitor), `output_move_next`, orphan view adoption on hotplug, `swallow` support preserving `float_geom`, named scratchpads (`scratchpad, <name>`), sticky windows, overview (`Mod+o`), resize mode (`Mod+r`).
  - Protocols: `xdg-shell` v6, `layer-shell` v4, `xdg-decoration`, `xdg-activation-v1`, `xdg-toplevel-icon-v1`, `cursor-shape-v1`, `viewporter`, `fractional-scale-v1`, `text-input-v3` + `input-method-v2`, `ext-session-lock-v1`, `ext-workspace-v1`, `wlr-foreign-toplevel-management-v1`, `wlr-screencopy-v1`, `wlr-data-control-v1` + `ext-data-control-v1`, `wlr-primary-selection-v1`, `wlr-output-management-v1`, `wlr-gamma-control-v1`, `wlr-pointer-constraints-v1`, `wlr-relative-pointer-v1`, `wlr-virtual-pointer-v1` + `wlr-virtual-keyboard-v1`, `wlr-linux-drm-syncobj-v1`, **active `wlr-idle-inhibit-v1`**, **active `wlr-tearing-control-v1`** (async page flip on fullscreen views with VSync fallback), and optional XWayland.
  - Wallpaper engine: PNG loading capped at `8192x8192`, modes (`fill`, `fit`, `stretch`, `center`, `tile`), per-output overrides (`wallpaper_output = DP-1, path, mode`), quote stripping, nanosecond/inode change detection, live IPC (`cruorctl wallpaper <path|clear> [mode] [output]`), and separate `~/.config/cruor-wm/wallpaper.conf` so theme switches preserve wallpapers.
  - CapsLock state reported via IPC (`+C` suffix on keyboard layout).
- **Status Bar (`cruorbar`)**
  - Configurable placement (`bottom`, `top`, `left`, `right`), modules (`tray`, `gpu`, `net`, `bt`, `dnd`, `vol`, `kb`, `bat`, `temp`, `cpu`, `ram`, `clock`, `mpris`), and OSD overlay.
  - Interactive popups: click **clock** for a themed monthly calendar; click **vol** for a 1-click PipeWire sink/source switcher (right-click toggles mute, scroll adjusts volume).
  - Live RX/TX throughput in `net`, `CAPS` highlight in `kb`, accent pill when discrete GPU is active (`GPU:ON`).
  - Async `StatusNotifierItem` tray with recursive `DBusMenu` (`GetLayout` -> non-blocking `fuzzel --dmenu`) and `IconName` lookup.
- **Wallpaper CLI (`cruor-wallpaper` / `wallpaper`)**
  - Converts JPEG (`djpeg` from `libjpeg-turbo`), PPM, and WebP/AVIF/BMP (when `PIL`/`magick`/`ffmpeg` is installed), caches scaled PNGs persistently under `~/.local/share/cruor-wm/wallpapers`, supports `--mode`, `--output`, `--random`, `--pick`, `--blur` (for `swaylock`), `--theme` (extracts dominant palette into a `cruor-theme`), and `--clear`.
- **Settings Panel (`cruor-settings`)**
  - Floating `curses` TUI for theme, wallpaper, bar position, keyboard layout, monitor inspection (`wlr-randr`), and shortcut cheat-sheet.
- **Theme Engine (`cruor-theme`)**
  - Applies palette across `cruorwm`, `cruorbar`, `foot`, `fuzzel`, `mako` (`[mode=do-not-disturb]`), `swaylock`, `btop`, `labwc`, GTK3/4 (`gtk.css`), Qt5/Qt6 (`qt5ct`/`qt6ct`), `fastfetch`, `tty-palette.sh` (`P0..PF`), and reference snippets for `limine`/`ly`.
  - Supports `import-base16 <file.yaml>` and `new <name>`.

## Keybindings (default)

- `Mod+Return` — terminal (`foot`)
- `Mod+f` — launcher (`fuzzel`)
- `Mod+p` — control hub (`cruor-menu`)
- `Mod+F1` — shortcut cheat-sheet (`cruor-shortcuts`)
- `Mod+t` / `Mod+n` — theme menu / cycle theme
- `Mod+Ctrl+l` — lock screen (`swaylock`)
- `Mod+m` — cycle layout (`tile`, `monocle`, `grid`, `center`, `scrolling`)
- `Mod+o` — overview
- `Mod+s` — toggle scratchpad
- `Mod+q` / `Mod+F4` — close window
- `Mod+Shift+r` — reload config & theme
- `Mod+Shift+e` — exit compositor

## Build

```sh
meson setup build --prefix=/usr --buildtype=release -Dxwayland=enabled
meson compile -C build
meson install -C build
```

## License

MIT
