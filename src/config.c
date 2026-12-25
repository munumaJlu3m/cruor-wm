#define _POSIX_C_SOURCE 200809L

#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wlr/types/wlr_keyboard.h>

#define CRUOR_ALL_MODS (WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static void add_bind(struct cruor_config *cfg, bool uses_main, uint32_t mods,
                     xkb_keysym_t sym, enum cruor_action act, int ws_idx, const char *cmd) {
    if (cfg->n_binds >= CRUOR_MAX_BINDS) return;
    struct cruor_keybind *b = &cfg->binds[cfg->n_binds++];
    memset(b, 0, sizeof(*b));
    b->uses_main_mod = uses_main;
    b->mods = mods;
    b->sym = xkb_keysym_to_lower(sym);
    b->act = act;
    b->ws_idx = ws_idx;
    if (cmd && *cmd) {
        snprintf(b->cmd, sizeof(b->cmd), "%s", cmd);
    }
}

void cruor_config_defaults(struct cruor_config *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->main_mod = WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO;
    cfg->repeat_rate = 25;
    cfg->repeat_delay = 450;
    cfg->focus_follows_mouse = false;

    add_bind(cfg, true, 0, XKB_KEY_Return, CRUOR_ACT_EXEC, 0, "foot");
    add_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_Return, CRUOR_ACT_MASTER_PROMOTE, 0, NULL);
    add_bind(cfg, true, 0, XKB_KEY_f, CRUOR_ACT_EXEC, 0, "fuzzel");
    add_bind(cfg, true, 0, XKB_KEY_b, CRUOR_ACT_EXEC, 0, "cruor-browser");
    add_bind(cfg, true, 0, XKB_KEY_t, CRUOR_ACT_EXEC, 0, "cruor-theme menu");
    add_bind(cfg, true, 0, XKB_KEY_n, CRUOR_ACT_THEME_NEXT, 0, NULL);
    add_bind(cfg, false, 0, XKB_KEY_Print, CRUOR_ACT_EXEC, 0, "sh -c 'grim -g \"$(slurp)\" - | wl-copy'");
    add_bind(cfg, false, WLR_MODIFIER_SHIFT, XKB_KEY_Print, CRUOR_ACT_EXEC, 0, "sh -c 'grim - | wl-copy'");
    add_bind(cfg, false, 0, XKB_KEY_XF86AudioRaiseVolume, CRUOR_ACT_EXEC, 0, "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%+");
    add_bind(cfg, false, 0, XKB_KEY_XF86AudioLowerVolume, CRUOR_ACT_EXEC, 0, "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-");
    add_bind(cfg, false, 0, XKB_KEY_XF86AudioMute, CRUOR_ACT_EXEC, 0, "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle");
    add_bind(cfg, false, 0, XKB_KEY_XF86MonBrightnessUp, CRUOR_ACT_EXEC, 0, "brightnessctl set +5%");
    add_bind(cfg, false, 0, XKB_KEY_XF86MonBrightnessDown, CRUOR_ACT_EXEC, 0, "brightnessctl set 5%-");
    add_bind(cfg, true, 0, XKB_KEY_q, CRUOR_ACT_CLOSE, 0, NULL);
    add_bind(cfg, true, 0, XKB_KEY_F4, CRUOR_ACT_CLOSE, 0, NULL);
    add_bind(cfg, true, 0, XKB_KEY_space, CRUOR_ACT_TOGGLE_FLOAT, 0, NULL);
    add_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_f, CRUOR_ACT_FULLSCREEN, 0, NULL);
    add_bind(cfg, true, 0, XKB_KEY_j, CRUOR_ACT_FOCUS_NEXT, 0, NULL);
    add_bind(cfg, true, 0, XKB_KEY_Tab, CRUOR_ACT_FOCUS_NEXT, 0, NULL);
    add_bind(cfg, true, 0, XKB_KEY_k, CRUOR_ACT_FOCUS_PREV, 0, NULL);
    add_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_r, CRUOR_ACT_RELOAD, 0, NULL);
    add_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_e, CRUOR_ACT_EXIT, 0, NULL);

    for (int i = 0; i < 6; i++) {
        xkb_keysym_t k = (xkb_keysym_t)(XKB_KEY_1 + i);
        add_bind(cfg, true, 0, k, CRUOR_ACT_WS, i, NULL);
        add_bind(cfg, true, WLR_MODIFIER_SHIFT, k, CRUOR_ACT_MOVE_WS, i, NULL);
    }
}

