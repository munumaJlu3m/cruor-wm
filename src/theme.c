#include "theme.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!src || !cap) return;
    snprintf(dst, cap, "%s", src);
}

static void copy_path(char *dst, size_t cap, const char *src) {
    if (!src || !cap) return;
    if (src[0] == '~' && (src[1] == '/' || src[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && *home) {
            snprintf(dst, cap, "%s%s", home, src + 1);
            return;
        }
    }
    snprintf(dst, cap, "%s", src);
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

void cruor_theme_defaults(struct cruor_theme *t) {
    memset(t, 0, sizeof(*t));
    copy_str(t->name, sizeof(t->name), "crimson-noir");
    copy_str(t->bg_hex, sizeof(t->bg_hex), "#0b090a");
    copy_str(t->bar_bg_hex, sizeof(t->bar_bg_hex), "#120d10");
    copy_str(t->surface_hex, sizeof(t->surface_hex), "#1c1317");
    copy_str(t->border_active_hex, sizeof(t->border_active_hex), "#8b2232");
    copy_str(t->border_inactive_hex, sizeof(t->border_inactive_hex), "#2a161b");
    copy_str(t->accent_hex, sizeof(t->accent_hex), "#a83244");
    copy_str(t->fg_hex, sizeof(t->fg_hex), "#e6d5d8");
    copy_str(t->fg_dim_hex, sizeof(t->fg_dim_hex), "#846d72");
    t->wallpaper[0] = '\0';
    t->gap = 8;
    t->border_width = 2;
    t->bar_height = 28;
    t->bar_pos = 0;
    t->bar_size = 0;
    t->bar_show_cpu = true;
    copy_str(t->bar_modules, sizeof(t->bar_modules), "tray gpu net bt dnd vol kb bat temp cpu ram clock");
    copy_str(t->bar_sep, sizeof(t->bar_sep), "");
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
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = trim_ws(line);
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(p);
        char *v = trim_ws(eq + 1);
        if (strcmp(k, "name") == 0) copy_str(t->name, sizeof(t->name), v);
        else if (strcmp(k, "bg") == 0) copy_str(t->bg_hex, sizeof(t->bg_hex), v);
        else if (strcmp(k, "bar_bg") == 0) copy_str(t->bar_bg_hex, sizeof(t->bar_bg_hex), v);
        else if (strcmp(k, "surface") == 0) copy_str(t->surface_hex, sizeof(t->surface_hex), v);
        else if (strcmp(k, "border_active") == 0) copy_str(t->border_active_hex, sizeof(t->border_active_hex), v);
        else if (strcmp(k, "border_inactive") == 0) copy_str(t->border_inactive_hex, sizeof(t->border_inactive_hex), v);
        else if (strcmp(k, "accent") == 0) copy_str(t->accent_hex, sizeof(t->accent_hex), v);
        else if (strcmp(k, "fg") == 0) copy_str(t->fg_hex, sizeof(t->fg_hex), v);
        else if (strcmp(k, "fg_dim") == 0) copy_str(t->fg_dim_hex, sizeof(t->fg_dim_hex), v);
        else if (strcmp(k, "wallpaper") == 0) copy_path(t->wallpaper, sizeof(t->wallpaper), v);
        else if (strcmp(k, "gap") == 0) t->gap = atoi(v);
        else if (strcmp(k, "border_width") == 0) t->border_width = atoi(v);
        else if (strcmp(k, "bar_height") == 0) t->bar_height = atoi(v);
        else if (strcasecmp(k, "bar_position") == 0) t->bar_pos = parse_bar_pos_val(v);
        else if (strcasecmp(k, "bar_size") == 0) t->bar_size = atoi(v);
        else if (strcasecmp(k, "bar_modules") == 0) copy_str(t->bar_modules, sizeof(t->bar_modules), v);
        else if (strcasecmp(k, "bar_sep") == 0) copy_str(t->bar_sep, sizeof(t->bar_sep), v);
        else if (strcasecmp(k, "bar_show_cpu") == 0) {
            t->bar_show_cpu = (strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0 || strcmp(v, "1") == 0);
        }
    }
    fclose(f);
    if (t->gap < 0) t->gap = 0;
    if (t->border_width < 1) t->border_width = 1;
    if (t->bar_height < 20) t->bar_height = 20;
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
    if (!loaded_theme) loaded_theme = parse_theme_file(t, "/usr/share/cruor-wm/themes/crimson-noir.conf");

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

    return loaded_theme;
}

struct cruor_rgba cruor_parse_hex(const char *hex, float alpha) {
    struct cruor_rgba c = {0.0f, 0.0f, 0.0f, alpha};
    if (!hex) return c;
    if (hex[0] == '#') hex++;
    unsigned long v = strtoul(hex, NULL, 16);
    if (strlen(hex) == 6) {
        c.r = ((v >> 16) & 0xff) / 255.0f * alpha;
        c.g = ((v >> 8) & 0xff) / 255.0f * alpha;
        c.b = (v & 0xff) / 255.0f * alpha;
    }
    return c;
}
