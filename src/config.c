#define _POSIX_C_SOURCE 200809L

#include "config.h"

#include <ctype.h>
#include <locale.h>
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

static void add_or_replace_bind(struct cruor_config *cfg, bool uses_main, uint32_t mods,
                                xkb_keysym_t sym, enum cruor_action act, int ws_idx, const char *cmd) {
    xkb_keysym_t low = xkb_keysym_to_lower(sym);
    for (int i = 0; i < cfg->n_binds; i++) {
        struct cruor_keybind *e = &cfg->binds[i];
        if (e->uses_main_mod == uses_main && e->mods == mods && e->sym == low) {
            e->act = act;
            e->ws_idx = ws_idx;
            e->cmd[0] = '\0';
            if (cmd && *cmd) snprintf(e->cmd, sizeof(e->cmd), "%s", cmd);
            return;
        }
    }
    if (cfg->n_binds >= CRUOR_MAX_BINDS) return;
    struct cruor_keybind *b = &cfg->binds[cfg->n_binds++];
    memset(b, 0, sizeof(*b));
    b->uses_main_mod = uses_main;
    b->mods = mods;
    b->sym = low;
    b->act = act;
    b->ws_idx = ws_idx;
    if (cmd && *cmd) snprintf(b->cmd, sizeof(b->cmd), "%s", cmd);
}

static void remove_bind(struct cruor_config *cfg, bool uses_main, uint32_t mods, xkb_keysym_t sym) {
    xkb_keysym_t low = xkb_keysym_to_lower(sym);
    for (int i = 0; i < cfg->n_binds; ) {
        struct cruor_keybind *e = &cfg->binds[i];
        if (e->uses_main_mod == uses_main && e->mods == mods && e->sym == low) {
            for (int j = i; j < cfg->n_binds - 1; j++) {
                cfg->binds[j] = cfg->binds[j + 1];
            }
            cfg->n_binds--;
        } else {
            i++;
        }
    }
}

static double parse_float_c(const char *s) {
    char *endp = NULL;
    locale_t cloc = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (cloc) {
        locale_t prev = uselocale(cloc);
        double v = strtod(s, &endp);
        uselocale(prev);
        freelocale(cloc);
        return v;
    }
    return strtod(s, &endp);
}