static uint32_t parse_main_mod(const char *val) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", val);
    uint32_t mask = 0;
    for (char *p = buf; *p; p++) {
        if (*p == '|' || *p == '+' || *p == ',') *p = ' ';
    }
    char *save = NULL;
    for (char *tok = strtok_r(buf, " \t", &save); tok; tok = strtok_r(NULL, " \t", &save)) {
        if (strcasecmp(tok, "alt") == 0 || strcasecmp(tok, "mod1") == 0) {
            mask |= WLR_MODIFIER_ALT;
        } else if (strcasecmp(tok, "super") == 0 || strcasecmp(tok, "logo") == 0 ||
                   strcasecmp(tok, "mod4") == 0 || strcasecmp(tok, "win") == 0) {
            mask |= WLR_MODIFIER_LOGO;
        } else if (strcasecmp(tok, "ctrl") == 0 || strcasecmp(tok, "control") == 0) {
            mask |= WLR_MODIFIER_CTRL;
        }
    }
    return mask ? mask : (WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO);
}

static xkb_keysym_t parse_keysym_token(const char *raw) {
    if (!raw || !*raw) return XKB_KEY_NoSymbol;
    if (strcasecmp(raw, "Enter") == 0) return XKB_KEY_Return;
    if (strcasecmp(raw, "Esc") == 0) return XKB_KEY_Escape;
    if (strcasecmp(raw, "Space") == 0) return XKB_KEY_space;
    if (strcasecmp(raw, "BackSpace") == 0) return XKB_KEY_BackSpace;
    return xkb_keysym_from_name(raw, XKB_KEYSYM_CASE_INSENSITIVE);
}

static bool parse_combo(const char *combo, bool *out_main, uint32_t *out_mods, xkb_keysym_t *out_sym) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", combo);
    *out_main = false;
    *out_mods = 0;
    *out_sym = XKB_KEY_NoSymbol;

    char *tokens[16];
    int nt = 0;
    char *save = NULL;
    for (char *tok = strtok_r(buf, "+", &save); tok && nt < 16; tok = strtok_r(NULL, "+", &save)) {
        char *t = trim_ws(tok);
        if (*t) tokens[nt++] = t;
    }
    if (nt <= 0) return false;

    for (int i = 0; i < nt - 1; i++) {
        const char *m = tokens[i];
        if (strcasecmp(m, "mod") == 0) {
            *out_main = true;
        } else if (strcasecmp(m, "alt") == 0 || strcasecmp(m, "mod1") == 0) {
            *out_mods |= WLR_MODIFIER_ALT;
        } else if (strcasecmp(m, "super") == 0 || strcasecmp(m, "logo") == 0 ||
                   strcasecmp(m, "mod4") == 0 || strcasecmp(m, "win") == 0) {
            *out_mods |= WLR_MODIFIER_LOGO;
        } else if (strcasecmp(m, "shift") == 0) {
            *out_mods |= WLR_MODIFIER_SHIFT;
        } else if (strcasecmp(m, "ctrl") == 0 || strcasecmp(m, "control") == 0) {
            *out_mods |= WLR_MODIFIER_CTRL;
        } else {
            return false;
        }
    }

    *out_sym = parse_keysym_token(tokens[nt - 1]);
    return *out_sym != XKB_KEY_NoSymbol;
}

static bool parse_bool_val(const char *v) {
    return strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0 ||
           strcasecmp(v, "on") == 0 || strcmp(v, "1") == 0;
}

static void parse_bind_line(struct cruor_config *cfg, bool *saw_bind, char *rhs) {
    char *c1 = strchr(rhs, ',');
    if (!c1) return;
    *c1 = '\0';
    char *combo = trim_ws(rhs);
    char *rest = trim_ws(c1 + 1);

    char *arg = "";
    char *c2 = strchr(rest, ',');
    if (c2) {
        *c2 = '\0';
        arg = trim_ws(c2 + 1);
    }
    char *act_str = trim_ws(rest);

    bool uses_main = false;
    uint32_t mods = 0;
    xkb_keysym_t sym = XKB_KEY_NoSymbol;
    if (!parse_combo(combo, &uses_main, &mods, &sym)) return;

    enum cruor_action act = CRUOR_ACT_NONE;
    int ws_idx = 0;
    if (strcasecmp(act_str, "exec") == 0) act = CRUOR_ACT_EXEC;
    else if (strcasecmp(act_str, "close") == 0) act = CRUOR_ACT_CLOSE;
    else if (strcasecmp(act_str, "reload") == 0) act = CRUOR_ACT_RELOAD;
    else if (strcasecmp(act_str, "exit") == 0 || strcasecmp(act_str, "quit") == 0) act = CRUOR_ACT_EXIT;
    else if (strcasecmp(act_str, "toggle_float") == 0) act = CRUOR_ACT_TOGGLE_FLOAT;
    else if (strcasecmp(act_str, "fullscreen") == 0) act = CRUOR_ACT_FULLSCREEN;
    else if (strcasecmp(act_str, "focus_next") == 0) act = CRUOR_ACT_FOCUS_NEXT;
    else if (strcasecmp(act_str, "focus_prev") == 0) act = CRUOR_ACT_FOCUS_PREV;
    else if (strcasecmp(act_str, "master_promote") == 0) act = CRUOR_ACT_MASTER_PROMOTE;
    else if (strcasecmp(act_str, "theme_next") == 0) act = CRUOR_ACT_THEME_NEXT;
    else if (strcasecmp(act_str, "ws") == 0) {
        act = CRUOR_ACT_WS;
        ws_idx = atoi(arg) - 1;
        if (ws_idx < 0 || ws_idx >= 6) return;
    } else if (strcasecmp(act_str, "move_ws") == 0) {
        act = CRUOR_ACT_MOVE_WS;
        ws_idx = atoi(arg) - 1;
        if (ws_idx < 0 || ws_idx >= 6) return;
    } else {
        return;
    }

    if (!*saw_bind) {
        cfg->n_binds = 0;
        *saw_bind = true;
    }
    add_bind(cfg, uses_main, mods, sym, act, ws_idx, arg);
}

