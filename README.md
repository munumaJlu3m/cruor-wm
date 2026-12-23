# cruor-wm

[English](#english) · [Русский](#русский)

---

<a id="english"></a>

## English

Minimal, low-RAM Wayland desktop environment built for **CruorLinux** (`C99` + `wlroots 0.20`).

![cruor-wm crimson-noir desktop](screens/desktop-crimson.png)

### Components

- `cruorwm` — tiling & floating Wayland compositor (6 workspaces, `XWayland`, UNIX socket IPC)
- `cruorbar` — native Wayland SHM + Cairo/Pango bottom bar (`APPS` launcher, workspaces `1..6`, window state, RAM meter, theme switcher, clock)
- `cruor-theme` — switches `cruorwm`, `cruorbar`, `labwc`, `foot`, `fuzzel`, and `fastfetch` across 5 dark palettes:
  - `crimson-noir` (default)
  - `forest-abyss`
  - `midnight-slate`
  - `amber-ember`
  - `plum-obsidian`
- `fastfetch` ASCII spire logo installed to `/usr/share/cruor-wm/fastfetch/logo.txt`

### More themes

| `forest-abyss` | `midnight-slate` (`fuzzel`) |
|---|---|
| ![forest-abyss](screens/desktop-forest.png) | ![midnight-slate](screens/desktop-midnight.png) |

### Configuration & Keybindings

Editable config file: `~/.config/cruor-wm/cruorwm.conf` (default template: `/usr/share/cruor-wm/cruorwm.conf`).  
Reload changes live with `Mod + Shift + r`.

```ini
mod = Alt|Super
repeat_rate = 25
repeat_delay = 450
focus_follows_mouse = false

bind = Mod+Return, exec, foot
bind = Mod+d, exec, fuzzel
bind = Mod+q, close
```

Default bindings (`Mod` = `Alt` or `Super`):

| Key | Action |
|---|---|
| `Mod + Return` | Open `foot` terminal |
| `Mod + Shift + Return` | Promote window to master |
| `Mod + d` | App launcher (`fuzzel`) |
| `Mod + 1..6` | Switch workspace `1..6` |
| `Mod + Shift + 1..6` | Move window to workspace `1..6` |
| `Mod + Space` | Toggle floating mode |
| `Mod + f` | Fullscreen |
| `Mod + j` / `Mod + k` / `Mod + Tab` | Cycle windows |
| `Mod + t` / `Mod + n` | Theme menu / next theme |
| `Mod + Shift + r` | Reload config and theme |
| `Mod + q` / `Alt + F4` | Close window |
| `Mod + Shift + e` | Exit `cruorwm` |

---

<a id="русский"></a>

## Русский

Лёгкое рабочее окружение на Wayland для **CruorLinux** (`C99` + `wlroots 0.20`).

![cruor-wm crimson-noir](screens/desktop-crimson.png)

### Что внутри

- `cruorwm` — тайловый композитор с поддержкой плавающих окон (6 рабочих столов, `XWayland`, IPC-сокет).
- `cruorbar` — нижняя панель: кнопка меню приложений (`fuzzel`), рабочие столы `1..6`, режим окна, расход ОЗУ, переключатель темы и часы.
- `cruor-theme` — меняет цвета сразу для `cruorwm`, `cruorbar`, `labwc`, `foot`, `fuzzel` и `fastfetch`. Есть 5 тёмных тем:
  - `crimson-noir` (по умолчанию)
  - `forest-abyss`
  - `midnight-slate`
  - `amber-ember`
  - `plum-obsidian`
- Встроенный ASCII-логотип для `fastfetch` (`/usr/share/cruor-wm/fastfetch/logo.txt`).

### Конфиг и клавиши

Клавиши настраиваются в файле `~/.config/cruor-wm/cruorwm.conf` (образец лежит в `/usr/share/cruor-wm/cruorwm.conf`). После правки нажми `Mod + Shift + r`, и новые клавиши сразу заработают без перезапуска сеанса.

Стандартные сочетания (`Mod` = `Alt` или `Win/Super`):

| Клавиши | Действие |
|---|---|
| `Mod + Return` | Открыть терминал `foot` |
| `Mod + Shift + Return` | Сделать окно главным |
| `Mod + d` | Поиск программ (`fuzzel`) |
| `Mod + 1..6` | Переключить рабочий стол |
| `Mod + Shift + 1..6` | Перенести окно на другой стол |
| `Mod + Space` | Плавающий / тайловый режим |
| `Mod + f` | На весь экран |
| `Mod + j` / `Mod + k` / `Mod + Tab` | Переключить фокус |
| `Mod + t` / `Mod + n` | Меню тем / следующая тема |
| `Mod + Shift + r` | Перезагрузить конфиг и тему |
| `Mod + q` / `Alt + F4` | Закрыть окно |
| `Mod + Shift + e` | Выйти из сеанса |
