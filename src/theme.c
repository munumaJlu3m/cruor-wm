#define _POSIX_C_SOURCE 200809L

#include "theme.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!src || !cap) return;
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static char *strip_quotes(char *s) {
    s = trim_ws(s);
    size_t len = strlen(s);
    if (len >= 2 && ((s[0] == '"' && s[len - 1] == '"') || (s[0] == '\'' && s[len - 1] == '\''))) {
        s[len - 1] = '\0';
        s++;
    }
    return s;
}

static void unescape_quoted(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    size_t di = 0;
    for (size_t i = 0; src[i] && di + 1 < cap; i++) {
        if (src[i] == '\\' && (src[i + 1] == '"' || src[i + 1] == '\\')) {
            i++;
        }
        dst[di++] = src[i];
    }
    dst[di] = '\0';
}

static void copy_path(char *dst, size_t cap, const char *src) {
    if (!src || !cap) return;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", src);
    char *t = trim_ws(buf);
    size_t len = strlen(t);
    char clean[512];
    if (len >= 2 && t[0] == '"' && t[len - 1] == '"') {
        t[len - 1] = '\0';
        unescape_quoted(clean, sizeof(clean), t + 1);
    } else if (len >= 2 && t[0] == '\'' && t[len - 1] == '\'') {
        t[len - 1] = '\0';
        copy_str(clean, sizeof(clean), t + 1);
    } else {
        copy_str(clean, sizeof(clean), t);
    }
    if (clean[0] == '~' && (clean[1] == '/' || clean[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && *home) {
            size_t hlen = strlen(home);
            size_t rlen = strlen(clean + 1);
            if (hlen + rlen < cap) {
                memcpy(dst, home, hlen);
                memcpy(dst + hlen, clean + 1, rlen + 1);
            } else {
                dst[0] = '\0';
            }
            return;
        }
    }
    copy_str(dst, cap, clean);
}

static bool is_valid_wall_mode(const char *src) {
    return strcasecmp(src, "fill") == 0 || strcasecmp(src, "fit") == 0 ||
           strcasecmp(src, "stretch") == 0 || strcasecmp(src, "center") == 0 ||
           strcasecmp(src, "tile") == 0;
}

static void normalize_wall_mode(char *dst, size_t cap, const char *src) {
    if (strcasecmp(src, "fit") == 0) copy_str(dst, cap, "fit");
    else if (strcasecmp(src, "stretch") == 0) copy_str(dst, cap, "stretch");
    else if (strcasecmp(src, "center") == 0) copy_str(dst, cap, "center");
    else if (strcasecmp(src, "tile") == 0) copy_str(dst, cap, "tile");
    else copy_str(dst, cap, "fill");
}

static void set_wall_output(struct cruor_theme *t, const char *raw) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", raw);
    char *c1 = strchr(buf, ',');
    if (!c1) return;
    *c1 = '\0';
    char *out_name = strip_quotes(buf);
    char *rest = trim_ws(c1 + 1);
    if (!*out_name || !*rest) return;

    char mode_buf[16] = "fill";
    char *path_part = rest;

    if (rest[0] == '"' || rest[0] == '\'') {
        char q = rest[0];
        char *end = NULL;
        for (char *p = rest + 1; *p; p++) {
            if (q == '"' && *p == '\\' && p[1]) {
                p++;
                continue;
            }
            if (*p == q) {
                end = p;
                break;
            }
        }
        if (end) {
            char *after = trim_ws(end + 1);
            if (*after == ',') {
                char *ms = strip_quotes(after + 1);
                if (is_valid_wall_mode(ms)) normalize_wall_mode(mode_buf, sizeof(mode_buf), ms);
            }
            end[1] = '\0';
        }
    } else {
        char *last_comma = strrchr(rest, ',');
        if (last_comma) {
            char *ms = strip_quotes(last_comma + 1);
            if (is_valid_wall_mode(ms)) {
                normalize_wall_mode(mode_buf, sizeof(mode_buf), ms);
                *last_comma = '\0';
                path_part = trim_ws(rest);
            }
        }
    }

    int idx = -1;
    for (int i = 0; i < t->n_wall_outputs; i++) {
        if (strcmp(t->wall_outputs[i].output, out_name) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        if (t->n_wall_outputs >= CRUOR_MAX_WALL_OUT) return;
        idx = t->n_wall_outputs++;
    }
    copy_str(t->wall_outputs[idx].output, sizeof(t->wall_outputs[idx].output), out_name);
    copy_path(t->wall_outputs[idx].path, sizeof(t->wall_outputs[idx].path), path_part);
    copy_str(t->wall_outputs[idx].mode, sizeof(t->wall_outputs[idx].mode), mode_buf);
}

static bool is_hex_color_token(const char *s) {
    if (*s != '#') return false;
    size_t n = 0;
    while (isxdigit((unsigned char)s[1 + n])) n++;
    char end = s[1 + n];
    return (n == 3 || n == 4 || n == 6 || n == 8) &&
           (end == '\0' || isspace((unsigned char)end));
}

static void strip_inline_comment(char *s) {
    bool in_sq = false, in_dq = false, seen_content = false;
    for (size_t i = 0; s[i]; i++) {
        char c = s[i];
        if (c == '\\' && in_dq && s[i + 1]) {
            seen_content = true;
            i++;
            continue;
        }
        if (c == '\'' && !in_dq) {
            seen_content = true;
            in_sq = !in_sq;
        } else if (c == '"' && !in_sq) {
            seen_content = true;
            in_dq = !in_dq;
        } else if (c == '#' && !in_sq && !in_dq && (i == 0 || isspace((unsigned char)s[i - 1]))) {
            bool starts_hex = (!seen_content && is_hex_color_token(s + i));
            bool ends_or_ws = (s[i + 1] == '\0' || isspace((unsigned char)s[i + 1]));
            if (!starts_hex && (!seen_content || ends_or_ws)) {
                s[i] = '\0';
                return;
            }
            seen_content = true;
        } else if (!isspace((unsigned char)c)) {
            seen_content = true;
        }
    }
}

void cruor_theme_defaults(struct cruor_theme *t) {
    memset(t, 0, sizeof(*t));
    copy_str(t->name, sizeof(t->name), "dark-wine");
    copy_str(t->bg_hex, sizeof(t->bg_hex), "#0b090a");
    copy_str(t->bar_bg_hex, sizeof(t->bar_bg_hex), "#120d10");
    copy_str(t->surface_hex, sizeof(t->surface_hex), "#1c1317");
    copy_str(t->border_active_hex, sizeof(t->border_active_hex), "#8b2232");
    copy_str(t->border_inactive_hex, sizeof(t->border_inactive_hex), "#44242c");
    copy_str(t->accent_hex, sizeof(t->accent_hex), "#a83244");
    copy_str(t->fg_hex, sizeof(t->fg_hex), "#e6d5d8");
    copy_str(t->fg_dim_hex, sizeof(t->fg_dim_hex), "#9e858b");
    t->wallpaper[0] = '\0';
    copy_str(t->wallpaper_mode, sizeof(t->wallpaper_mode), "fill");
    t->gap = 8;
    t->border_width = 2;
    t->bar_height = 28;
    t->bar_pos = 0;
    t->bar_size = 0;
    t->bar_show_cpu = true;
    t->bar_show_empty_workspaces = false;
    copy_str(t->bar_modules, sizeof(t->bar_modules), "tray bat temp cpu ram clock");
    copy_str(t->bar_sep, sizeof(t->bar_sep), "");
    copy_str(t->font, sizeof(t->font), "DejaVu Sans Mono");
    copy_str(t->urgent_hex, sizeof(t->urgent_hex), "#e05555");
}

static int parse_bar_pos_val(const char *v) {
    if (strcasecmp(v, "top") == 0) return 1;
    if (strcasecmp(v, "left") == 0) return 2;
    if (strcasecmp(v, "right") == 0) return 3;
    return 0;
}

static bool parse_theme_file(struct cruor_theme *t, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) >= 0) {
        char *p = trim_ws(line);
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(p);
        char *raw_v = eq + 1;
        size_t rlen = strlen(raw_v);
        while (rlen > 0 && (raw_v[rlen - 1] == '\n' || raw_v[rlen - 1] == '\r')) raw_v[--rlen] = '\0';
        strip_inline_comment(raw_v);
        char *v = trim_ws(raw_v);
        if (strcasecmp(k, "name") == 0) copy_str(t->name, sizeof(t->name), strip_quotes(v));
        else if (strcasecmp(k, "bg") == 0) copy_str(t->bg_hex, sizeof(t->bg_hex), strip_quotes(v));
        else if (strcasecmp(k, "bar_bg") == 0) copy_str(t->bar_bg_hex, sizeof(t->bar_bg_hex), strip_quotes(v));
        else if (strcasecmp(k, "surface") == 0) copy_str(t->surface_hex, sizeof(t->surface_hex), strip_quotes(v));
        else if (strcasecmp(k, "border_active") == 0) copy_str(t->border_active_hex, sizeof(t->border_active_hex), strip_quotes(v));
        else if (strcasecmp(k, "border_inactive") == 0) copy_str(t->border_inactive_hex, sizeof(t->border_inactive_hex), strip_quotes(v));
        else if (strcasecmp(k, "accent") == 0) copy_str(t->accent_hex, sizeof(t->accent_hex), strip_quotes(v));
        else if (strcasecmp(k, "fg") == 0) copy_str(t->fg_hex, sizeof(t->fg_hex), strip_quotes(v));
        else if (strcasecmp(k, "fg_dim") == 0) copy_str(t->fg_dim_hex, sizeof(t->fg_dim_hex), strip_quotes(v));
        else if (strcasecmp(k, "urgent") == 0) copy_str(t->urgent_hex, sizeof(t->urgent_hex), strip_quotes(v));
        else if (strcasecmp(k, "font") == 0 && *v) copy_str(t->font, sizeof(t->font), strip_quotes(v));
        else if (strcasecmp(k, "wallpaper") == 0) copy_path(t->wallpaper, sizeof(t->wallpaper), v);
        else if (strcasecmp(k, "wallpaper_mode") == 0) normalize_wall_mode(t->wallpaper_mode, sizeof(t->wallpaper_mode), strip_quotes(v));
        else if (strcasecmp(k, "wallpaper_output") == 0) set_wall_output(t, v);
        else if (strcasecmp(k, "gap") == 0) t->gap = atoi(v);
        else if (strcasecmp(k, "border_width") == 0) t->border_width = atoi(v);
        else if (strcasecmp(k, "bar_height") == 0) t->bar_height = atoi(v);
        else if (strcasecmp(k, "bar_position") == 0) t->bar_pos = parse_bar_pos_val(strip_quotes(v));
        else if (strcasecmp(k, "bar_size") == 0) t->bar_size = atoi(v);
        else if (strcasecmp(k, "bar_modules") == 0) copy_str(t->bar_modules, sizeof(t->bar_modules), strip_quotes(v));
        else if (strcasecmp(k, "bar_sep") == 0) {
            if (!*v) {
                t->bar_sep[0] = '\0';
            } else {
                char *sp = raw_v;
                char *lead = sp;
                while (*lead && isspace((unsigned char)*lead)) lead++;
                size_t ll = strlen(lead);
                while (ll > 0 && isspace((unsigned char)lead[ll - 1])) lead[--ll] = '\0';
                if (ll >= 2 && ((lead[0] == '"' && lead[ll - 1] == '"') || (lead[0] == '\'' && lead[ll - 1] == '\''))) {
                    lead[ll - 1] = '\0';
                    lead++;
                    copy_str(t->bar_sep, sizeof(t->bar_sep), lead);
                } else {
                    if (*sp == ' ') sp++;
                    copy_str(t->bar_sep, sizeof(t->bar_sep), sp);
                }
            }
        }
        else if (strcasecmp(k, "bar_show_cpu") == 0) {
            t->bar_show_cpu = (strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0 ||
                               strcasecmp(v, "on") == 0 || strcmp(v, "1") == 0);
        }
        else if (strcasecmp(k, "bar_show_empty_workspaces") == 0) {
            t->bar_show_empty_workspaces = (strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0 ||
                                            strcasecmp(v, "on") == 0 || strcmp(v, "1") == 0);
        }
    }
    free(line);
    fclose(f);
    if (t->gap < 0) t->gap = 0;
    if (t->gap > 128) t->gap = 128;
    if (t->border_width < 0) t->border_width = 0;
    if (t->border_width > 32) t->border_width = 32;
    if (t->bar_height < 20) t->bar_height = 20;
    if (t->bar_height > 200) t->bar_height = 200;
    if (t->bar_size < 0) t->bar_size = 0;
    if (t->bar_size > 200) t->bar_size = 200;
    return true;
}