void cruor_config_defaults(struct cruor_config *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->main_mod = WLR_MODIFIER_LOGO;
    cfg->default_mode = CRUOR_MODE_TILE;
    cfg->repeat_rate = 25;
    cfg->repeat_delay = 450;
    cfg->focus_follows_mouse = false;
    cfg->smart_gaps = false;
    cfg->smart_borders = false;
    cfg->swallow_enabled = true;
    cfg->master_ratio = 0.55f;
    cfg->nmaster = 1;
    cfg->xcursor_size = 24;
    cfg->tap_to_click = true;
    snprintf(cfg->kb_layout, sizeof(cfg->kb_layout), "us");
    snprintf(cfg->swallow_terms, sizeof(cfg->swallow_terms), "foot,Alacritty,kitty,st");
    snprintf(cfg->swallow_apps, sizeof(cfg->swallow_apps), "mpv,imv,swayimg,zathura");

    add_or_replace_bind(cfg, true, 0, XKB_KEY_Return, CRUOR_ACT_EXEC, 0, "foot");
    add_or_replace_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_Return, CRUOR_ACT_MASTER_PROMOTE, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_f, CRUOR_ACT_EXEC, 0, "fuzzel");
    add_or_replace_bind(cfg, true, 0, XKB_KEY_p, CRUOR_ACT_EXEC, 0, "cruor-menu");
    add_or_replace_bind(cfg, true, 0, XKB_KEY_b, CRUOR_ACT_EXEC, 0, "cruor-browser");
    add_or_replace_bind(cfg, true, 0, XKB_KEY_t, CRUOR_ACT_EXEC, 0, "cruor-theme menu");
    add_or_replace_bind(cfg, true, WLR_MODIFIER_CTRL, XKB_KEY_l, CRUOR_ACT_EXEC, 0, "swaylock");
    add_or_replace_bind(cfg, false, 0, XKB_KEY_Print, CRUOR_ACT_EXEC, 0, "cruor-screenshot full");
    add_or_replace_bind(cfg, false, WLR_MODIFIER_SHIFT, XKB_KEY_Print, CRUOR_ACT_EXEC, 0, "cruor-screenshot region");
    add_or_replace_bind(cfg, false, 0, XKB_KEY_XF86AudioRaiseVolume, CRUOR_ACT_EXEC, 0, "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ 5%+");
    add_or_replace_bind(cfg, false, 0, XKB_KEY_XF86AudioLowerVolume, CRUOR_ACT_EXEC, 0, "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-");
    add_or_replace_bind(cfg, false, 0, XKB_KEY_XF86AudioMute, CRUOR_ACT_EXEC, 0, "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle");
    add_or_replace_bind(cfg, false, 0, XKB_KEY_XF86MonBrightnessUp, CRUOR_ACT_EXEC, 0, "brightnessctl set +5%");
    add_or_replace_bind(cfg, false, 0, XKB_KEY_XF86MonBrightnessDown, CRUOR_ACT_EXEC, 0, "brightnessctl set 5%-");
    add_or_replace_bind(cfg, true, 0, XKB_KEY_q, CRUOR_ACT_CLOSE, 0, NULL);
    add_or_replace_bind(cfg, false, WLR_MODIFIER_ALT, XKB_KEY_F4, CRUOR_ACT_CLOSE, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_m, CRUOR_ACT_TOGGLE_MODE, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_space, CRUOR_ACT_TOGGLE_FLOAT, 0, NULL);
    add_or_replace_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_f, CRUOR_ACT_FULLSCREEN, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_Tab, CRUOR_ACT_FOCUS_NEXT, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_j, CRUOR_ACT_FOCUS_NEXT, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_k, CRUOR_ACT_FOCUS_PREV, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_h, CRUOR_ACT_MASTER_SHRINK, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_l, CRUOR_ACT_MASTER_GROW, 0, NULL);
    add_or_replace_bind(cfg, true, 0, XKB_KEY_period, CRUOR_ACT_OUTPUT_FOCUS_NEXT, 0, NULL);
    add_or_replace_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_period, CRUOR_ACT_OUTPUT_MOVE_NEXT, 0, NULL);
    add_or_replace_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_r, CRUOR_ACT_RELOAD, 0, NULL);
    add_or_replace_bind(cfg, true, WLR_MODIFIER_SHIFT, XKB_KEY_e, CRUOR_ACT_EXIT, 0, NULL);

    for (int i = 0; i < 6; i++) {
        xkb_keysym_t k = (xkb_keysym_t)(XKB_KEY_1 + i);
        add_or_replace_bind(cfg, true, 0, k, CRUOR_ACT_WS, i, NULL);
        add_or_replace_bind(cfg, true, WLR_MODIFIER_SHIFT, k, CRUOR_ACT_MOVE_WS, i, NULL);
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
        if (strcasecmp(tok, "none") == 0 || strcasecmp(tok, "off") == 0) {
            return 0;
        } else if (strcasecmp(tok, "alt") == 0 || strcasecmp(tok, "mod1") == 0) {
            mask |= WLR_MODIFIER_ALT;
        } else if (strcasecmp(tok, "super") == 0 || strcasecmp(tok, "logo") == 0 ||
                   strcasecmp(tok, "mod4") == 0 || strcasecmp(tok, "win") == 0) {
            mask |= WLR_MODIFIER_LOGO;
        } else if (strcasecmp(tok, "ctrl") == 0 || strcasecmp(tok, "control") == 0) {
            mask |= WLR_MODIFIER_CTRL;
        } else if (strcasecmp(tok, "shift") == 0) {
            mask |= WLR_MODIFIER_SHIFT;
        }
    }
    return mask ? mask : WLR_MODIFIER_LOGO;
}

static xkb_keysym_t parse_keysym_token(const char *raw) {
    if (!raw || !*raw) return XKB_KEY_NoSymbol;
    if (strcasecmp(raw, "Enter") == 0) return XKB_KEY_Return;
    if (strcasecmp(raw, "Esc") == 0) return XKB_KEY_Escape;
    if (strcasecmp(raw, "Space") == 0) return XKB_KEY_space;
    if (strcasecmp(raw, "BackSpace") == 0) return XKB_KEY_BackSpace;
    if (strcmp(raw, "+") == 0) return XKB_KEY_plus;
    return xkb_keysym_from_name(raw, XKB_KEYSYM_CASE_INSENSITIVE);
}

