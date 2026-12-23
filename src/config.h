#ifndef CRUOR_CONFIG_H
#define CRUOR_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#define CRUOR_MAX_BINDS 128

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

struct cruor_config {
    uint32_t main_mod;
    int repeat_rate;
    int repeat_delay;
    bool focus_follows_mouse;
    struct cruor_keybind binds[CRUOR_MAX_BINDS];
    int n_binds;
};

void cruor_config_defaults(struct cruor_config *cfg);
bool cruor_config_load(struct cruor_config *cfg);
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
