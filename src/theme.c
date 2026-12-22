#include "theme.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!src || !cap) return;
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
    t->gap = 8;
    t->border_width = 2;
    t->bar_height = 28;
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
        else if (strcmp(k, "gap") == 0) t->gap = atoi(v);
        else if (strcmp(k, "border_width") == 0) t->border_width = atoi(v);
        else if (strcmp(k, "bar_height") == 0) t->bar_height = atoi(v);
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
    if (xdg_cfg && *xdg_cfg) {
        snprintf(path, sizeof(path), "%s/cruor-wm/theme.conf", xdg_cfg);
        if (parse_theme_file(t, path)) return true;
    }
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/cruor-wm/theme.conf", home);
        if (parse_theme_file(t, path)) return true;
    }
    if (parse_theme_file(t, "/etc/cruor-wm/theme.conf")) return true;
    return parse_theme_file(t, "/usr/share/cruor-wm/themes/crimson-noir.conf");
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