static bool parse_combo(const char *combo, bool *out_main, uint32_t *out_mods, xkb_keysym_t *out_sym) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", combo);
    *out_main = false;
    *out_mods = 0;
    *out_sym = XKB_KEY_NoSymbol;

    char *trimmed = trim_ws(buf);
    if (strcmp(trimmed, "+") == 0) {
        *out_sym = XKB_KEY_plus;
        return true;
    }
    bool trailing_plus = false;
    size_t tlen = strlen(trimmed);
    if (tlen >= 2 && trimmed[tlen - 1] == '+' && trimmed[tlen - 2] != '+') {
        return false;
    } else if (tlen >= 2 && trimmed[tlen - 1] == '+' && trimmed[tlen - 2] == '+') {
        trailing_plus = true;
        trimmed[tlen - 1] = '\0';
    }

    char *tokens[16];
    int nt = 0;
    char *save = NULL;
    for (char *tok = strtok_r(trimmed, "+", &save); tok && nt < 16; tok = strtok_r(NULL, "+", &save)) {
        char *t = trim_ws(tok);
        if (*t) tokens[nt++] = t;
    }
    if (trailing_plus && nt < 16) tokens[nt++] = "+";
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

static void parse_bind_line(struct cruor_config *cfg, char *rhs) {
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
    if (!parse_combo(combo, &uses_main, &mods, &sym)) {
        fprintf(stderr, "cruorwm config: invalid bind combo: %s\n", combo);
        return;
    }

    enum cruor_action act = CRUOR_ACT_NONE;
    int ws_idx = 0;
    if (strcasecmp(act_str, "exec") == 0) act = CRUOR_ACT_EXEC;
    else if (strcasecmp(act_str, "close") == 0) act = CRUOR_ACT_CLOSE;
    else if (strcasecmp(act_str, "reload") == 0) act = CRUOR_ACT_RELOAD;
    else if (strcasecmp(act_str, "exit") == 0 || strcasecmp(act_str, "quit") == 0) act = CRUOR_ACT_EXIT;
    else if (strcasecmp(act_str, "toggle_mode") == 0) act = CRUOR_ACT_TOGGLE_MODE;
    else if (strcasecmp(act_str, "toggle_float") == 0) act = CRUOR_ACT_TOGGLE_FLOAT;
    else if (strcasecmp(act_str, "fullscreen") == 0) act = CRUOR_ACT_FULLSCREEN;
    else if (strcasecmp(act_str, "maximize") == 0) act = CRUOR_ACT_MAXIMIZE;
    else if (strcasecmp(act_str, "focus_next") == 0) act = CRUOR_ACT_FOCUS_NEXT;
    else if (strcasecmp(act_str, "focus_prev") == 0) act = CRUOR_ACT_FOCUS_PREV;
    else if (strcasecmp(act_str, "master_promote") == 0) act = CRUOR_ACT_MASTER_PROMOTE;
    else if (strcasecmp(act_str, "master_grow") == 0) act = CRUOR_ACT_MASTER_GROW;
    else if (strcasecmp(act_str, "master_shrink") == 0) act = CRUOR_ACT_MASTER_SHRINK;
    else if (strcasecmp(act_str, "output_focus_next") == 0) act = CRUOR_ACT_OUTPUT_FOCUS_NEXT;
    else if (strcasecmp(act_str, "output_move_next") == 0) act = CRUOR_ACT_OUTPUT_MOVE_NEXT;
    else if (strcasecmp(act_str, "kb_next") == 0) act = CRUOR_ACT_KB_NEXT;
    else if (strcasecmp(act_str, "ws") == 0) {
        act = CRUOR_ACT_WS;
        ws_idx = atoi(arg) - 1;
        if (ws_idx < 0 || ws_idx >= 6) return;
    } else if (strcasecmp(act_str, "move_ws") == 0) {
        act = CRUOR_ACT_MOVE_WS;
        ws_idx = atoi(arg) - 1;
        if (ws_idx < 0 || ws_idx >= 6) return;
    } else {
        fprintf(stderr, "cruorwm config: unknown bind action: %s\n", act_str);
        return;
    }
    add_or_replace_bind(cfg, uses_main, mods, sym, act, ws_idx, arg);
}