bool cruor_theme_load(struct cruor_theme *t) {
    cruor_theme_defaults(t);
    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[512];
    bool loaded_theme = false;

    if (xdg_cfg && *xdg_cfg) {
        snprintf(path, sizeof(path), "%s/cruor-wm/theme.conf", xdg_cfg);
        loaded_theme = parse_theme_file(t, path);
    }
    if (!loaded_theme && home && *home) {
        snprintf(path, sizeof(path), "%s/.config/cruor-wm/theme.conf", home);
        loaded_theme = parse_theme_file(t, path);
    }
    if (!loaded_theme) loaded_theme = parse_theme_file(t, "/etc/cruor-wm/theme.conf");
    if (!loaded_theme) loaded_theme = parse_theme_file(t, "/usr/share/cruor-wm/themes/dark-wine.conf");

    bool loaded_bar = false;
    if (xdg_cfg && *xdg_cfg) {
        snprintf(path, sizeof(path), "%s/cruor-wm/cruorwm.conf", xdg_cfg);
        loaded_bar = parse_theme_file(t, path);
    }
    if (!loaded_bar && home && *home) {
        snprintf(path, sizeof(path), "%s/.config/cruor-wm/cruorwm.conf", home);
        loaded_bar = parse_theme_file(t, path);
    }
    if (!loaded_bar) parse_theme_file(t, "/etc/cruor-wm/cruorwm.conf");
    if (!loaded_bar) parse_theme_file(t, "/usr/share/cruor-wm/cruorwm.conf");

    bool loaded_wall = false;
    if (xdg_cfg && *xdg_cfg) {
        snprintf(path, sizeof(path), "%s/cruor-wm/wallpaper.conf", xdg_cfg);
        loaded_wall = parse_theme_file(t, path);
    }
    if (!loaded_wall && home && *home) {
        snprintf(path, sizeof(path), "%s/.config/cruor-wm/wallpaper.conf", home);
        parse_theme_file(t, path);
    }

    return loaded_theme;
}