static bool parse_config_file(struct cruor_config *cfg, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool saw_bind = false;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = trim_ws(line);
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(p);
        char *v = trim_ws(eq + 1);
        if (strcasecmp(k, "mod") == 0) {
            cfg->main_mod = parse_main_mod(v);
        } else if (strcasecmp(k, "repeat_rate") == 0) {
            int r = atoi(v);
            if (r >= 1 && r <= 200) cfg->repeat_rate = r;
        } else if (strcasecmp(k, "repeat_delay") == 0) {
            int d = atoi(v);
            if (d >= 100 && d <= 2000) cfg->repeat_delay = d;
        } else if (strcasecmp(k, "focus_follows_mouse") == 0) {
            cfg->focus_follows_mouse = parse_bool_val(v);
        } else if (strcasecmp(k, "clear_binds") == 0 && parse_bool_val(v)) {
            cfg->n_binds = 0;
            saw_bind = true;
        } else if (strcasecmp(k, "bind") == 0) {
            parse_bind_line(cfg, &saw_bind, v);
        }
    }
    fclose(f);
    return true;
}

bool cruor_config_load(struct cruor_config *cfg) {
    cruor_config_defaults(cfg);
    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[512];
    if (xdg_cfg && *xdg_cfg) {
        snprintf(path, sizeof(path), "%s/cruor-wm/cruorwm.conf", xdg_cfg);
        if (parse_config_file(cfg, path)) return true;
    }
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/cruor-wm/cruorwm.conf", home);
        if (parse_config_file(cfg, path)) return true;
    }
    if (parse_config_file(cfg, "/etc/cruor-wm/cruorwm.conf")) return true;
    return parse_config_file(cfg, "/usr/share/cruor-wm/cruorwm.conf");
}

static bool mods_match(const struct cruor_config *cfg, const struct cruor_keybind *b, uint32_t pressed) {
    uint32_t m = pressed & CRUOR_ALL_MODS;
    if (!b->uses_main_mod) {
        return m == b->mods;
    }
    if ((m & cfg->main_mod) == 0) return false;
    if ((m & b->mods) != b->mods) return false;
    // Ensure non-main modifiers (Shift, Ctrl, or explicit Alt/Super outside main_mod) match cleanly
    uint32_t allowed = cfg->main_mod | b->mods;
    if ((m & ~allowed) != 0) return false;
    uint32_t strict_mask = (WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL) & ~cfg->main_mod;
    return (m & strict_mask) == (b->mods & strict_mask);
}

static bool syms_contain(const xkb_keysym_t *syms, int n, xkb_keysym_t target) {
    for (int i = 0; i < n; i++) {
        if (xkb_keysym_to_lower(syms[i]) == target) return true;
    }
    return false;
}

const struct cruor_keybind *cruor_config_match_bind(
    const struct cruor_config *cfg,
    uint32_t mods,
    const xkb_keysym_t *syms,
    int nsyms,
    const xkb_keysym_t *base_syms,
    int nbase,
    const xkb_keysym_t *l0_syms,
    int nl0) {
    // Pass 1: match active keysym first (most specific)
    for (int i = 0; i < cfg->n_binds; i++) {
        const struct cruor_keybind *b = &cfg->binds[i];
        if (!mods_match(cfg, b, mods)) continue;
        if (syms_contain(syms, nsyms, b->sym)) return b;
    }
    // Pass 2: match unshifted key on active layout (fixes Shift+1 == '!' etc.)
    for (int i = 0; i < cfg->n_binds; i++) {
        const struct cruor_keybind *b = &cfg->binds[i];
        if (!mods_match(cfg, b, mods)) continue;
        if (syms_contain(base_syms, nbase, b->sym)) return b;
    }
    // Pass 3: match Latin base layout 0 (keeps shortcuts working in Cyrillic/other layouts)
    for (int i = 0; i < cfg->n_binds; i++) {
        const struct cruor_keybind *b = &cfg->binds[i];
        if (!mods_match(cfg, b, mods)) continue;
        if (syms_contain(l0_syms, nl0, b->sym)) return b;
    }
    return NULL;
}
