# cruor-wm

Minimalist, low-RAM Wayland desktop environment for **CruorLinux**:

- `cruorwm`: lightweight C99 tiling + floating Wayland compositor based on `wlroots-0.20` (`layer-shell`, `xdg-decoration` server-side borders, 6 workspaces, optional `XWayland`, UNIX IPC socket).
- `cruorbar`: native Wayland SHM + Cairo/Pango bottom status panel with clickable `APPS` button (`fuzzel`), workspaces `1..6`, active window/mode indicator, live RAM usage, clock, and clickable theme switcher.
- `cruor-theme`: dark atmospheric palette manager (`crimson-noir`, `forest-abyss`, `midnight-slate`, `amber-ember`, `plum-obsidian`) updating `cruorwm`, `cruorbar`, `labwc`, `foot`, `fuzzel`, and `fastfetch` atomically.
- `fastfetch` ASCII spire logo (`/usr/share/cruor-wm/fastfetch/logo.txt`).

## Keybindings (`Alt` or `Super`)

- `Mod + Return` — launch `foot` terminal
- `Mod + d` — launch `fuzzel` app search
- `Mod + 1..6` — switch workspace `1..6`
- `Mod + Shift + 1..6` — move focused window to workspace `1..6`
- `Mod + j` / `Mod + k` / `Mod + Tab` — focus next / previous window
- `Mod + Shift + Return` — promote focused window to master pane
- `Mod + Space` — toggle Tiled / Floating
- `Mod + f` — toggle Fullscreen
- `Mod + q` / `Alt + F4` — close focused window
- `Mod + t` — theme selector (`cruor-theme menu`)
- `Mod + Shift + e` — exit `cruorwm`