struct cruor_rgba cruor_parse_hex(const char *hex, float alpha) {
    struct cruor_rgba c = {0.0f, 0.0f, 0.0f, alpha};
    if (!hex) return c;
    while (*hex && isspace((unsigned char)*hex)) hex++;
    if (*hex == '#') hex++;
    size_t len = strlen(hex);
    while (len > 0 && isspace((unsigned char)hex[len - 1])) len--;
    if (len != 3 && len != 4 && len != 6 && len != 8) return c;
    for (size_t i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)hex[i])) return c;
    }
    char buf[9];
    memcpy(buf, hex, len);
    buf[len] = '\0';
    char *endptr = NULL;
    unsigned long v = strtoul(buf, &endptr, 16);
    if (!endptr || *endptr != '\0') return c;
    if (len == 3) {
        unsigned r = (unsigned)((v >> 8) & 0xf);
        unsigned g = (unsigned)((v >> 4) & 0xf);
        unsigned b = (unsigned)(v & 0xf);
        c.r = (float)((r << 4) | r) / 255.0f;
        c.g = (float)((g << 4) | g) / 255.0f;
        c.b = (float)((b << 4) | b) / 255.0f;
        c.a = alpha;
    } else if (len == 4) {
        unsigned r = (unsigned)((v >> 12) & 0xf);
        unsigned g = (unsigned)((v >> 8) & 0xf);
        unsigned b = (unsigned)((v >> 4) & 0xf);
        unsigned a = (unsigned)(v & 0xf);
        c.r = (float)((r << 4) | r) / 255.0f;
        c.g = (float)((g << 4) | g) / 255.0f;
        c.b = (float)((b << 4) | b) / 255.0f;
        c.a = ((float)((a << 4) | a) / 255.0f) * alpha;
    } else if (len == 6) {
        c.r = ((v >> 16) & 0xff) / 255.0f;
        c.g = ((v >> 8) & 0xff) / 255.0f;
        c.b = (v & 0xff) / 255.0f;
        c.a = alpha;
    } else if (len == 8) {
        c.r = ((v >> 24) & 0xff) / 255.0f;
        c.g = ((v >> 16) & 0xff) / 255.0f;
        c.b = ((v >> 8) & 0xff) / 255.0f;
        c.a = ((v & 0xff) / 255.0f) * alpha;
    }
    return c;
}