static void parse_rule_line(struct cruor_config *cfg, char *rhs) {
    if (cfg->n_rules >= CRUOR_MAX_RULES) return;
    char *c = strchr(rhs, ',');
    if (!c) return;
    *c = '\0';
    char *match = trim_ws(rhs);
    char *flags = trim_ws(c + 1);
    if (!*match || !*flags) return;

    struct cruor_window_rule tmp = {0};
    tmp.ws_idx = -1;
    snprintf(tmp.match, sizeof(tmp.match), "%s", match);

    char *save = NULL;
    for (char *tok = strtok_r(flags, "|,", &save); tok; tok = strtok_r(NULL, "|,", &save)) {
        char *t = trim_ws(tok);
        if (strcasecmp(t, "float") == 0) { tmp.set_float = true; tmp.set_tile = false; }
        else if (strcasecmp(t, "tile") == 0) { tmp.set_tile = true; tmp.set_float = false; }
        else if (strcasecmp(t, "fullscreen") == 0) tmp.set_fullscreen = true;
        else if (strcasecmp(t, "center") == 0) tmp.set_center = true;
        else if (strcasecmp(t, "no_border") == 0) tmp.set_no_border = true;
        else if (strncasecmp(t, "ws", 2) == 0 && (t[2] == ' ' || t[2] == '\t' || t[2] == ':')) {
            char *endp = NULL;
            long wnum = strtol(t + 3, &endp, 10);
            if (!endp || *endp != '\0' || wnum < 1 || wnum > 6) return;
            tmp.ws_idx = (int)(wnum - 1);
        }
    }
    if (!tmp.set_float && !tmp.set_tile && !tmp.set_fullscreen &&
        !tmp.set_center && !tmp.set_no_border && tmp.ws_idx < 0) {
        return;
    }
    cfg->rules[cfg->n_rules++] = tmp;
}

