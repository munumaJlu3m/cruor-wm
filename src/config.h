#ifndef CRUOR_CONFIG_H
#define CRUOR_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#define CRUOR_MAX_BINDS 128
#define CRUOR_MAX_RULES 64
#define CRUOR_MAX_OUTPUT_RULES 16
#define CRUOR_MAX_EXEC_ONCE 32

enum cruor_action {
    CRUOR_ACT_NONE = 0,
    CRUOR_ACT_EXEC,
    CRUOR_ACT_CLOSE,
    CRUOR_ACT_RELOAD,
    CRUOR_ACT_EXIT,
    CRUOR_ACT_TOGGLE_FLOAT,
    CRUOR_ACT_FULLSCREEN,
    CRUOR_ACT_FOCUS_NEXT,
    CRUOR_ACT_FOCUS_PREV,
    CRUOR_ACT_MASTER_PROMOTE,
    CRUOR_ACT_MASTER_GROW,
    CRUOR_ACT_MASTER_SHRINK,
    CRUOR_ACT_NMASTER_INC,
    CRUOR_ACT_NMASTER_DEC,
    CRUOR_ACT_LAYOUT_CYCLE,
    CRUOR_ACT_SCROLL_LEFT,
    CRUOR_ACT_SCROLL_RIGHT,
    CRUOR_ACT_OVERVIEW,
    CRUOR_ACT_SCRATCHPAD,
    CRUOR_ACT_STICKY,
    CRUOR_ACT_RESIZE_MODE,
    CRUOR_ACT_OUTPUT_FOCUS_NEXT,
    CRUOR_ACT_OUTPUT_MOVE_NEXT,
    CRUOR_ACT_KB_NEXT,
    CRUOR_ACT_WS,
    CRUOR_ACT_MOVE_WS,
    CRUOR_ACT_THEME_NEXT,
};

struct cruor_keybind {
    bool uses_main_mod;
    uint32_t mods;
    xkb_keysym_t sym;
    enum cruor_action act;
    int ws_idx;
    char cmd[256];
};

struct cruor_window_rule {
    char match[128];
    bool set_float;
    bool set_tile;
    bool set_fullscreen;
    bool set_center;
    bool set_sticky;
    bool set_no_border;
    int ws_idx; /* -1 = unchanged */
};

struct cruor_output_rule {
    char name[64];
    int width, height;
    int refresh_mhz;
    int pos_x, pos_y;
    bool has_pos;
    float scale;
    bool vrr;
};

struct cruor_config {
    uint32_t main_mod;
    int repeat_rate;
    int repeat_delay;
    bool focus_follows_mouse;
    bool smart_gaps;
    bool smart_borders;
    bool swallow_enabled;
    float master_ratio;
    int nmaster;
    char kb_layout[64];
    char kb_options[128];
    bool natural_scroll;
    bool tap_to_click;
    double accel_speed;
    bool has_accel_speed;
    char xcursor_theme[64];
    int xcursor_size;
    char swallow_terms[192];
    char swallow_apps[192];

    struct cruor_keybind binds[CRUOR_MAX_BINDS];
    int n_binds;

    struct cruor_window_rule rules[CRUOR_MAX_RULES];
    int n_rules;

    struct cruor_output_rule output_rules[CRUOR_MAX_OUTPUT_RULES];
    int n_output_rules;

    char exec_once[CRUOR_MAX_EXEC_ONCE][256];
    int n_exec_once;
};

void cruor_config_defaults(struct cruor_config *cfg);
bool cruor_config_load(struct cruor_config *cfg);
bool cruor_config_main_mod_active(const struct cruor_config *cfg, uint32_t pressed);
const struct cruor_keybind *cruor_config_match_bind(
    const struct cruor_config *cfg,
    uint32_t mods,
    const xkb_keysym_t *syms,
    int nsyms,
    const xkb_keysym_t *base_syms,
    int nbase,
    const xkb_keysym_t *l0_syms,
    int nl0);

#endif
