#ifndef CRUOR_THEME_H
#define CRUOR_THEME_H

#include <stdbool.h>

#define CRUOR_MAX_WALL_OUT 8

struct cruor_rgba {
    float r, g, b, a;
};

struct cruor_wall_override {
    char output[64];
    char path[256];
    char mode[16];
};

struct cruor_theme {
    char name[64];
    char bg_hex[16];
    char bar_bg_hex[16];
    char surface_hex[16];
    char border_active_hex[16];
    char border_inactive_hex[16];
    char accent_hex[16];
    char fg_hex[16];
    char fg_dim_hex[16];
    char wallpaper[256];
    char wallpaper_mode[16];
    struct cruor_wall_override wall_outputs[CRUOR_MAX_WALL_OUT];
    int n_wall_outputs;
    int gap;
    int border_width;
    int bar_height;
    int bar_pos; /* 0=bottom, 1=top, 2=left, 3=right */
    int bar_size;
    bool bar_show_cpu;
    bool bar_show_empty_workspaces;
    char bar_modules[192];
    char bar_sep[16];
    char font[96];
    char urgent_hex[16];
};

void cruor_theme_defaults(struct cruor_theme *t);
bool cruor_theme_load(struct cruor_theme *t);
struct cruor_rgba cruor_parse_hex(const char *hex, float alpha);

#endif