static void parse_output_line(struct cruor_config *cfg, char *rhs) {
    char *parts[8] = {0};
    int np = 0;
    char *save = NULL;
    for (char *tok = strtok_r(rhs, ",", &save); tok && np < 8; tok = strtok_r(NULL, ",", &save)) {
        parts[np++] = trim_ws(tok);
    }
    if (np < 1 || !*parts[0]) return;
    int idx = -1;
    for (int i = 0; i < cfg->n_output_rules; i++) {
        if (strcmp(cfg->output_rules[i].name, parts[0]) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        if (cfg->n_output_rules >= CRUOR_MAX_OUTPUT_RULES) return;
        idx = cfg->n_output_rules++;
    }
    struct cruor_output_rule *o = &cfg->output_rules[idx];
    memset(o, 0, sizeof(*o));
    o->scale = 1.0f;
    snprintf(o->name, sizeof(o->name), "%s", parts[0]);
    if (np >= 2) {
        if (strcasecmp(parts[1], "disable") == 0 || strcasecmp(parts[1], "off") == 0) {
            o->disabled = true;
            return;
        }
        int w = 0, h = 0;
        const char *at = strchr(parts[1], '@');
        if (sscanf(parts[1], "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
            o->width = w;
            o->height = h;
            if (at) {
                double hz = parse_float_c(at + 1);
                o->refresh_mhz = (hz > 0.0) ? (int)(hz * 1000.0 + 0.5) : 0;
            }
        }
    }
    if (np >= 3) {
        int x = 0, y = 0;
        if (sscanf(parts[2], "%dx%d", &x, &y) == 2) {
            o->pos_x = x;
            o->pos_y = y;
            o->has_pos = true;
        }
    }
    if (np >= 4) {
        float sc = (float)parse_float_c(parts[3]);
        if (sc >= 0.5f && sc <= 4.0f) o->scale = sc;
    }
    for (int pi = 4; pi < np; pi++) {
        if (strcasecmp(parts[pi], "vrr") == 0) {
            o->vrr = true;
        } else if (strcasecmp(parts[pi], "disable") == 0 || strcasecmp(parts[pi], "off") == 0) {
            o->disabled = true;
        } else if (strncasecmp(parts[pi], "transform:", 10) == 0 || strncasecmp(parts[pi], "transform ", 10) == 0) {
            const char *tv = parts[pi] + 10;
            while (*tv == ' ' || *tv == '\t') tv++;
            if (strcasecmp(tv, "normal") == 0 || strcmp(tv, "0") == 0) { o->transform = 0; o->has_transform = true; }
            else if (strcmp(tv, "90") == 0) { o->transform = 1; o->has_transform = true; }
            else if (strcmp(tv, "180") == 0) { o->transform = 2; o->has_transform = true; }
            else if (strcmp(tv, "270") == 0) { o->transform = 3; o->has_transform = true; }
            else if (strcasecmp(tv, "flipped") == 0) { o->transform = 4; o->has_transform = true; }
            else if (strcasecmp(tv, "flipped-90") == 0) { o->transform = 5; o->has_transform = true; }
            else if (strcasecmp(tv, "flipped-180") == 0) { o->transform = 6; o->has_transform = true; }
            else if (strcasecmp(tv, "flipped-270") == 0) { o->transform = 7; o->has_transform = true; }
        }
    }
}

static void strip_inline_comment(char *s) {
    bool in_sq = false, in_dq = false;
    for (size_t i = 0; s[i]; i++) {
        char c = s[i];
        if (c == '\\' && in_dq && s[i + 1]) {
            i++;
            continue;
        }
        if (c == '\'' && !in_dq) in_sq = !in_sq;
        else if (c == '"' && !in_sq) in_dq = !in_dq;
        else if (c == '#' && !in_sq && !in_dq && i > 0 && isspace((unsigned char)s[i - 1])) {
            s[i] = '\0';
            return;
        }
    }
}

static bool parse_config_file(struct cruor_config *cfg, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) >= 0) {
        char *p = trim_ws(line);
        if (!*p || *p == '#') continue;
        strip_inline_comment(p);
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(p);
        char *v = trim_ws(eq + 1);
        if (strcasecmp(k, "mod") == 0) {
            cfg->main_mod = parse_main_mod(v);
        } else if (strcasecmp(k, "default_mode") == 0) {
            cfg->default_mode = (strcasecmp(v, "float") == 0) ? CRUOR_MODE_FLOAT : CRUOR_MODE_TILE;
        } else if (strcasecmp(k, "repeat_rate") == 0) {
            int r = atoi(v);
            if (r >= 1 && r <= 200) cfg->repeat_rate = r;
        } else if (strcasecmp(k, "repeat_delay") == 0) {
            int d = atoi(v);
            if (d >= 100 && d <= 2000) cfg->repeat_delay = d;
        } else if (strcasecmp(k, "focus_follows_mouse") == 0) {
            cfg->focus_follows_mouse = parse_bool_val(v);
        } else if (strcasecmp(k, "smart_gaps") == 0) {
            cfg->smart_gaps = parse_bool_val(v);
        } else if (strcasecmp(k, "smart_borders") == 0) {
            cfg->smart_borders = parse_bool_val(v);
        } else if (strcasecmp(k, "swallow") == 0 || strcasecmp(k, "swallow_enabled") == 0) {
            cfg->swallow_enabled = parse_bool_val(v);
        } else if (strcasecmp(k, "swallow_terms") == 0) {
            snprintf(cfg->swallow_terms, sizeof(cfg->swallow_terms), "%s", v);
        } else if (strcasecmp(k, "swallow_apps") == 0) {
            snprintf(cfg->swallow_apps, sizeof(cfg->swallow_apps), "%s", v);
        } else if (strcasecmp(k, "master_ratio") == 0) {
            float mr = (float)parse_float_c(v);
            if (mr >= 0.25f && mr <= 0.85f) cfg->master_ratio = mr;
        } else if (strcasecmp(k, "nmaster") == 0) {
            int nm = atoi(v);
            if (nm >= 1 && nm <= 4) cfg->nmaster = nm;
        } else if (strcasecmp(k, "kb_layout") == 0) {
            if (*v) snprintf(cfg->kb_layout, sizeof(cfg->kb_layout), "%s", v);
        } else if (strcasecmp(k, "kb_options") == 0) {
            snprintf(cfg->kb_options, sizeof(cfg->kb_options), "%s", v);
        } else if (strcasecmp(k, "natural_scroll") == 0) {
            cfg->natural_scroll = parse_bool_val(v);
        } else if (strcasecmp(k, "tap_to_click") == 0) {
            cfg->tap_to_click = parse_bool_val(v);
        } else if (strcasecmp(k, "accel_speed") == 0) {
            double sp = parse_float_c(v);
            if (sp < -1.0) sp = -1.0;
            if (sp > 1.0) sp = 1.0;
            cfg->accel_speed = sp;
            cfg->has_accel_speed = true;
        } else if (strcasecmp(k, "xcursor_theme") == 0) {
            snprintf(cfg->xcursor_theme, sizeof(cfg->xcursor_theme), "%s", v);
        } else if (strcasecmp(k, "xcursor_size") == 0) {
            int sz = atoi(v);
            if (sz >= 12 && sz <= 96) cfg->xcursor_size = sz;
        } else if (strcasecmp(k, "clear_binds") == 0 && parse_bool_val(v)) {
            cfg->n_binds = 0;
        } else if (strcasecmp(k, "unbind") == 0) {
            bool um = false; uint32_t md = 0; xkb_keysym_t sy = XKB_KEY_NoSymbol;
            if (parse_combo(v, &um, &md, &sy)) remove_bind(cfg, um, md, sy);
        } else if (strcasecmp(k, "bind") == 0) {
            parse_bind_line(cfg, v);
        } else if (strcasecmp(k, "rule") == 0) {
            parse_rule_line(cfg, v);
        } else if (strcasecmp(k, "output") == 0) {
            parse_output_line(cfg, v);
        } else if (strcasecmp(k, "exec_once") == 0) {
            if (cfg->n_exec_once < CRUOR_MAX_EXEC_ONCE && *v) {
                snprintf(cfg->exec_once[cfg->n_exec_once++], 512, "%s", v);
            }
        }
    }
    free(line);
    fclose(f);
    return true;
}

