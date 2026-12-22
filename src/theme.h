#ifndef CRUOR_THEME_H
#define CRUOR_THEME_H

#include <stdbool.h>

struct cruor_rgba {
    float r, g, b, a;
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
    int gap;
    int border_width;
    int bar_height;
};

void cruor_theme_defaults(struct cruor_theme *t);
bool cruor_theme_load(struct cruor_theme *t);
struct cruor_rgba cruor_parse_hex(const char *hex, float alpha);

#endif