bool cruor_config_load(struct cruor_config *cfg) {
    cruor_config_defaults(cfg);
    const char *env_layout = getenv("XKB_DEFAULT_LAYOUT");
    const char *env_opts = getenv("XKB_DEFAULT_OPTIONS");
    if (env_layout && *env_layout) snprintf(cfg->kb_layout, sizeof(cfg->kb_layout), "%s", env_layout);
    if (env_opts && *env_opts) snprintf(cfg->kb_options, sizeof(cfg->kb_options), "%s", env_opts);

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

bool cruor_config_main_mod_active(const struct cruor_config *cfg, uint32_t pressed) {
    if (cfg->main_mod == 0) return false;
    uint32_t m = pressed & CRUOR_ALL_MODS;
    return m == cfg->main_mod;
}

static bool mods_match(const struct cruor_config *cfg, const struct cruor_keybind *b, uint32_t pressed) {
    uint32_t m = pressed & CRUOR_ALL_MODS;
    if (!b->uses_main_mod) {
        return m == b->mods;
    }
    if (cfg->main_mod == 0) return false;
    if ((m & cfg->main_mod) != cfg->main_mod) return false;
    if ((m & b->mods) != b->mods) return false;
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
    for (int i = 0; i < cfg->n_binds; i++) {
        const struct cruor_keybind *b = &cfg->binds[i];
        if (!mods_match(cfg, b, mods)) continue;
        if (syms_contain(syms, nsyms, b->sym)) return b;
    }
    for (int i = 0; i < cfg->n_binds; i++) {
        const struct cruor_keybind *b = &cfg->binds[i];
        if (!mods_match(cfg, b, mods)) continue;
        if (syms_contain(base_syms, nbase, b->sym)) return b;
    }
    for (int i = 0; i < cfg->n_binds; i++) {
        const struct cruor_keybind *b = &cfg->binds[i];
        if (!mods_match(cfg, b, mods)) continue;
        if (syms_contain(l0_syms, nl0, b->sym)) return b;
    }
    return NULL;
}
