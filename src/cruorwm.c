#define _GNU_SOURCE

#include "theme.h"
#include "config.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_tearing_control_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#ifdef HAVE_XWAYLAND
#include <wlr/xwayland/xwayland.h>
#endif

#ifdef HAVE_LIBINPUT
#include <libinput.h>
#include <wlr/backend/libinput.h>
#endif

#define NUM_WORKSPACES 6
#define MAX_IPC_CLIENTS 16
#define IPC_BUF_CAP 1024

enum cursor_mode {
    CURSOR_PASSTHROUGH,
    CURSOR_MOVE,
    CURSOR_RESIZE,
};

enum ws_layout {
    LAYOUT_TILE = 0,
    LAYOUT_MONOCLE,
    LAYOUT_GRID,
    LAYOUT_CENTER,
    LAYOUT_COUNT,
};

enum node_tag_type {
    NODE_VIEW = 1,
    NODE_LAYER = 2,
};

struct node_tag {
    enum node_tag_type type;
    void *ptr;
};

struct cruor_server;

struct cruor_output {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_output *wlr_output;
    struct wlr_scene_rect *bg_rect;
    struct wlr_box usable_area;

    struct wl_listener frame;
    struct wl_listener request_state;
    struct wl_listener destroy;
};

struct cruor_view {
    struct wl_list link;
    struct cruor_server *server;

    bool is_xwayland;
    union {
        struct wlr_xdg_toplevel *xdg;
#ifdef HAVE_XWAYLAND
        struct wlr_xwayland_surface *xwl;
#endif
    };

    struct wlr_scene_tree *tree;
    struct wlr_scene_tree *content;
    struct wlr_scene_rect *border[4];
    struct node_tag tag;

    int workspace;
    bool mapped;
    bool floating;
    bool fullscreen;
    bool sticky;
    bool scratchpad;
    bool no_border;
    bool rules_applied;
    bool override_redirect;
    struct wlr_box geom;
    struct wlr_box float_geom;

    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener commit;
    struct wl_listener destroy;
    struct wl_listener request_move;
    struct wl_listener request_resize;
    struct wl_listener request_maximize;
    struct wl_listener request_fullscreen;
    struct wl_listener set_title;

#ifdef HAVE_XWAYLAND
    struct wl_listener associate;
    struct wl_listener dissociate;
    struct wl_listener request_configure;
    struct wl_listener request_activate;
#endif
};

struct cruor_layer {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_layer_surface_v1 *layer_surface;
    struct wlr_scene_layer_surface_v1 *scene_layer;
    struct node_tag tag;
    bool mapped;

    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener destroy;
    struct wl_listener surface_commit;
    struct wl_listener new_popup;
};

struct cruor_popup {
    struct cruor_server *server;
    struct wlr_xdg_popup *xdg_popup;
    struct wl_listener commit;
    struct wl_listener reposition;
    struct wl_listener destroy;
};

struct cruor_lock_surface {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_session_lock_surface_v1 *lock_surface;
    struct wlr_scene_tree *scene_tree;
    struct wl_listener destroy;
};

struct cruor_keyboard {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_keyboard *wlr_keyboard;
    struct wl_listener modifiers;
    struct wl_listener key;
    struct wl_listener destroy;
};

struct cruor_server {
    struct wl_display *wl_display;
    struct wl_event_loop *event_loop;
    struct wlr_backend *backend;
    struct wlr_renderer *renderer;
    struct wlr_allocator *allocator;
    struct wlr_compositor *compositor;
    struct wlr_scene *scene;
    struct wlr_scene_output_layout *scene_layout;

    struct wlr_scene_tree *bg_tree;
    struct wlr_scene_tree *layer_bg;
    struct wlr_scene_tree *layer_bottom;
    struct wlr_scene_tree *ws_trees[NUM_WORKSPACES];
    struct wlr_scene_tree *float_tree;
    struct wlr_scene_tree *layer_top;
    struct wlr_scene_tree *layer_overlay;
    struct wlr_scene_tree *lock_tree;

    struct wlr_xdg_shell *xdg_shell;
    struct wl_listener new_xdg_toplevel;
    struct wl_listener new_xdg_popup;

    struct wlr_xdg_decoration_manager_v1 *xdg_deco;
    struct wl_listener new_xdg_deco;

    struct wlr_layer_shell_v1 *layer_shell;
    struct wl_listener new_layer_surface;
    struct wl_list layers;

    struct wlr_output_manager_v1 *output_mgr;
    struct wl_listener output_mgr_apply;
    struct wl_listener output_mgr_test;

    struct wlr_session_lock_manager_v1 *lock_mgr;
    struct wlr_session_lock_v1 *cur_lock;
    struct wl_listener new_lock;
    struct wl_listener lock_new_surface;
    struct wl_listener lock_unlock;
    struct wl_listener lock_destroy;
    struct wl_list lock_surfaces;
    bool locked;

    struct wlr_idle_notifier_v1 *idle_notifier;
    struct wlr_relative_pointer_manager_v1 *rel_ptr_mgr;
    struct wlr_pointer_constraints_v1 *ptr_constraints;
    struct wlr_pointer_constraint_v1 *active_constraint;
    struct wl_listener new_ptr_constraint;
    struct wl_listener constraint_destroy;

#ifdef HAVE_XWAYLAND
    struct wlr_xwayland *xwayland;
    struct wl_listener xwayland_ready;
    struct wl_listener new_xwayland_surface;
#endif

    struct wl_list views;
    struct cruor_view *focused_view;
    int current_ws;
    int active_output_idx;
    enum ws_layout ws_layouts[NUM_WORKSPACES];
    unsigned urgent_mask;
    bool scratch_visible;
    bool resize_mode;
    float master_ratio;
    int nmaster;
    int64_t last_motion_cfg_ms;

    struct wlr_cursor *cursor;
    struct wlr_xcursor_manager *cursor_mgr;
    struct wl_listener cursor_motion;
    struct wl_listener cursor_motion_absolute;
    struct wl_listener cursor_button;
    struct wl_listener cursor_axis;
    struct wl_listener cursor_frame;

    struct wlr_seat *seat;
    struct wl_listener new_input;
    struct wl_listener request_cursor;
    struct wl_listener pointer_focus_change;
    struct wl_listener request_set_selection;
    struct wl_listener request_set_primary_selection;
    struct wl_list keyboards;

    enum cursor_mode cursor_mode;
    struct cruor_view *grabbed_view;
    double grab_x, grab_y;
    struct wlr_box grab_geobox;
    uint32_t resize_edges;

    struct wlr_output_layout *output_layout;
    struct wl_list outputs;
    struct wl_listener new_output;

    struct cruor_theme theme;
    struct cruor_config config;
    struct cruor_rgba col_bg;
    struct cruor_rgba col_active;
    struct cruor_rgba col_inactive;

    int ipc_fd;
    char ipc_path[108];
    struct wl_event_source *ipc_listen_src;
    int ipc_clients[MAX_IPC_CLIENTS];
    struct wl_event_source *ipc_client_srcs[MAX_IPC_CLIENTS];
    char ipc_bufs[MAX_IPC_CLIENTS][IPC_BUF_CAP];
    size_t ipc_lens[MAX_IPC_CLIENTS];

    struct wl_event_source *sig_hup;
    struct wl_event_source *sig_term;
};

static void arrange_workspace(struct cruor_server *server);
static void arrange_output(struct cruor_output *output);
static void focus_view(struct cruor_view *view);
static void broadcast_ipc(struct cruor_server *server);
static void send_ipc_line(int fd, const char *line);
static void update_output_manager_config(struct cruor_server *server);

static int64_t now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static const char *layout_name(enum ws_layout l) {
    switch (l) {
    case LAYOUT_MONOCLE: return "monocle";
    case LAYOUT_GRID: return "grid";
    case LAYOUT_CENTER: return "center";
    default: return "tile";
    }
}

static struct wlr_surface *view_surface(struct cruor_view *v) {
    if (!v) return NULL;
    if (!v->is_xwayland) {
        return v->xdg && v->xdg->base ? v->xdg->base->surface : NULL;
    }
#ifdef HAVE_XWAYLAND
    return v->xwl ? v->xwl->surface : NULL;
#else
    return NULL;
#endif
}

static const char *view_title(struct cruor_view *v) {
    if (!v) return "";
    if (!v->is_xwayland) {
        return (v->xdg && v->xdg->title) ? v->xdg->title : (v->xdg && v->xdg->app_id ? v->xdg->app_id : "");
    }
#ifdef HAVE_XWAYLAND
    return (v->xwl && v->xwl->title) ? v->xwl->title : (v->xwl && v->xwl->class ? v->xwl->class : "");
#else
    return "";
#endif
}

static const char *view_app_id(struct cruor_view *v) {
    if (!v) return "";
    if (!v->is_xwayland) {
        return (v->xdg && v->xdg->app_id) ? v->xdg->app_id : "";
    }
#ifdef HAVE_XWAYLAND
    return (v->xwl && v->xwl->class) ? v->xwl->class : "";
#else
    return "";
#endif
}

static void view_set_activated(struct cruor_view *v, bool act) {
    if (!v) return;
    if (!v->is_xwayland) {
        if (v->xdg) wlr_xdg_toplevel_set_activated(v->xdg, act);
    } else {
#ifdef HAVE_XWAYLAND
        if (v->xwl) wlr_xwayland_surface_activate(v->xwl, act);
#endif
    }
}

static bool view_visible_on_ws(const struct cruor_view *v, int ws, bool scratch_vis) {
    if (!v->mapped || v->override_redirect) return false;
    if (v->scratchpad) return scratch_vis;
    if (v->sticky) return true;
    return v->workspace == ws;
}

static struct cruor_output *active_output(struct cruor_server *server) {
    if (wl_list_empty(&server->outputs)) return NULL;
    struct cruor_output *out;
    int idx = 0;
    wl_list_for_each(out, &server->outputs, link) {
        if (idx == server->active_output_idx) return out;
        idx++;
    }
    server->active_output_idx = 0;
    wl_list_for_each(out, &server->outputs, link) {
        return out;
    }
    return NULL;
}

static int count_tiled_on_ws(struct cruor_server *server) {
    int n = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (view_visible_on_ws(v, server->current_ws, server->scratch_visible) && !v->floating && !v->fullscreen) {
            n++;
        }
    }
    return n;
}

static void update_view_borders(struct cruor_view *v) {
    if (!v || !v->tree || v->override_redirect) return;
    bool single_tiled = (!v->floating && count_tiled_on_ws(v->server) == 1);
    int bw = (v->fullscreen || v->no_border || (v->server->config.smart_borders && single_tiled))
        ? 0 : v->server->theme.border_width;
    int w = v->geom.width;
    int h = v->geom.height;
    if (w < 2 * bw + 1) w = 2 * bw + 1;
    if (h < 2 * bw + 1) h = 2 * bw + 1;

    bool active = (v == v->server->focused_view);
    const float *col = active ? (const float *)&v->server->col_active : (const float *)&v->server->col_inactive;

    for (int i = 0; i < 4; i++) {
        wlr_scene_node_set_enabled(&v->border[i]->node, bw > 0);
        wlr_scene_rect_set_color(v->border[i], col);
        /* Keep borders above client surface so oversized floating buffers cannot clip them */
        wlr_scene_node_raise_to_top(&v->border[i]->node);
    }
    if (bw > 0) {
        wlr_scene_node_set_position(&v->border[0]->node, 0, 0);
        wlr_scene_rect_set_size(v->border[0], w, bw);

        wlr_scene_node_set_position(&v->border[1]->node, 0, h - bw);
        wlr_scene_rect_set_size(v->border[1], w, bw);

        wlr_scene_node_set_position(&v->border[2]->node, 0, bw);
        wlr_scene_rect_set_size(v->border[2], bw, h - 2 * bw);

        wlr_scene_node_set_position(&v->border[3]->node, w - bw, bw);
        wlr_scene_rect_set_size(v->border[3], bw, h - 2 * bw);
    }
    if (v->content) {
        wlr_scene_node_set_position(&v->content->node, bw, bw);
    }
}

static void view_configure_geom(struct cruor_view *v, int x, int y, int w, int h) {
    if (!v || !v->tree) return;
    bool single_tiled = (!v->floating && count_tiled_on_ws(v->server) == 1);
    int bw = (v->fullscreen || v->override_redirect || v->no_border || (v->server->config.smart_borders && single_tiled))
        ? 0 : v->server->theme.border_width;
    if (w < 2 * bw + 16) w = 2 * bw + 16;
    if (h < 2 * bw + 16) h = 2 * bw + 16;

    v->geom.x = x;
    v->geom.y = y;
    v->geom.width = w;
    v->geom.height = h;

    wlr_scene_node_set_position(&v->tree->node, x, y);
    update_view_borders(v);

    int cw = w - 2 * bw;
    int ch = h - 2 * bw;
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;

    if (v->content) {
        struct wlr_box clip = {0, 0, cw, ch};
        wlr_scene_subsurface_tree_set_clip(&v->content->node, &clip);
    }

    if (!v->is_xwayland) {
        if (v->xdg) {
            wlr_xdg_toplevel_set_tiled(v->xdg,
                (v->floating || v->fullscreen) ? WLR_EDGE_NONE
                    : (WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT));
            wlr_xdg_toplevel_set_fullscreen(v->xdg, v->fullscreen);
            if (v->xdg->base->initialized) {
                wlr_xdg_toplevel_set_size(v->xdg, cw, ch);
            }
        }
    } else {
#ifdef HAVE_XWAYLAND
        if (v->xwl) {
            wlr_xwayland_surface_set_fullscreen(v->xwl, v->fullscreen);
            wlr_xwayland_surface_configure(v->xwl, x + bw, y + bw, (uint16_t)cw, (uint16_t)ch);
        }
#endif
    }
}

static void spawn_cmd(struct cruor_server *server, const char *cmd) {
    (void)server;
    if (!cmd || !*cmd) return;
    /* Double-fork so spawned processes are reparented to init without reaping Xwayland */
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        pid_t grand = fork();
        if (grand == 0) {
            execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        waitpid(pid, NULL, 0);
    }
}

static void active_kb_layout_short(struct cruor_server *server, char *out, size_t cap) {
    snprintf(out, cap, "US");
    struct cruor_keyboard *kb;
    wl_list_for_each(kb, &server->keyboards, link) {
        struct xkb_state *st = kb->wlr_keyboard->xkb_state;
        struct xkb_keymap *km = st ? xkb_state_get_keymap(st) : NULL;
        if (!km) continue;
        xkb_layout_index_t idx = xkb_state_serialize_layout(st, XKB_STATE_LAYOUT_EFFECTIVE);
        const char *name = xkb_keymap_layout_get_name(km, idx);
        if (!name || !*name) continue;
        if (strstr(name, "Russian") || strstr(name, "russian")) snprintf(out, cap, "RU");
        else if (strstr(name, "German")) snprintf(out, cap, "DE");
        else if (strstr(name, "French")) snprintf(out, cap, "FR");
        else if (strstr(name, "English") || strstr(name, "US")) snprintf(out, cap, "US");
        else {
            size_t i = 0;
            for (; name[i] && i < 2 && i < cap - 1; i++) {
                char ch = name[i];
                out[i] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
            }
            out[i] = '\0';
        }
        return;
    }
}

static void cycle_kb_layout(struct cruor_server *server) {
    struct cruor_keyboard *kb;
    wl_list_for_each(kb, &server->keyboards, link) {
        struct xkb_state *st = kb->wlr_keyboard->xkb_state;
        struct xkb_keymap *km = st ? xkb_state_get_keymap(st) : NULL;
        if (!km) continue;
        xkb_layout_index_t count = xkb_keymap_num_layouts(km);
        if (count <= 1) continue;
        xkb_layout_index_t cur = xkb_state_serialize_layout(st, XKB_STATE_LAYOUT_EFFECTIVE);
        xkb_layout_index_t next = (cur + 1) % count;
        wlr_keyboard_notify_modifiers(
            kb->wlr_keyboard,
            kb->wlr_keyboard->modifiers.depressed,
            kb->wlr_keyboard->modifiers.latched,
            kb->wlr_keyboard->modifiers.locked,
            next);
    }
    broadcast_ipc(server);
}

static void apply_keyboard_keymap(struct cruor_server *server, struct wlr_keyboard *wlr_kb) {
    struct xkb_rule_names rules = {0};
    if (server->config.kb_layout[0]) rules.layout = server->config.kb_layout;
    if (server->config.kb_options[0]) rules.options = server->config.kb_options;
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *keymap = xkb_keymap_new_from_names(ctx, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap) keymap = xkb_keymap_new_from_names(ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (keymap) {
        wlr_keyboard_set_keymap(wlr_kb, keymap);
        xkb_keymap_unref(keymap);
    }
    xkb_context_unref(ctx);
    wlr_keyboard_set_repeat_info(wlr_kb, server->config.repeat_rate, server->config.repeat_delay);
}

static void reload_theme(struct cruor_server *server) {
    cruor_theme_load(&server->theme);
    cruor_config_load(&server->config);
    server->master_ratio = server->config.master_ratio;
    server->nmaster = server->config.nmaster;
    server->col_bg = cruor_parse_hex(server->theme.bg_hex, 1.0f);
    server->col_active = cruor_parse_hex(server->theme.border_active_hex, 1.0f);
    server->col_inactive = cruor_parse_hex(server->theme.border_inactive_hex, 1.0f);

    struct cruor_keyboard *kb;
    wl_list_for_each(kb, &server->keyboards, link) {
        apply_keyboard_keymap(server, kb->wlr_keyboard);
    }

    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (out->bg_rect) {
            wlr_scene_rect_set_color(out->bg_rect, (const float *)&server->col_bg);
        }
    }

    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        update_view_borders(v);
    }
    arrange_workspace(server);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] >= 0) send_ipc_line(server->ipc_clients[i], "RELOAD\n");
    }
    broadcast_ipc(server);
}

static void send_ipc_line(int fd, const char *line) {
    if (fd < 0) return;
    size_t len = strlen(line);
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, line + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

static void broadcast_ipc_raw(struct cruor_server *server, const char *line) {
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] >= 0) send_ipc_line(server->ipc_clients[i], line);
    }
}

static void broadcast_ipc(struct cruor_server *server) {
    unsigned occ = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->mapped && !v->override_redirect && !v->scratchpad && v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
            occ |= (1u << v->workspace);
        }
    }
    const char *mode = "TILE";
    const char *title = "";
    if (server->resize_mode) {
        mode = "RESIZE";
    } else if (server->focused_view && server->focused_view->mapped) {
        mode = server->focused_view->floating ? "FLOAT" : (server->focused_view->fullscreen ? "FULL" : "TILE");
    }
    if (server->focused_view && server->focused_view->mapped) {
        title = view_title(server->focused_view);
    }
    char sanitized[160];
    size_t si = 0;
    for (size_t i = 0; title[i] && si < sizeof(sanitized) - 1; i++) {
        unsigned char c = (unsigned char)title[i];
        sanitized[si++] = (c < 0x20) ? ' ' : (char)c;
    }
    sanitized[si] = '\0';

    char kb_short[16];
    active_kb_layout_short(server, kb_short, sizeof(kb_short));

    char buf[320];
    snprintf(buf, sizeof(buf), "STATE %d %u %u %s %s %s %s %s\n",
             server->current_ws + 1, occ, server->urgent_mask, mode,
             server->theme.name, kb_short, layout_name(server->ws_layouts[server->current_ws]), sanitized);
    broadcast_ipc_raw(server, buf);
}

static void focus_next_on_ws(struct cruor_server *server, int dir) {
    struct cruor_view *candidates[128];
    int count = 0;
    int cur_idx = -1;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (view_visible_on_ws(v, server->current_ws, server->scratch_visible)) {
            if (count < 128) {
                if (v == server->focused_view) cur_idx = count;
                candidates[count++] = v;
            }
        }
    }
    if (count == 0) {
        server->focused_view = NULL;
        wlr_seat_keyboard_clear_focus(server->seat);
        broadcast_ipc(server);
        return;
    }
    int next = 0;
    if (cur_idx >= 0) next = (cur_idx + dir + count) % count;
    focus_view(candidates[next]);
}

static struct cruor_view *mru_candidate(struct cruor_server *server, struct cruor_view *exclude) {
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v == exclude) continue;
        if (view_visible_on_ws(v, server->current_ws, server->scratch_visible)) return v;
    }
    return NULL;
}

static void focus_view(struct cruor_view *view) {
    if (!view) return;
    struct cruor_server *server = view->server;
    if (server->locked) return;
    struct wlr_surface *surface = view_surface(view);
    if (!surface || !view->mapped) return;

    struct cruor_view *prev = server->focused_view;
    if (prev && prev != view) {
        view_set_activated(prev, false);
    }
    server->focused_view = view;
    if (view->workspace >= 0 && view->workspace < NUM_WORKSPACES) {
        server->urgent_mask &= ~(1u << view->workspace);
    }
    update_view_borders(prev);
    update_view_borders(view);
    view_set_activated(view, true);

    if (view->floating || view->override_redirect || view->scratchpad) {
        wlr_scene_node_raise_to_top(&view->tree->node);
    }

    struct cruor_layer *l;
    wl_list_for_each(l, &server->layers, link) {
        if (l->mapped && l->layer_surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE) {
            broadcast_ipc(server);
            return;
        }
    }

    struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
    if (kb) {
        wlr_seat_keyboard_notify_enter(server->seat, surface, kb->keycodes, kb->num_keycodes, &kb->modifiers);
    }
    broadcast_ipc(server);
}

static void apply_window_rules(struct cruor_view *v) {
    if (v->rules_applied || v->override_redirect) return;
    v->rules_applied = true;
    const char *app = view_app_id(v);
    const char *ttl = view_title(v);
    for (int i = 0; i < v->server->config.n_rules; i++) {
        const struct cruor_window_rule *r = &v->server->config.rules[i];
        if ((app && *app && strstr(app, r->match)) || (ttl && *ttl && strstr(ttl, r->match))) {
            if (r->set_float) v->floating = true;
            if (r->set_tile) v->floating = false;
            if (r->set_fullscreen) v->fullscreen = true;
            if (r->set_sticky) v->sticky = true;
            if (r->set_no_border) v->no_border = true;
            if (r->ws_idx >= 0 && r->ws_idx < NUM_WORKSPACES) {
                v->workspace = r->ws_idx;
                if (!v->floating) wlr_scene_node_reparent(&v->tree->node, v->server->ws_trees[v->workspace]);
            }
            if (r->set_center && v->floating) {
                struct cruor_output *out = active_output(v->server);
                if (out) {
                    int w = v->float_geom.width > 120 ? v->float_geom.width : 720;
                    int h = v->float_geom.height > 80 ? v->float_geom.height : 480;
                    v->float_geom = (struct wlr_box){
                        out->usable_area.x + (out->usable_area.width - w) / 2,
                        out->usable_area.y + (out->usable_area.height - h) / 2,
                        w, h,
                    };
                }
            }
            if (v->floating) {
                wlr_scene_node_reparent(&v->tree->node, v->server->float_tree);
                wlr_scene_node_set_enabled(&v->tree->node, v->sticky || v->workspace == v->server->current_ws);
            }
        }
    }
}

static void sync_float_visibility(struct cruor_server *server) {
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->mapped || v->override_redirect) continue;
        if (v->floating || v->sticky || v->scratchpad) {
            wlr_scene_node_set_enabled(&v->tree->node,
                view_visible_on_ws(v, server->current_ws, server->scratch_visible));
        }
    }
}

static void switch_workspace(struct cruor_server *server, int ws) {
    if (ws < 0 || ws >= NUM_WORKSPACES || ws == server->current_ws) return;
    server->current_ws = ws;
    server->urgent_mask &= ~(1u << ws);
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        wlr_scene_node_set_enabled(&server->ws_trees[i]->node, i == ws);
    }
    sync_float_visibility(server);

    server->focused_view = NULL;
    struct cruor_view *match = mru_candidate(server, NULL);
    arrange_workspace(server);
    if (match) {
        focus_view(match);
    } else {
        wlr_seat_keyboard_clear_focus(server->seat);
        broadcast_ipc(server);
    }
}

static void move_focused_to_ws(struct cruor_server *server, int ws) {
    if (ws < 0 || ws >= NUM_WORKSPACES) return;
    struct cruor_view *v = server->focused_view;
    if (!v || v->override_redirect || v->scratchpad || v->workspace == ws) return;

    v->workspace = ws;
    if (!v->floating && !v->sticky) {
        wlr_scene_node_reparent(&v->tree->node, server->ws_trees[ws]);
    } else {
        sync_float_visibility(server);
    }

    server->focused_view = NULL;
    struct cruor_view *fallback = mru_candidate(server, NULL);
    arrange_workspace(server);
    if (fallback) {
        focus_view(fallback);
    } else {
        wlr_seat_keyboard_clear_focus(server->seat);
        broadcast_ipc(server);
    }
}

static void arrange_workspace(struct cruor_server *server) {
    struct cruor_output *out = active_output(server);
    if (!out) return;

    int ow, oh;
    wlr_output_effective_resolution(out->wlr_output, &ow, &oh);
    struct wlr_box ob = {0};
    wlr_output_layout_get_box(out->server->output_layout, out->wlr_output, &ob);
    struct wlr_box area = out->usable_area;
    if (area.width <= 0 || area.height <= 0) area = ob;

    sync_float_visibility(server);

    struct cruor_view *tiled[64];
    int n_tiled = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!view_visible_on_ws(v, server->current_ws, server->scratch_visible)) continue;
        if (v->fullscreen) {
            view_configure_geom(v, ob.x, ob.y, ow, oh);
            wlr_scene_node_raise_to_top(&v->tree->node);
            continue;
        }
        if (v->floating) {
            view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
            continue;
        }
        if (n_tiled < 64) tiled[n_tiled++] = v;
    }

    if (n_tiled == 0) return;

    int gap = (server->config.smart_gaps && n_tiled == 1) ? 0 : server->theme.gap;
    int ux = area.x + gap;
    int uy = area.y + gap;
    int uw = area.width - 2 * gap;
    int uh = area.height - 2 * gap;
    if (uw < 64) uw = 64;
    if (uh < 64) uh = 64;

    enum ws_layout lay = server->ws_layouts[server->current_ws];
    if (n_tiled == 1 || lay == LAYOUT_MONOCLE) {
        for (int i = 0; i < n_tiled; i++) {
            view_configure_geom(tiled[i], ux, uy, uw, uh);
            if (tiled[i] == server->focused_view) wlr_scene_node_raise_to_top(&tiled[i]->tree->node);
        }
        return;
    }

    if (lay == LAYOUT_GRID) {
        int cols = 1;
        while (cols * cols < n_tiled) cols++;
        int rows = (n_tiled + cols - 1) / cols;
        int cell_w = (uw - gap * (cols - 1)) / cols;
        int cell_h = (uh - gap * (rows - 1)) / rows;
        for (int i = 0; i < n_tiled; i++) {
            int r = i / cols;
            int c = i % cols;
            int x = ux + c * (cell_w + gap);
            int y = uy + r * (cell_h + gap);
            int w = (c == cols - 1) ? (ux + uw - x) : cell_w;
            int h = (r == rows - 1) ? (uy + uh - y) : cell_h;
            view_configure_geom(tiled[i], x, y, w, h);
        }
        return;
    }

    if (lay == LAYOUT_CENTER && n_tiled >= 3) {
        int cw = (int)((float)(uw - 2 * gap) * server->master_ratio);
        int side_w = (uw - 2 * gap - cw) / 2;
        int cx = ux + side_w + gap;
        view_configure_geom(tiled[0], cx, uy, cw, uh);
        int rem = n_tiled - 1;
        int left_n = rem / 2;
        int right_n = rem - left_n;
        int ly = uy;
        for (int i = 0; i < left_n; i++) {
            int h = (i == left_n - 1) ? (uy + uh - ly) : ((uh - gap * (left_n - 1)) / left_n);
            view_configure_geom(tiled[1 + i], ux, ly, side_w, h);
            ly += h + gap;
        }
        int ry = uy;
        int rx = cx + cw + gap;
        for (int i = 0; i < right_n; i++) {
            int h = (i == right_n - 1) ? (uy + uh - ry) : ((uh - gap * (right_n - 1)) / right_n);
            view_configure_geom(tiled[1 + left_n + i], rx, ry, ux + uw - rx, h);
            ry += h + gap;
        }
        return;
    }

    int nmaster = server->nmaster < n_tiled ? server->nmaster : n_tiled;
    if (nmaster == n_tiled) {
        int y = uy;
        int each = (uh - gap * (n_tiled - 1)) / n_tiled;
        for (int i = 0; i < n_tiled; i++) {
            int h = (i == n_tiled - 1) ? (uy + uh - y) : each;
            view_configure_geom(tiled[i], ux, y, uw, h);
            y += h + gap;
        }
        return;
    }

    int master_w = (int)((float)(uw - gap) * server->master_ratio);
    int my = uy;
    int mh_each = (uh - gap * (nmaster - 1)) / nmaster;
    for (int i = 0; i < nmaster; i++) {
        int h = (i == nmaster - 1) ? (uy + uh - my) : mh_each;
        view_configure_geom(tiled[i], ux, my, master_w, h);
        my += h + gap;
    }

    int stack_x = ux + master_w + gap;
    int stack_w = uw - master_w - gap;
    int n_stack = n_tiled - nmaster;
    int each_h = (uh - gap * (n_stack - 1)) / n_stack;
    int y = uy;
    for (int i = 0; i < n_stack; i++) {
        int h = (i == n_stack - 1) ? (uy + uh - y) : each_h;
        view_configure_geom(tiled[nmaster + i], stack_x, y, stack_w, h);
        y += h + gap;
    }
}

static void arrange_output(struct cruor_output *out) {
    struct wlr_box full = {0};
    wlr_output_layout_get_box(out->server->output_layout, out->wlr_output, &full);
    struct wlr_box usable = full;

    if (out->bg_rect) {
        wlr_scene_node_set_position(&out->bg_rect->node, full.x, full.y);
        wlr_scene_rect_set_size(out->bg_rect, full.width, full.height);
    }

    static const enum zwlr_layer_shell_v1_layer order[4] = {
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
    };
    struct cruor_server *server = out->server;
    for (int pass = 0; pass < 2; pass++) {
        for (int li = 0; li < 4; li++) {
            struct cruor_layer *l;
            wl_list_for_each(l, &server->layers, link) {
                if (l->layer_surface->output != out->wlr_output) continue;
                if (!l->layer_surface->initialized) continue;
                if (l->layer_surface->current.layer != order[li]) continue;
                bool excl = (l->layer_surface->current.exclusive_zone > 0);
                if ((pass == 0 && excl) || (pass == 1 && !excl)) {
                    wlr_scene_layer_surface_v1_configure(l->scene_layer, &full, &usable);
                }
            }
        }
    }
    out->usable_area = usable;
    arrange_workspace(server);
}

static struct wlr_scene_tree *layer_parent(struct cruor_server *server, enum zwlr_layer_shell_v1_layer layer) {
    switch (layer) {
    case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND: return server->layer_bg;
    case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM: return server->layer_bottom;
    case ZWLR_LAYER_SHELL_V1_LAYER_TOP: return server->layer_top;
    case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY: return server->layer_overlay;
    default: return server->layer_top;
    }
}

static void toggle_view_floating(struct cruor_view *v) {
    if (!v || v->override_redirect || v->fullscreen) return;
    v->floating = !v->floating;
    if (v->floating) {
        if (v->float_geom.width < 120 || v->float_geom.height < 80) {
            v->float_geom = (struct wlr_box){v->geom.x + 24, v->geom.y + 24,
                v->geom.width > 200 ? v->geom.width * 3 / 4 : 640,
                v->geom.height > 160 ? v->geom.height * 3 / 4 : 420};
        }
        wlr_scene_node_reparent(&v->tree->node, v->server->float_tree);
        wlr_scene_node_raise_to_top(&v->tree->node);
    } else if (!v->sticky && !v->scratchpad) {
        wlr_scene_node_reparent(&v->tree->node, v->server->ws_trees[v->workspace]);
    }
    arrange_workspace(v->server);
    broadcast_ipc(v->server);
}

static void toggle_scratchpad(struct cruor_server *server) {
    struct cruor_view *scratch = NULL;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->scratchpad && v->mapped) { scratch = v; break; }
    }
    if (scratch) {
        server->scratch_visible = !server->scratch_visible;
        sync_float_visibility(server);
        if (server->scratch_visible) {
            wlr_scene_node_raise_to_top(&scratch->tree->node);
            focus_view(scratch);
        } else if (server->focused_view == scratch) {
            server->focused_view = NULL;
            struct cruor_view *fb = mru_candidate(server, scratch);
            if (fb) focus_view(fb);
            else broadcast_ipc(server);
        }
        return;
    }
    if (server->focused_view && !server->focused_view->override_redirect) {
        struct cruor_view *fv = server->focused_view;
        fv->scratchpad = true;
        fv->floating = true;
        wlr_scene_node_reparent(&fv->tree->node, server->float_tree);
        struct cruor_output *out = active_output(server);
        if (out) {
            int w = out->usable_area.width * 3 / 5;
            int h = out->usable_area.height * 3 / 5;
            fv->float_geom = (struct wlr_box){
                out->usable_area.x + (out->usable_area.width - w) / 2,
                out->usable_area.y + (out->usable_area.height - h) / 2,
                w, h,
            };
        }
        server->scratch_visible = false;
        sync_float_visibility(server);
        server->focused_view = NULL;
        arrange_workspace(server);
        struct cruor_view *fb = mru_candidate(server, fv);
        if (fb) focus_view(fb);
        else broadcast_ipc(server);
    }
}

static void focus_next_output(struct cruor_server *server) {
    int count = wl_list_length(&server->outputs);
    if (count <= 1) return;
    server->active_output_idx = (server->active_output_idx + 1) % count;
    struct cruor_output *out = active_output(server);
    if (out) {
        struct wlr_box ob = {0};
        wlr_output_layout_get_box(server->output_layout, out->wlr_output, &ob);
        wlr_cursor_warp(server->cursor, NULL, ob.x + ob.width * 0.5, ob.y + ob.height * 0.5);
    }
    arrange_workspace(server);
    broadcast_ipc(server);
}

static void close_focused_view(struct cruor_server *server) {
    struct cruor_view *v = server->focused_view;
    if (!v) return;
    if (!v->is_xwayland) {
        wlr_xdg_toplevel_send_close(v->xdg);
    } else {
#ifdef HAVE_XWAYLAND
        wlr_xwayland_surface_close(v->xwl);
#endif
    }
}

static bool run_action(struct cruor_server *server, const struct cruor_keybind *b) {
    switch (b->act) {
    case CRUOR_ACT_EXEC:
        spawn_cmd(server, b->cmd);
        return true;
    case CRUOR_ACT_CLOSE:
        close_focused_view(server);
        return true;
    case CRUOR_ACT_RELOAD:
        reload_theme(server);
        return true;
    case CRUOR_ACT_EXIT:
        wl_display_terminate(server->wl_display);
        return true;
    case CRUOR_ACT_TOGGLE_FLOAT:
        toggle_view_floating(server->focused_view);
        return true;
    case CRUOR_ACT_FULLSCREEN:
        if (server->focused_view) {
            server->focused_view->fullscreen = !server->focused_view->fullscreen;
            arrange_workspace(server);
            broadcast_ipc(server);
        }
        return true;
    case CRUOR_ACT_FOCUS_NEXT:
        focus_next_on_ws(server, 1);
        return true;
    case CRUOR_ACT_FOCUS_PREV:
        focus_next_on_ws(server, -1);
        return true;
    case CRUOR_ACT_MASTER_PROMOTE:
        if (server->focused_view && !server->focused_view->floating) {
            wl_list_remove(&server->focused_view->link);
            wl_list_insert(&server->views, &server->focused_view->link);
            arrange_workspace(server);
        }
        return true;
    case CRUOR_ACT_MASTER_GROW:
        server->master_ratio += 0.05f;
        if (server->master_ratio > 0.85f) server->master_ratio = 0.85f;
        arrange_workspace(server);
        return true;
    case CRUOR_ACT_MASTER_SHRINK:
        server->master_ratio -= 0.05f;
        if (server->master_ratio < 0.25f) server->master_ratio = 0.25f;
        arrange_workspace(server);
        return true;
    case CRUOR_ACT_NMASTER_INC:
        if (server->nmaster < 4) server->nmaster++;
        arrange_workspace(server);
        return true;
    case CRUOR_ACT_NMASTER_DEC:
        if (server->nmaster > 1) server->nmaster--;
        arrange_workspace(server);
        return true;
    case CRUOR_ACT_LAYOUT_CYCLE:
        server->ws_layouts[server->current_ws] = (enum ws_layout)((server->ws_layouts[server->current_ws] + 1) % LAYOUT_COUNT);
        arrange_workspace(server);
        broadcast_ipc(server);
        return true;
    case CRUOR_ACT_SCRATCHPAD:
        toggle_scratchpad(server);
        return true;
    case CRUOR_ACT_STICKY:
        if (server->focused_view && !server->focused_view->override_redirect) {
            server->focused_view->sticky = !server->focused_view->sticky;
            if (server->focused_view->sticky) {
                wlr_scene_node_reparent(&server->focused_view->tree->node, server->float_tree);
            } else if (!server->focused_view->floating) {
                wlr_scene_node_reparent(&server->focused_view->tree->node, server->ws_trees[server->focused_view->workspace]);
            }
            broadcast_ipc(server);
        }
        return true;
    case CRUOR_ACT_RESIZE_MODE:
        server->resize_mode = !server->resize_mode;
        broadcast_ipc(server);
        return true;
    case CRUOR_ACT_OUTPUT_FOCUS_NEXT:
    case CRUOR_ACT_OUTPUT_MOVE_NEXT:
        focus_next_output(server);
        return true;
    case CRUOR_ACT_KB_NEXT:
        cycle_kb_layout(server);
        return true;
    case CRUOR_ACT_WS:
        switch_workspace(server, b->ws_idx);
        return true;
    case CRUOR_ACT_MOVE_WS:
        move_focused_to_ws(server, b->ws_idx);
        return true;
    case CRUOR_ACT_THEME_NEXT:
        spawn_cmd(server, "cruor-theme next");
        return true;
    default:
        return false;
    }
}

static void resize_focused_by(struct cruor_server *server, int dw, int dh) {
    struct cruor_view *v = server->focused_view;
    if (!v || v->fullscreen || v->override_redirect) return;
    if (v->floating) {
        v->float_geom.width += dw;
        v->float_geom.height += dh;
        if (v->float_geom.width < 160) v->float_geom.width = 160;
        if (v->float_geom.height < 120) v->float_geom.height = 120;
        view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
    } else if (dw != 0) {
        server->master_ratio += (dw > 0) ? 0.03f : -0.03f;
        if (server->master_ratio < 0.25f) server->master_ratio = 0.25f;
        if (server->master_ratio > 0.85f) server->master_ratio = 0.85f;
        arrange_workspace(server);
    }
}

static void keyboard_handle_modifiers(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_keyboard *kb = wl_container_of(listener, kb, modifiers);
    wlr_seat_set_keyboard(kb->server->seat, kb->wlr_keyboard);
    wlr_seat_keyboard_notify_modifiers(kb->server->seat, &kb->wlr_keyboard->modifiers);
    broadcast_ipc(kb->server);
}

static void keyboard_handle_key(struct wl_listener *listener, void *data) {
    struct cruor_keyboard *kb = wl_container_of(listener, kb, key);
    struct cruor_server *server = kb->server;
    struct wlr_keyboard_key_event *ev = data;

    if (server->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
    }

    uint32_t keycode = ev->keycode + 8;
    struct xkb_state *xkb_st = kb->wlr_keyboard->xkb_state;
    const xkb_keysym_t *syms = NULL;
    int nsyms = xkb_state_key_get_syms(xkb_st, keycode, &syms);

    const xkb_keysym_t *base_syms = NULL;
    const xkb_keysym_t *l0_syms = NULL;
    int nbase = 0;
    int nl0 = 0;
    struct xkb_keymap *km = xkb_state_get_keymap(xkb_st);
    if (km) {
        xkb_layout_index_t layout = xkb_state_key_get_layout(xkb_st, keycode);
        nbase = xkb_keymap_key_get_syms_by_level(km, keycode, layout, 0, &base_syms);
        nl0 = xkb_keymap_key_get_syms_by_level(km, keycode, 0, 0, &l0_syms);
    }

    bool handled = false;
    if (!server->locked && ev->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (server->resize_mode) {
            for (int i = 0; i < nsyms; i++) {
                xkb_keysym_t s = xkb_keysym_to_lower(syms[i]);
                if (s == XKB_KEY_Escape || s == XKB_KEY_Return) {
                    server->resize_mode = false;
                    broadcast_ipc(server);
                    handled = true;
                    break;
                } else if (s == XKB_KEY_h) { resize_focused_by(server, -32, 0); handled = true; break; }
                else if (s == XKB_KEY_l) { resize_focused_by(server, 32, 0); handled = true; break; }
                else if (s == XKB_KEY_k) { resize_focused_by(server, 0, -24); handled = true; break; }
                else if (s == XKB_KEY_j) { resize_focused_by(server, 0, 24); handled = true; break; }
            }
        }
        if (!handled) {
            uint32_t mods = wlr_keyboard_get_modifiers(kb->wlr_keyboard);
            const struct cruor_keybind *b = cruor_config_match_bind(
                &server->config, mods, syms, nsyms, base_syms, nbase, l0_syms, nl0);
            if (b) handled = run_action(server, b);
        }
    }
    if (!handled) {
        wlr_seat_set_keyboard(server->seat, kb->wlr_keyboard);
        wlr_seat_keyboard_notify_key(server->seat, ev->time_msec, ev->keycode, ev->state);
    }
}

static void keyboard_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_keyboard *kb = wl_container_of(listener, kb, destroy);
    wl_list_remove(&kb->modifiers.link);
    wl_list_remove(&kb->key.link);
    wl_list_remove(&kb->destroy.link);
    wl_list_remove(&kb->link);
    free(kb);
}

static void server_new_keyboard(struct cruor_server *server, struct wlr_input_device *dev) {
    struct wlr_keyboard *wlr_kb = wlr_keyboard_from_input_device(dev);
    struct cruor_keyboard *kb = calloc(1, sizeof(*kb));
    kb->server = server;
    kb->wlr_keyboard = wlr_kb;

    apply_keyboard_keymap(server, wlr_kb);

    kb->modifiers.notify = keyboard_handle_modifiers;
    wl_signal_add(&wlr_kb->events.modifiers, &kb->modifiers);
    kb->key.notify = keyboard_handle_key;
    wl_signal_add(&wlr_kb->events.key, &kb->key);
    kb->destroy.notify = keyboard_handle_destroy;
    wl_signal_add(&dev->events.destroy, &kb->destroy);

    wlr_seat_set_keyboard(server->seat, wlr_kb);
    wl_list_insert(&server->keyboards, &kb->link);
}

static void configure_pointer_device(struct cruor_server *server, struct wlr_input_device *dev) {
#ifdef HAVE_LIBINPUT
    if (wlr_input_device_is_libinput(dev)) {
        struct libinput_device *ld = wlr_libinput_get_device_handle(dev);
        if (!ld) return;
        if (libinput_device_config_tap_get_finger_count(ld) > 0) {
            libinput_device_config_tap_set_enabled(ld,
                server->config.tap_to_click ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
        }
        if (libinput_device_config_scroll_has_natural_scroll(ld)) {
            libinput_device_config_scroll_set_natural_scroll_enabled(ld, server->config.natural_scroll ? 1 : 0);
        }
        if (server->config.has_accel_speed && libinput_device_config_accel_is_available(ld)) {
            libinput_device_config_accel_set_speed(ld, server->config.accel_speed);
        }
    }
#else
    (void)server;
    (void)dev;
#endif
}

static void server_new_input(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_input);
    struct wlr_input_device *dev = data;
    if (dev->type == WLR_INPUT_DEVICE_KEYBOARD) {
        server_new_keyboard(server, dev);
    } else if (dev->type == WLR_INPUT_DEVICE_POINTER) {
        configure_pointer_device(server, dev);
        wlr_cursor_attach_input_device(server->cursor, dev);
    }
    uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
    if (!wl_list_empty(&server->keyboards)) caps |= WL_SEAT_CAPABILITY_KEYBOARD;
    wlr_seat_set_capabilities(server->seat, caps);
}

static void seat_request_cursor(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, request_cursor);
    struct wlr_seat_pointer_request_set_cursor_event *ev = data;
    if (server->seat->pointer_state.focused_client == ev->seat_client) {
        wlr_cursor_set_surface(server->cursor, ev->surface, ev->hotspot_x, ev->hotspot_y);
    }
}

static void seat_pointer_focus_change(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, pointer_focus_change);
    struct wlr_seat_pointer_focus_change_event *ev = data;
    if (ev->new_surface == NULL) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
    }
}

static void seat_request_set_selection(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, request_set_selection);
    struct wlr_seat_request_set_selection_event *ev = data;
    wlr_seat_set_selection(server->seat, ev->source, ev->serial);
}

static void seat_request_set_primary_selection(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, request_set_primary_selection);
    struct wlr_seat_request_set_primary_selection_event *ev = data;
    wlr_seat_set_primary_selection(server->seat, ev->source, ev->serial);
}

static void desktop_at(struct cruor_server *server, double lx, double ly,
                       struct cruor_view **out_view, struct cruor_layer **out_layer,
                       struct wlr_surface **out_surface, double *sx, double *sy) {
    *out_view = NULL;
    *out_layer = NULL;
    *out_surface = NULL;
    struct wlr_scene_node *node = wlr_scene_node_at(&server->scene->tree.node, lx, ly, sx, sy);
    if (!node) return;
    if (node->type == WLR_SCENE_NODE_BUFFER) {
        struct wlr_scene_buffer *buf = wlr_scene_buffer_from_node(node);
        struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(buf);
        if (ss) *out_surface = ss->surface;
    }
    struct wlr_scene_tree *tree = node->parent;
    while (tree) {
        if (tree->node.data) {
            struct node_tag *tag = tree->node.data;
            if (tag->type == NODE_VIEW) {
                *out_view = tag->ptr;
                return;
            } else if (tag->type == NODE_LAYER) {
                *out_layer = tag->ptr;
                return;
            }
        }
        tree = tree->node.parent;
    }
}

static void reset_cursor_mode(struct cruor_server *server) {
    server->cursor_mode = CURSOR_PASSTHROUGH;
    server->grabbed_view = NULL;
}

static void snap_to_edges(struct cruor_server *server, int *nx, int *ny, int w, int h) {
    struct cruor_output *out = active_output(server);
    if (!out) return;
    const int thr = 12;
    struct wlr_box a = out->usable_area;
    if (abs(*nx - a.x) < thr) *nx = a.x;
    if (abs(*ny - a.y) < thr) *ny = a.y;
    if (abs((*nx + w) - (a.x + a.width)) < thr) *nx = a.x + a.width - w;
    if (abs((*ny + h) - (a.y + a.height)) < thr) *ny = a.y + a.height - h;
}

static void process_cursor_motion(struct cruor_server *server, uint32_t time_msec) {
    if (server->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
    }
    if (server->cursor_mode == CURSOR_MOVE && server->grabbed_view) {
        struct cruor_view *v = server->grabbed_view;
        if (!v->floating) toggle_view_floating(v);
        int nx = (int)(server->cursor->x - server->grab_x);
        int ny = (int)(server->cursor->y - server->grab_y);
        snap_to_edges(server, &nx, &ny, v->float_geom.width, v->float_geom.height);
        v->float_geom.x = nx;
        v->float_geom.y = ny;
        int64_t now_ms = now_mono_ms();
        if (now_ms - server->last_motion_cfg_ms >= 16) {
            server->last_motion_cfg_ms = now_ms;
            view_configure_geom(v, nx, ny, v->float_geom.width, v->float_geom.height);
        } else {
            v->geom.x = nx;
            v->geom.y = ny;
            wlr_scene_node_set_position(&v->tree->node, nx, ny);
        }
        return;
    }
    if (server->cursor_mode == CURSOR_RESIZE && server->grabbed_view) {
        struct cruor_view *v = server->grabbed_view;
        if (!v->floating) toggle_view_floating(v);
        double dx = server->cursor->x - server->grab_x;
        double dy = server->cursor->y - server->grab_y;
        struct wlr_box nb = server->grab_geobox;
        if (server->resize_edges & WLR_EDGE_TOP) {
            int max_y = nb.y + nb.height - 120;
            nb.y += (int)dy;
            nb.height -= (int)dy;
            if (nb.y > max_y) { nb.y = max_y; nb.height = 120; }
        }
        if (server->resize_edges & WLR_EDGE_BOTTOM) {
            nb.height += (int)dy;
            if (nb.height < 120) nb.height = 120;
        }
        if (server->resize_edges & WLR_EDGE_LEFT) {
            int max_x = nb.x + nb.width - 160;
            nb.x += (int)dx;
            nb.width -= (int)dx;
            if (nb.x > max_x) { nb.x = max_x; nb.width = 160; }
        }
        if (server->resize_edges & WLR_EDGE_RIGHT) {
            nb.width += (int)dx;
            if (nb.width < 160) nb.width = 160;
        }
        v->float_geom = nb;
        int64_t now_ms = now_mono_ms();
        if (now_ms - server->last_motion_cfg_ms >= 16) {
            server->last_motion_cfg_ms = now_ms;
            view_configure_geom(v, nb.x, nb.y, nb.width, nb.height);
        }
        return;
    }

    double sx = 0, sy = 0;
    struct cruor_view *view = NULL;
    struct cruor_layer *layer = NULL;
    struct wlr_surface *surface = NULL;
    desktop_at(server, server->cursor->x, server->cursor->y, &view, &layer, &surface, &sx, &sy);
    if (!view && !layer) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
    }
    if (!server->locked && server->config.focus_follows_mouse && view && !view->override_redirect && view != server->focused_view) {
        focus_view(view);
    }
    if (surface) {
        wlr_seat_pointer_notify_enter(server->seat, surface, sx, sy);
        wlr_seat_pointer_notify_motion(server->seat, time_msec, sx, sy);
    } else {
        wlr_seat_pointer_clear_focus(server->seat);
    }
}

static void server_cursor_motion(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_motion);
    struct wlr_pointer_motion_event *ev = data;
    if (server->rel_ptr_mgr) {
        wlr_relative_pointer_manager_v1_send_relative_motion(
            server->rel_ptr_mgr, server->seat, (uint64_t)ev->time_msec * 1000ULL,
            ev->delta_x, ev->delta_y, ev->unaccel_dx, ev->unaccel_dy);
    }
    if (!server->active_constraint || server->active_constraint->type != WLR_POINTER_CONSTRAINT_V1_LOCKED) {
        wlr_cursor_move(server->cursor, &ev->pointer->base, ev->delta_x, ev->delta_y);
    }
    process_cursor_motion(server, ev->time_msec);
}

static void server_cursor_motion_absolute(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_motion_absolute);
    struct wlr_pointer_motion_absolute_event *ev = data;
    wlr_cursor_warp_absolute(server->cursor, &ev->pointer->base, ev->x, ev->y);
    process_cursor_motion(server, ev->time_msec);
}

static void begin_interactive(struct cruor_view *v, enum cursor_mode mode, uint32_t edges) {
    if (!v || v->fullscreen || v->override_redirect) return;
    struct cruor_server *server = v->server;
    server->grabbed_view = v;
    server->cursor_mode = mode;
    server->grab_geobox = v->geom;
    if (mode == CURSOR_MOVE) {
        server->grab_x = server->cursor->x - v->geom.x;
        server->grab_y = server->cursor->y - v->geom.y;
    } else {
        server->grab_x = server->cursor->x;
        server->grab_y = server->cursor->y;
        server->resize_edges = edges;
    }
}

static uint32_t nearest_resize_edges(struct cruor_view *v, double cx, double cy) {
    uint32_t edges = 0;
    double mx = v->geom.x + v->geom.width * 0.5;
    double my = v->geom.y + v->geom.height * 0.5;
    edges |= (cx < mx) ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT;
    edges |= (cy < my) ? WLR_EDGE_TOP : WLR_EDGE_BOTTOM;
    return edges;
}

static void server_cursor_button(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_button);
    struct wlr_pointer_button_event *ev = data;
    if (server->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
    }

    if (ev->state == WL_POINTER_BUTTON_STATE_RELEASED) {
        if (server->cursor_mode != CURSOR_PASSTHROUGH && server->grabbed_view) {
            struct cruor_view *v = server->grabbed_view;
            view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
        }
        reset_cursor_mode(server);
        wlr_seat_pointer_notify_button(server->seat, ev->time_msec, ev->button, ev->state);
        return;
    }

    double sx = 0, sy = 0;
    struct cruor_view *view = NULL;
    struct cruor_layer *layer = NULL;
    struct wlr_surface *surface = NULL;
    desktop_at(server, server->cursor->x, server->cursor->y, &view, &layer, &surface, &sx, &sy);

    if (!server->locked && view && !view->override_redirect) {
        focus_view(view);
        struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
        uint32_t mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;
        bool mod_hit = ((mods & server->config.main_mod) == server->config.main_mod);
        if (mod_hit && !(mods & (WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL) & ~server->config.main_mod)) {
            if (ev->button == 272) {
                begin_interactive(view, CURSOR_MOVE, 0);
                return;
            } else if (ev->button == 273) {
                begin_interactive(view, CURSOR_RESIZE, nearest_resize_edges(view, server->cursor->x, server->cursor->y));
                return;
            }
        }
    }
    wlr_seat_pointer_notify_button(server->seat, ev->time_msec, ev->button, ev->state);
}

static void server_cursor_axis(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_axis);
    struct wlr_pointer_axis_event *ev = data;
    if (server->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
    }
    wlr_seat_pointer_notify_axis(server->seat, ev->time_msec, ev->orientation,
        ev->delta, ev->delta_discrete, ev->source, ev->relative_direction);
}

static void server_cursor_frame(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, cursor_frame);
    wlr_seat_pointer_notify_frame(server->seat);
}

static void constraint_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, constraint_destroy);
    wl_list_remove(&server->constraint_destroy.link);
    server->active_constraint = NULL;
}

static void server_new_ptr_constraint(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_ptr_constraint);
    struct wlr_pointer_constraint_v1 *constraint = data;
    if (server->active_constraint) {
        wlr_pointer_constraint_v1_send_deactivated(server->active_constraint);
        wl_list_remove(&server->constraint_destroy.link);
        server->active_constraint = NULL;
    }
    server->active_constraint = constraint;
    server->constraint_destroy.notify = constraint_handle_destroy;
    wl_signal_add(&constraint->events.destroy, &server->constraint_destroy);
    wlr_pointer_constraint_v1_send_activated(constraint);
}

static void apply_output_rule(struct cruor_server *server, struct wlr_output *wlr_out,
                              struct wlr_output_state *state, int *out_px, int *out_py, bool *has_pos) {
    for (int i = 0; i < server->config.n_output_rules; i++) {
        const struct cruor_output_rule *r = &server->config.output_rules[i];
        if (strcmp(r->name, wlr_out->name) != 0 && strcmp(r->name, "*") != 0) continue;
        if (r->width > 0 && r->height > 0) {
            struct wlr_output_mode *best = NULL;
            struct wlr_output_mode *m;
            wl_list_for_each(m, &wlr_out->modes, link) {
                if (m->width == r->width && m->height == r->height) {
                    if (!best || (r->refresh_mhz > 0 && abs(m->refresh - r->refresh_mhz) < abs(best->refresh - r->refresh_mhz))) {
                        best = m;
                    }
                }
            }
            if (best) wlr_output_state_set_mode(state, best);
            else wlr_output_state_set_custom_mode(state, r->width, r->height, r->refresh_mhz);
        }
        if (r->scale >= 0.5f) wlr_output_state_set_scale(state, r->scale);
        if (r->vrr) wlr_output_state_set_adaptive_sync_enabled(state, true);
        if (r->has_pos) {
            *out_px = r->pos_x;
            *out_py = r->pos_y;
            *has_pos = true;
        }
        return;
    }
}

static void update_output_manager_config(struct cruor_server *server) {
    if (!server->output_mgr) return;
    struct wlr_output_configuration_v1 *cfg = wlr_output_configuration_v1_create();
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        struct wlr_output_configuration_head_v1 *head =
            wlr_output_configuration_head_v1_create(cfg, out->wlr_output);
        struct wlr_box box = {0};
        wlr_output_layout_get_box(server->output_layout, out->wlr_output, &box);
        head->state.x = box.x;
        head->state.y = box.y;
    }
    wlr_output_manager_v1_set_configuration(server->output_mgr, cfg);
}

static void output_mgr_apply_or_test(struct cruor_server *server, struct wlr_output_configuration_v1 *cfg, bool test) {
    bool ok = true;
    struct wlr_output_configuration_head_v1 *head;
    wl_list_for_each(head, &cfg->heads, link) {
        struct wlr_output *wlr_out = head->state.output;
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_enabled(&state, head->state.enabled);
        if (head->state.enabled) {
            if (head->state.mode) wlr_output_state_set_mode(&state, head->state.mode);
            else if (head->state.custom_mode.width > 0) {
                wlr_output_state_set_custom_mode(&state,
                    head->state.custom_mode.width, head->state.custom_mode.height, head->state.custom_mode.refresh);
            }
            wlr_output_state_set_scale(&state, head->state.scale);
            wlr_output_state_set_transform(&state, head->state.transform);
            wlr_output_state_set_adaptive_sync_enabled(&state, head->state.adaptive_sync_enabled);
        }
        if (test) {
            ok &= wlr_output_test_state(wlr_out, &state);
        } else {
            ok &= wlr_output_commit_state(wlr_out, &state);
            if (head->state.enabled) {
                wlr_output_layout_add(server->output_layout, wlr_out, head->state.x, head->state.y);
                wlr_xcursor_manager_load(server->cursor_mgr, wlr_out->scale);
            }
        }
        wlr_output_state_finish(&state);
    }
    if (ok) wlr_output_configuration_v1_send_succeeded(cfg);
    else wlr_output_configuration_v1_send_failed(cfg);
    wlr_output_configuration_v1_destroy(cfg);
    if (!test) {
        struct cruor_output *out;
        wl_list_for_each(out, &server->outputs, link) arrange_output(out);
        update_output_manager_config(server);
    }
}

static void handle_output_mgr_apply(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, output_mgr_apply);
    output_mgr_apply_or_test(server, data, false);
}

static void handle_output_mgr_test(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, output_mgr_test);
    output_mgr_apply_or_test(server, data, true);
}

static void output_frame(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_output *out = wl_container_of(listener, out, frame);
    struct wlr_scene_output *so = wlr_scene_get_scene_output(out->server->scene, out->wlr_output);
    if (!so) return;
    wlr_scene_output_commit(so, NULL);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_scene_output_send_frame_done(so, &now);
}

static void output_request_state(struct wl_listener *listener, void *data) {
    struct cruor_output *out = wl_container_of(listener, out, request_state);
    const struct wlr_output_event_request_state *ev = data;
    wlr_output_commit_state(out->wlr_output, ev->state);
    wlr_xcursor_manager_load(out->server->cursor_mgr, out->wlr_output->scale);
    arrange_output(out);
    update_output_manager_config(out->server);
}

static void output_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_output *out = wl_container_of(listener, out, destroy);
    struct cruor_server *server = out->server;
    if (out->bg_rect) wlr_scene_node_destroy(&out->bg_rect->node);
    wl_list_remove(&out->frame.link);
    wl_list_remove(&out->request_state.link);
    wl_list_remove(&out->destroy.link);
    wl_list_remove(&out->link);
    free(out);
    update_output_manager_config(server);
}

static void server_new_output(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_output);
    struct wlr_output *wlr_out = data;

    wlr_output_init_render(wlr_out, server->allocator, server->renderer);
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);
    struct wlr_output_mode *mode = wlr_output_preferred_mode(wlr_out);
    if (mode) wlr_output_state_set_mode(&state, mode);
    int px = 0, py = 0;
    bool has_pos = false;
    apply_output_rule(server, wlr_out, &state, &px, &py, &has_pos);
    wlr_output_commit_state(wlr_out, &state);
    wlr_output_state_finish(&state);
    wlr_xcursor_manager_load(server->cursor_mgr, wlr_out->scale);

    struct cruor_output *out = calloc(1, sizeof(*out));
    out->server = server;
    out->wlr_output = wlr_out;

    out->frame.notify = output_frame;
    wl_signal_add(&wlr_out->events.frame, &out->frame);
    out->request_state.notify = output_request_state;
    wl_signal_add(&wlr_out->events.request_state, &out->request_state);
    out->destroy.notify = output_destroy;
    wl_signal_add(&wlr_out->events.destroy, &out->destroy);
    wl_list_insert(&server->outputs, &out->link);

    struct wlr_output_layout_output *lo = has_pos
        ? wlr_output_layout_add(server->output_layout, wlr_out, px, py)
        : wlr_output_layout_add_auto(server->output_layout, wlr_out);
    struct wlr_scene_output *so = wlr_scene_output_create(server->scene, wlr_out);
    wlr_scene_output_layout_add_output(server->scene_layout, lo, so);

    int ow, oh;
    wlr_output_effective_resolution(wlr_out, &ow, &oh);
    out->bg_rect = wlr_scene_rect_create(server->bg_tree, ow, oh, (const float *)&server->col_bg);
    out->usable_area = (struct wlr_box){0, 0, ow, oh};
    arrange_output(out);
    update_output_manager_config(server);
}

static void lock_surface_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_lock_surface *ls = wl_container_of(listener, ls, destroy);
    wl_list_remove(&ls->destroy.link);
    wl_list_remove(&ls->link);
    if (ls->scene_tree) wlr_scene_node_destroy(&ls->scene_tree->node);
    free(ls);
}

static void handle_lock_new_surface(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, lock_new_surface);
    struct wlr_session_lock_surface_v1 *lock_surf = data;
    struct cruor_lock_surface *ls = calloc(1, sizeof(*ls));
    ls->server = server;
    ls->lock_surface = lock_surf;
    ls->scene_tree = wlr_scene_subsurface_tree_create(server->lock_tree, lock_surf->surface);
    struct wlr_box box = {0};
    wlr_output_layout_get_box(server->output_layout, lock_surf->output, &box);
    wlr_scene_node_set_position(&ls->scene_tree->node, box.x, box.y);
    wlr_session_lock_surface_v1_configure(lock_surf, (uint32_t)box.width, (uint32_t)box.height);

    struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
    if (kb) {
        wlr_seat_keyboard_notify_enter(server->seat, lock_surf->surface, kb->keycodes, kb->num_keycodes, &kb->modifiers);
    }

    ls->destroy.notify = lock_surface_destroy;
    wl_signal_add(&lock_surf->events.destroy, &ls->destroy);
    wl_list_insert(&server->lock_surfaces, &ls->link);
}

static void clear_lock_state(struct cruor_server *server) {
    server->locked = false;
    wlr_scene_node_set_enabled(&server->lock_tree->node, false);
    if (server->cur_lock) {
        wl_list_remove(&server->lock_new_surface.link);
        wl_list_remove(&server->lock_unlock.link);
        wl_list_remove(&server->lock_destroy.link);
        server->cur_lock = NULL;
    }
    struct cruor_view *fv = mru_candidate(server, NULL);
    if (fv) focus_view(fv);
    else wlr_seat_keyboard_clear_focus(server->seat);
}

static void handle_lock_unlock(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, lock_unlock);
    clear_lock_state(server);
}

static void handle_lock_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, lock_destroy);
    clear_lock_state(server);
}

static void server_new_lock(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_lock);
    struct wlr_session_lock_v1 *lock = data;
    if (server->cur_lock) {
        wlr_session_lock_v1_destroy(lock);
        return;
    }
    server->cur_lock = lock;
    server->locked = true;
    wlr_scene_node_set_enabled(&server->lock_tree->node, true);
    wlr_scene_node_raise_to_top(&server->lock_tree->node);
    wlr_seat_keyboard_clear_focus(server->seat);
    wlr_seat_pointer_clear_focus(server->seat);

    server->lock_new_surface.notify = handle_lock_new_surface;
    wl_signal_add(&lock->events.new_surface, &server->lock_new_surface);
    server->lock_unlock.notify = handle_lock_unlock;
    wl_signal_add(&lock->events.unlock, &server->lock_unlock);
    server->lock_destroy.notify = handle_lock_destroy;
    wl_signal_add(&lock->events.destroy, &server->lock_destroy);
    wlr_session_lock_v1_send_locked(lock);
}

static struct cruor_view *create_view(struct cruor_server *server, struct wlr_scene_tree *parent_tree) {
    struct cruor_view *v = calloc(1, sizeof(*v));
    v->server = server;
    v->workspace = server->current_ws;
    v->tree = wlr_scene_tree_create(parent_tree);
    v->tag.type = NODE_VIEW;
    v->tag.ptr = v;
    v->tree->node.data = &v->tag;
    for (int i = 0; i < 4; i++) {
        v->border[i] = wlr_scene_rect_create(v->tree, 1, 1, (const float *)&server->col_inactive);
    }
    return v;
}

static void destroy_view_common(struct cruor_view *v) {
    struct cruor_server *server = v->server;
    bool was_focused = (v == server->focused_view);
    bool was_mapped = v->mapped;
    if (v == server->grabbed_view) reset_cursor_mode(server);
    if (was_focused) server->focused_view = NULL;
    wl_list_remove(&v->link);
    if (v->tree) wlr_scene_node_destroy(&v->tree->node);
    free(v);
    if (was_mapped || was_focused) {
        arrange_workspace(server);
        if (was_focused) {
            struct cruor_view *fb = mru_candidate(server, NULL);
            if (fb) focus_view(fb);
            else {
                wlr_seat_keyboard_clear_focus(server->seat);
                broadcast_ipc(server);
            }
        } else {
            broadcast_ipc(server);
        }
    }
}

static void xdg_toplevel_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, map);
    v->mapped = true;
    apply_window_rules(v);
    arrange_workspace(v->server);
    if (view_visible_on_ws(v, v->server->current_ws, v->server->scratch_visible)) {
        focus_view(v);
    } else {
        broadcast_ipc(v->server);
    }
}

static void xdg_toplevel_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, unmap);
    v->mapped = false;
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        struct cruor_view *fb = mru_candidate(v->server, v);
        if (fb) focus_view(fb);
        else wlr_seat_keyboard_clear_focus(v->server->seat);
    }
    arrange_workspace(v->server);
    broadcast_ipc(v->server);
}

static void xdg_toplevel_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, commit);
    if (v->xdg->base->initial_commit) {
        wlr_xdg_toplevel_set_size(v->xdg, 0, 0);
    }
}

static void xdg_toplevel_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, destroy);
    wl_list_remove(&v->map.link);
    wl_list_remove(&v->unmap.link);
    wl_list_remove(&v->commit.link);
    wl_list_remove(&v->destroy.link);
    wl_list_remove(&v->request_move.link);
    wl_list_remove(&v->request_resize.link);
    wl_list_remove(&v->request_maximize.link);
    wl_list_remove(&v->request_fullscreen.link);
    wl_list_remove(&v->set_title.link);
    destroy_view_common(v);
}

static void xdg_toplevel_req_move(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_move);
    begin_interactive(v, CURSOR_MOVE, 0);
}

static void xdg_toplevel_req_resize(struct wl_listener *listener, void *data) {
    struct cruor_view *v = wl_container_of(listener, v, request_resize);
    struct wlr_xdg_toplevel_resize_event *ev = data;
    begin_interactive(v, CURSOR_RESIZE, ev->edges);
}

static void xdg_toplevel_req_max(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_maximize);
    if (v->xdg->base->initialized) {
        wlr_xdg_surface_schedule_configure(v->xdg->base);
    }
}

static void xdg_toplevel_req_fs(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_fullscreen);
    v->fullscreen = v->xdg->requested.fullscreen;
    arrange_workspace(v->server);
}

static void view_handle_set_title(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_title);
    if (v == v->server->focused_view) broadcast_ipc(v->server);
}

static void server_new_xdg_toplevel(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_xdg_toplevel);
    struct wlr_xdg_toplevel *xdg = data;

    struct cruor_view *v = create_view(server, server->ws_trees[server->current_ws]);
    v->is_xwayland = false;
    v->xdg = xdg;
    v->content = wlr_scene_xdg_surface_create(v->tree, xdg->base);
    xdg->base->data = v->tree;
    wl_list_insert(&server->views, &v->link);

    v->map.notify = xdg_toplevel_map;
    wl_signal_add(&xdg->base->surface->events.map, &v->map);
    v->unmap.notify = xdg_toplevel_unmap;
    wl_signal_add(&xdg->base->surface->events.unmap, &v->unmap);
    v->commit.notify = xdg_toplevel_commit;
    wl_signal_add(&xdg->base->surface->events.commit, &v->commit);
    v->destroy.notify = xdg_toplevel_destroy;
    wl_signal_add(&xdg->events.destroy, &v->destroy);
    v->request_move.notify = xdg_toplevel_req_move;
    wl_signal_add(&xdg->events.request_move, &v->request_move);
    v->request_resize.notify = xdg_toplevel_req_resize;
    wl_signal_add(&xdg->events.request_resize, &v->request_resize);
    v->request_maximize.notify = xdg_toplevel_req_max;
    wl_signal_add(&xdg->events.request_maximize, &v->request_maximize);
    v->request_fullscreen.notify = xdg_toplevel_req_fs;
    wl_signal_add(&xdg->events.request_fullscreen, &v->request_fullscreen);
    v->set_title.notify = view_handle_set_title;
    wl_signal_add(&xdg->events.set_title, &v->set_title);
}

static void unconstrain_popup(struct cruor_popup *p) {
    struct cruor_output *out = active_output(p->server);
    if (!out) return;
    struct wlr_box box = {0};
    wlr_output_layout_get_box(p->server->output_layout, out->wlr_output, &box);
    wlr_xdg_popup_unconstrain_from_box(p->xdg_popup, &box);
}

static void xdg_popup_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_popup *p = wl_container_of(listener, p, commit);
    if (p->xdg_popup->base->initial_commit) {
        unconstrain_popup(p);
        wlr_xdg_surface_schedule_configure(p->xdg_popup->base);
    }
}

static void xdg_popup_reposition(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_popup *p = wl_container_of(listener, p, reposition);
    unconstrain_popup(p);
}

static void xdg_popup_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_popup *p = wl_container_of(listener, p, destroy);
    wl_list_remove(&p->commit.link);
    wl_list_remove(&p->reposition.link);
    wl_list_remove(&p->destroy.link);
    free(p);
}

static void attach_popup(struct cruor_server *server, struct wlr_xdg_popup *popup, struct wlr_scene_tree *parent_tree) {
    struct cruor_popup *p = calloc(1, sizeof(*p));
    p->server = server;
    p->xdg_popup = popup;
    if (parent_tree) {
        popup->base->data = wlr_scene_xdg_surface_create(parent_tree, popup->base);
    }
    p->commit.notify = xdg_popup_commit;
    wl_signal_add(&popup->base->surface->events.commit, &p->commit);
    p->reposition.notify = xdg_popup_reposition;
    wl_signal_add(&popup->events.reposition, &p->reposition);
    p->destroy.notify = xdg_popup_destroy;
    wl_signal_add(&popup->events.destroy, &p->destroy);
}

static void server_new_xdg_popup(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_xdg_popup);
    struct wlr_xdg_popup *popup = data;
    struct wlr_scene_tree *parent_tree = NULL;
    if (popup->parent) {
        struct wlr_xdg_surface *parent = wlr_xdg_surface_try_from_wlr_surface(popup->parent);
        if (parent && parent->data) parent_tree = parent->data;
    }
    attach_popup(server, popup, parent_tree);
}

struct deco_ctx {
    struct wlr_xdg_toplevel_decoration_v1 *deco;
    struct wl_listener req;
    struct wl_listener commit;
    struct wl_listener destroy;
};

static void deco_apply_ssd(struct deco_ctx *ctx) {
    if (ctx->deco->toplevel->base->initialized) {
        wlr_xdg_toplevel_decoration_v1_set_mode(ctx->deco, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
}

static void deco_req_mode(struct wl_listener *listener, void *data) {
    (void)data;
    struct deco_ctx *ctx = wl_container_of(listener, ctx, req);
    deco_apply_ssd(ctx);
}

static void deco_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct deco_ctx *ctx = wl_container_of(listener, ctx, commit);
    if (ctx->deco->toplevel->base->initial_commit) {
        deco_apply_ssd(ctx);
    }
}

static void deco_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct deco_ctx *ctx = wl_container_of(listener, ctx, destroy);
    wl_list_remove(&ctx->req.link);
    wl_list_remove(&ctx->commit.link);
    wl_list_remove(&ctx->destroy.link);
    free(ctx);
}

static void server_new_xdg_deco(struct wl_listener *listener, void *data) {
    (void)listener;
    struct wlr_xdg_toplevel_decoration_v1 *deco = data;
    struct deco_ctx *ctx = calloc(1, sizeof(*ctx));
    ctx->deco = deco;
    ctx->req.notify = deco_req_mode;
    wl_signal_add(&deco->events.request_mode, &ctx->req);
    ctx->commit.notify = deco_commit;
    wl_signal_add(&deco->toplevel->base->surface->events.commit, &ctx->commit);
    ctx->destroy.notify = deco_destroy;
    wl_signal_add(&deco->events.destroy, &ctx->destroy);
    deco_apply_ssd(ctx);
}

static void layer_handle_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, map);
    l->mapped = true;
    struct cruor_output *out;
    wl_list_for_each(out, &l->server->outputs, link) {
        if (out->wlr_output == l->layer_surface->output) arrange_output(out);
    }
    if (!l->server->locked &&
        l->layer_surface->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
        struct wlr_keyboard *kb = wlr_seat_get_keyboard(l->server->seat);
        if (kb) {
            wlr_seat_keyboard_notify_enter(l->server->seat, l->layer_surface->surface,
                kb->keycodes, kb->num_keycodes, &kb->modifiers);
        }
    }
}

static void layer_handle_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, unmap);
    l->mapped = false;
    struct cruor_output *out;
    wl_list_for_each(out, &l->server->outputs, link) {
        if (out->wlr_output == l->layer_surface->output) arrange_output(out);
    }
    if (!l->server->locked) {
        if (l->server->focused_view) {
            struct cruor_view *fv = l->server->focused_view;
            l->server->focused_view = NULL;
            focus_view(fv);
        } else {
            focus_next_on_ws(l->server, 1);
        }
    }
}

static void layer_handle_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, surface_commit);
    if (!l->layer_surface->initialized) return;
    uint32_t committed = l->layer_surface->current.committed;
    uint32_t layout_flags =
        WLR_LAYER_SURFACE_V1_STATE_DESIRED_SIZE |
        WLR_LAYER_SURFACE_V1_STATE_ANCHOR |
        WLR_LAYER_SURFACE_V1_STATE_EXCLUSIVE_ZONE |
        WLR_LAYER_SURFACE_V1_STATE_MARGIN |
        WLR_LAYER_SURFACE_V1_STATE_LAYER;
    if (l->layer_surface->initial_commit || (committed & WLR_LAYER_SURFACE_V1_STATE_LAYER)) {
        wlr_scene_node_reparent(&l->scene_layer->tree->node,
            layer_parent(l->server, l->layer_surface->current.layer));
    }
    if (l->layer_surface->initial_commit || (committed & layout_flags)) {
        struct cruor_output *out;
        wl_list_for_each(out, &l->server->outputs, link) {
            if (out->wlr_output == l->layer_surface->output) arrange_output(out);
        }
    }
}

static void layer_handle_new_popup(struct wl_listener *listener, void *data) {
    struct cruor_layer *l = wl_container_of(listener, l, new_popup);
    struct wlr_xdg_popup *popup = data;
    attach_popup(l->server, popup, l->scene_layer->tree);
}

static void layer_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, destroy);
    wl_list_remove(&l->map.link);
    wl_list_remove(&l->unmap.link);
    wl_list_remove(&l->surface_commit.link);
    wl_list_remove(&l->new_popup.link);
    wl_list_remove(&l->destroy.link);
    wl_list_remove(&l->link);
    free(l);
}

static void server_new_layer_surface(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_layer_surface);
    struct wlr_layer_surface_v1 *ls = data;
    if (!ls->output) {
        struct cruor_output *out = active_output(server);
        if (!out) {
            wlr_layer_surface_v1_destroy(ls);
            return;
        }
        ls->output = out->wlr_output;
    }

    struct cruor_layer *l = calloc(1, sizeof(*l));
    l->server = server;
    l->layer_surface = ls;
    l->tag.type = NODE_LAYER;
    l->tag.ptr = l;
    l->scene_layer = wlr_scene_layer_surface_v1_create(
        layer_parent(server, ls->pending.layer), ls);
    l->scene_layer->tree->node.data = &l->tag;
    ls->data = l->scene_layer->tree;
    wl_list_insert(&server->layers, &l->link);

    l->map.notify = layer_handle_map;
    wl_signal_add(&ls->surface->events.map, &l->map);
    l->unmap.notify = layer_handle_unmap;
    wl_signal_add(&ls->surface->events.unmap, &l->unmap);
    l->surface_commit.notify = layer_handle_commit;
    wl_signal_add(&ls->surface->events.commit, &l->surface_commit);
    l->new_popup.notify = layer_handle_new_popup;
    wl_signal_add(&ls->events.new_popup, &l->new_popup);
    l->destroy.notify = layer_handle_destroy;
    wl_signal_add(&ls->events.destroy, &l->destroy);
}

#ifdef HAVE_XWAYLAND
static void xwl_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, map);
    v->mapped = true;
    v->override_redirect = v->xwl->override_redirect;
    if (v->override_redirect) {
        for (int i = 0; i < 4; i++) wlr_scene_node_set_enabled(&v->border[i]->node, false);
        wlr_scene_node_reparent(&v->tree->node, v->server->layer_overlay);
        wlr_scene_node_set_position(&v->tree->node, v->xwl->x, v->xwl->y);
        if (v->content) wlr_scene_node_set_position(&v->content->node, 0, 0);
        if (wlr_xwayland_surface_override_redirect_wants_focus(v->xwl)) focus_view(v);
        return;
    }
    int bw = v->server->theme.border_width;
    v->float_geom = (struct wlr_box){v->xwl->x > 0 ? v->xwl->x : 80, v->xwl->y > 0 ? v->xwl->y : 80,
        v->xwl->width > 64 ? v->xwl->width + 2 * bw : 600,
        v->xwl->height > 64 ? v->xwl->height + 2 * bw : 420};
    apply_window_rules(v);
    arrange_workspace(v->server);
    focus_view(v);
}

static void xwl_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, unmap);
    v->mapped = false;
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        struct cruor_view *fb = mru_candidate(v->server, v);
        if (fb) focus_view(fb);
        else wlr_seat_keyboard_clear_focus(v->server->seat);
    }
    arrange_workspace(v->server);
    broadcast_ipc(v->server);
}

static void xwl_associate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, associate);
    v->content = wlr_scene_subsurface_tree_create(v->tree, v->xwl->surface);
    v->map.notify = xwl_map;
    wl_signal_add(&v->xwl->surface->events.map, &v->map);
    v->unmap.notify = xwl_unmap;
    wl_signal_add(&v->xwl->surface->events.unmap, &v->unmap);
}

static void xwl_dissociate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, dissociate);
    v->mapped = false;
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        struct cruor_view *fb = mru_candidate(v->server, v);
        if (fb) focus_view(fb);
        else wlr_seat_keyboard_clear_focus(v->server->seat);
    }
    wl_list_remove(&v->map.link);
    wl_list_remove(&v->unmap.link);
    if (v->content) {
        wlr_scene_node_destroy(&v->content->node);
        v->content = NULL;
    }
}

static void xwl_req_configure(struct wl_listener *listener, void *data) {
    struct cruor_view *v = wl_container_of(listener, v, request_configure);
    struct wlr_xwayland_surface_configure_event *ev = data;
    if (v->xwl->override_redirect || v->floating) {
        int bw = v->xwl->override_redirect ? 0 : v->server->theme.border_width;
        wlr_xwayland_surface_configure(v->xwl, ev->x, ev->y, ev->width, ev->height);
        if (v->mapped) {
            v->geom = (struct wlr_box){ev->x - bw, ev->y - bw, ev->width + 2 * bw, ev->height + 2 * bw};
            v->float_geom = v->geom;
            wlr_scene_node_set_position(&v->tree->node, v->geom.x, v->geom.y);
            if (!v->xwl->override_redirect) update_view_borders(v);
        }
    } else {
        view_configure_geom(v, v->geom.x, v->geom.y, v->geom.width, v->geom.height);
    }
}

static void xwl_req_activate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_activate);
    if (v->mapped && !v->override_redirect) {
        if (v->workspace != v->server->current_ws) {
            v->server->urgent_mask |= (1u << v->workspace);
            broadcast_ipc(v->server);
        } else {
            focus_view(v);
        }
    }
}

static void xwl_req_fs(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_fullscreen);
    v->fullscreen = v->xwl->fullscreen;
    arrange_workspace(v->server);
}

static void xwl_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, destroy);
    wl_list_remove(&v->associate.link);
    wl_list_remove(&v->dissociate.link);
    wl_list_remove(&v->request_configure.link);
    wl_list_remove(&v->request_activate.link);
    wl_list_remove(&v->request_fullscreen.link);
    wl_list_remove(&v->set_title.link);
    wl_list_remove(&v->destroy.link);
    destroy_view_common(v);
}

static void server_new_xwayland_surface(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_xwayland_surface);
    struct wlr_xwayland_surface *xwl = data;

    struct cruor_view *v = create_view(server, server->ws_trees[server->current_ws]);
    v->is_xwayland = true;
    v->xwl = xwl;
    wl_list_insert(&server->views, &v->link);

    v->associate.notify = xwl_associate;
    wl_signal_add(&xwl->events.associate, &v->associate);
    v->dissociate.notify = xwl_dissociate;
    wl_signal_add(&xwl->events.dissociate, &v->dissociate);
    v->request_configure.notify = xwl_req_configure;
    wl_signal_add(&xwl->events.request_configure, &v->request_configure);
    v->request_activate.notify = xwl_req_activate;
    wl_signal_add(&xwl->events.request_activate, &v->request_activate);
    v->request_fullscreen.notify = xwl_req_fs;
    wl_signal_add(&xwl->events.request_fullscreen, &v->request_fullscreen);
    v->set_title.notify = view_handle_set_title;
    wl_signal_add(&xwl->events.set_title, &v->set_title);
    v->destroy.notify = xwl_destroy;
    wl_signal_add(&xwl->events.destroy, &v->destroy);
}

static void server_xwayland_ready(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, xwayland_ready);
    setenv("DISPLAY", server->xwayland->display_name, 1);
    wlr_log(WLR_INFO, "XWayland ready on DISPLAY=%s", server->xwayland->display_name);
}
#endif

static void ipc_send_outputs(struct cruor_server *server, int cfd) {
    char buf[2048];
    size_t pos = 0;
    buf[pos++] = '[';
    bool first = true;
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        int w = 0, h = 0;
        wlr_output_effective_resolution(out->wlr_output, &w, &h);
        if (!first && pos < sizeof(buf) - 2) buf[pos++] = ',';
        first = false;
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "{\"name\":\"%s\",\"width\":%d,\"height\":%d,\"scale\":%.2f}",
            out->wlr_output->name, w, h, out->wlr_output->scale);
    }
    snprintf(buf + pos, sizeof(buf) - pos, "]\n");
    send_ipc_line(cfd, buf);
}

static void ipc_send_clients(struct cruor_server *server, int cfd) {
    char buf[4096];
    size_t pos = 0;
    buf[pos++] = '[';
    bool first = true;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->mapped || v->override_redirect) continue;
        if (!first && pos < sizeof(buf) - 2) buf[pos++] = ',';
        first = false;
        char tclean[96];
        const char *ttl = view_title(v);
        size_t ti = 0;
        for (size_t i = 0; ttl[i] && ti < sizeof(tclean) - 1; i++) {
            char ch = ttl[i];
            tclean[ti++] = (ch == '"' || ch == '\\' || (unsigned char)ch < 0x20) ? ' ' : ch;
        }
        tclean[ti] = '\0';
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "{\"ws\":%d,\"floating\":%s,\"fullscreen\":%s,\"title\":\"%s\"}",
            v->workspace + 1, v->floating ? "true" : "false",
            v->fullscreen ? "true" : "false", tclean);
        if (pos >= sizeof(buf) - 160) break;
    }
    snprintf(buf + pos, sizeof(buf) - pos, "]\n");
    send_ipc_line(cfd, buf);
}

static void handle_ipc_cmd(struct cruor_server *server, int cfd, const char *line) {
    if (strncmp(line, "ws ", 3) == 0) {
        int n = atoi(line + 3);
        if (n >= 1 && n <= NUM_WORKSPACES) switch_workspace(server, n - 1);
    } else if (strncmp(line, "spawn ", 6) == 0) {
        spawn_cmd(server, line + 6);
    } else if (strcmp(line, "reload") == 0) {
        reload_theme(server);
    } else if (strcmp(line, "toggle_float") == 0) {
        toggle_view_floating(server->focused_view);
    } else if (strncmp(line, "focus ", 6) == 0) {
        focus_next_on_ws(server, strcmp(line + 6, "prev") == 0 ? -1 : 1);
    } else if (strncmp(line, "layout ", 7) == 0) {
        const char *arg = line + 7;
        if (strcmp(arg, "cycle") == 0) {
            server->ws_layouts[server->current_ws] = (enum ws_layout)((server->ws_layouts[server->current_ws] + 1) % LAYOUT_COUNT);
        } else if (strcmp(arg, "monocle") == 0) server->ws_layouts[server->current_ws] = LAYOUT_MONOCLE;
        else if (strcmp(arg, "grid") == 0) server->ws_layouts[server->current_ws] = LAYOUT_GRID;
        else if (strcmp(arg, "center") == 0) server->ws_layouts[server->current_ws] = LAYOUT_CENTER;
        else server->ws_layouts[server->current_ws] = LAYOUT_TILE;
        arrange_workspace(server);
        broadcast_ipc(server);
    } else if (strncmp(line, "resize ", 7) == 0) {
        int dx = 0, dy = 0;
        if (sscanf(line + 7, "%d %d", &dx, &dy) == 2) resize_focused_by(server, dx, dy);
    } else if (strncmp(line, "osd ", 4) == 0) {
        char buf[128];
        snprintf(buf, sizeof(buf), "OSD %s\n", line + 4);
        broadcast_ipc_raw(server, buf);
    } else if (strcmp(line, "kb_next") == 0) {
        cycle_kb_layout(server);
    } else if (strcmp(line, "outputs") == 0) {
        ipc_send_outputs(server, cfd);
    } else if (strcmp(line, "clients") == 0) {
        ipc_send_clients(server, cfd);
    } else if (strcmp(line, "state") == 0) {
        char kb_short[16];
        active_kb_layout_short(server, kb_short, sizeof(kb_short));
        char buf[256];
        snprintf(buf, sizeof(buf),
            "{\"ws\":%d,\"layout\":\"%s\",\"kb\":\"%s\",\"theme\":\"%s\",\"resize_mode\":%s}\n",
            server->current_ws + 1, layout_name(server->ws_layouts[server->current_ws]),
            kb_short, server->theme.name, server->resize_mode ? "true" : "false");
        send_ipc_line(cfd, buf);
    } else if (strcmp(line, "quit") == 0) {
        wl_display_terminate(server->wl_display);
    }
}

static void drop_ipc_client(struct cruor_server *server, int slot) {
    if (server->ipc_client_srcs[slot]) {
        wl_event_source_remove(server->ipc_client_srcs[slot]);
        server->ipc_client_srcs[slot] = NULL;
    }
    if (server->ipc_clients[slot] >= 0) {
        close(server->ipc_clients[slot]);
        server->ipc_clients[slot] = -1;
    }
    server->ipc_lens[slot] = 0;
}

static int ipc_client_event(int fd, uint32_t mask, void *data) {
    struct cruor_server *server = data;
    int slot = -1;
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] == fd) { slot = i; break; }
    }
    if (slot < 0) return 0;

    char tmp[512];
    ssize_t n;
    while ((n = read(fd, tmp, sizeof(tmp))) > 0) {
        if (server->ipc_lens[slot] + (size_t)n >= IPC_BUF_CAP) {
            server->ipc_lens[slot] = 0;
        }
        memcpy(server->ipc_bufs[slot] + server->ipc_lens[slot], tmp, (size_t)n);
        server->ipc_lens[slot] += (size_t)n;
        server->ipc_bufs[slot][server->ipc_lens[slot]] = '\0';

        char *start = server->ipc_bufs[slot];
        char *nl;
        while ((nl = strchr(start, '\n')) != NULL) {
            *nl = '\0';
            size_t len = strlen(start);
            while (len > 0 && (start[len - 1] == '\r' || start[len - 1] == ' ')) start[--len] = '\0';
            if (*start) handle_ipc_cmd(server, fd, start);
            start = nl + 1;
        }
        size_t rem = strlen(start);
        memmove(server->ipc_bufs[slot], start, rem);
        server->ipc_lens[slot] = rem;
    }

    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) || (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR))) {
        drop_ipc_client(server, slot);
    }
    return 0;
}

static int ipc_accept_event(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct cruor_server *server = data;
    int cfd = accept(fd, NULL, NULL);
    if (cfd < 0) return 0;

    struct ucred cred;
    socklen_t clen = sizeof(cred);
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0) {
        if (cred.uid != geteuid() && cred.uid != 0) {
            close(cfd);
            return 0;
        }
    }

    fcntl(cfd, F_SETFD, FD_CLOEXEC);
    fcntl(cfd, F_SETFL, O_NONBLOCK);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] < 0) {
            server->ipc_clients[i] = cfd;
            server->ipc_lens[i] = 0;
            server->ipc_client_srcs[i] = wl_event_loop_add_fd(
                server->event_loop, cfd, WL_EVENT_READABLE, ipc_client_event, server);
            broadcast_ipc(server);
            return 0;
        }
    }
    close(cfd);
    return 0;
}

static void init_ipc(struct cruor_server *server) {
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) server->ipc_clients[i] = -1;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char safe_dir[96];
    if (!runtime || !*runtime) {
        snprintf(safe_dir, sizeof(safe_dir), "/tmp/cruorwm-%lu", (unsigned long)getuid());
        if (mkdir(safe_dir, 0700) != 0 && errno != EEXIST) return;
        struct stat st;
        if (lstat(safe_dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) return;
        chmod(safe_dir, 0700);
        runtime = safe_dir;
    }
    snprintf(server->ipc_path, sizeof(server->ipc_path), "%.90s/cruorwm.sock", runtime);
    unlink(server->ipc_path);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(fd, F_SETFL, O_NONBLOCK);

    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", server->ipc_path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(fd, 8) == 0) {
        chmod(server->ipc_path, 0600);
        server->ipc_fd = fd;
        server->ipc_listen_src = wl_event_loop_add_fd(
            server->event_loop, fd, WL_EVENT_READABLE, ipc_accept_event, server);
        setenv("CRUORWM_SOCK", server->ipc_path, 1);
    } else {
        close(fd);
        server->ipc_fd = -1;
    }
}

static int handle_sighup(int sig, void *data) {
    (void)sig;
    reload_theme((struct cruor_server *)data);
    return 0;
}

static int handle_sigterm(int sig, void *data) {
    (void)sig;
    wl_display_terminate(((struct cruor_server *)data)->wl_display);
    return 0;
}

int main(int argc, char *argv[]) {
    wlr_log_init(WLR_INFO, NULL);
    const char *startup_cmd = NULL;
    int c;
    while ((c = getopt(argc, argv, "s:h")) != -1) {
        switch (c) {
        case 's': startup_cmd = optarg; break;
        default:
            printf("Usage: %s [-s startup command]\n", argv[0]);
            return 0;
        }
    }

    struct cruor_server server = {0};
    server.ipc_fd = -1;
    cruor_theme_load(&server.theme);
    cruor_config_load(&server.config);
    server.master_ratio = server.config.master_ratio;
    server.nmaster = server.config.nmaster;
    server.col_bg = cruor_parse_hex(server.theme.bg_hex, 1.0f);
    server.col_active = cruor_parse_hex(server.theme.border_active_hex, 1.0f);
    server.col_inactive = cruor_parse_hex(server.theme.border_inactive_hex, 1.0f);

    char cur_sz[16];
    snprintf(cur_sz, sizeof(cur_sz), "%d", server.config.xcursor_size > 0 ? server.config.xcursor_size : 24);
    setenv("XCURSOR_SIZE", cur_sz, 0);
    if (server.config.xcursor_theme[0]) setenv("XCURSOR_THEME", server.config.xcursor_theme, 0);

    server.wl_display = wl_display_create();
    server.event_loop = wl_display_get_event_loop(server.wl_display);
    server.backend = wlr_backend_autocreate(server.event_loop, NULL);
    if (!server.backend) return 1;

    server.renderer = wlr_renderer_autocreate(server.backend);
    if (!server.renderer) return 1;
    wlr_renderer_init_wl_display(server.renderer, server.wl_display);

    server.allocator = wlr_allocator_autocreate(server.backend, server.renderer);
    if (!server.allocator) return 1;

    server.compositor = wlr_compositor_create(server.wl_display, 6, server.renderer);
    wlr_subcompositor_create(server.wl_display);
    wlr_data_device_manager_create(server.wl_display);
    wlr_data_control_manager_v1_create(server.wl_display);
    wlr_ext_data_control_manager_v1_create(server.wl_display, 1);
    wlr_primary_selection_v1_device_manager_create(server.wl_display);
    wlr_screencopy_manager_v1_create(server.wl_display);
    wlr_idle_inhibit_v1_create(server.wl_display);
    server.idle_notifier = wlr_idle_notifier_v1_create(server.wl_display);
    server.rel_ptr_mgr = wlr_relative_pointer_manager_v1_create(server.wl_display);
    server.ptr_constraints = wlr_pointer_constraints_v1_create(server.wl_display);
    server.new_ptr_constraint.notify = server_new_ptr_constraint;
    wl_signal_add(&server.ptr_constraints->events.new_constraint, &server.new_ptr_constraint);
    wlr_tearing_control_manager_v1_create(server.wl_display, 1);

    int drm_fd = wlr_renderer_get_drm_fd(server.renderer);
    if (drm_fd >= 0) {
        wlr_linux_drm_syncobj_manager_v1_create(server.wl_display, 1, drm_fd);
    }

    server.output_layout = wlr_output_layout_create(server.wl_display);
    wlr_xdg_output_manager_v1_create(server.wl_display, server.output_layout);
    server.output_mgr = wlr_output_manager_v1_create(server.wl_display);
    server.output_mgr_apply.notify = handle_output_mgr_apply;
    wl_signal_add(&server.output_mgr->events.apply, &server.output_mgr_apply);
    server.output_mgr_test.notify = handle_output_mgr_test;
    wl_signal_add(&server.output_mgr->events.test, &server.output_mgr_test);

    wl_list_init(&server.outputs);
    server.new_output.notify = server_new_output;
    wl_signal_add(&server.backend->events.new_output, &server.new_output);

    server.scene = wlr_scene_create();
    server.scene_layout = wlr_scene_attach_output_layout(server.scene, server.output_layout);
    struct wlr_gamma_control_manager_v1 *gamma_mgr = wlr_gamma_control_manager_v1_create(server.wl_display);
    if (gamma_mgr) wlr_scene_set_gamma_control_manager_v1(server.scene, gamma_mgr);

    server.bg_tree = wlr_scene_tree_create(&server.scene->tree);
    server.layer_bg = wlr_scene_tree_create(&server.scene->tree);
    server.layer_bottom = wlr_scene_tree_create(&server.scene->tree);
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        server.ws_trees[i] = wlr_scene_tree_create(&server.scene->tree);
        wlr_scene_node_set_enabled(&server.ws_trees[i]->node, i == 0);
    }
    server.float_tree = wlr_scene_tree_create(&server.scene->tree);
    server.layer_top = wlr_scene_tree_create(&server.scene->tree);
    server.layer_overlay = wlr_scene_tree_create(&server.scene->tree);
    server.lock_tree = wlr_scene_tree_create(&server.scene->tree);
    wlr_scene_node_set_enabled(&server.lock_tree->node, false);

    wl_list_init(&server.lock_surfaces);
    server.lock_mgr = wlr_session_lock_manager_v1_create(server.wl_display);
    server.new_lock.notify = server_new_lock;
    wl_signal_add(&server.lock_mgr->events.new_lock, &server.new_lock);

    wl_list_init(&server.views);
    server.xdg_shell = wlr_xdg_shell_create(server.wl_display, 6);
    server.new_xdg_toplevel.notify = server_new_xdg_toplevel;
    wl_signal_add(&server.xdg_shell->events.new_toplevel, &server.new_xdg_toplevel);
    server.new_xdg_popup.notify = server_new_xdg_popup;
    wl_signal_add(&server.xdg_shell->events.new_popup, &server.new_xdg_popup);

    server.xdg_deco = wlr_xdg_decoration_manager_v1_create(server.wl_display);
    server.new_xdg_deco.notify = server_new_xdg_deco;
    wl_signal_add(&server.xdg_deco->events.new_toplevel_decoration, &server.new_xdg_deco);

    wl_list_init(&server.layers);
    server.layer_shell = wlr_layer_shell_v1_create(server.wl_display, 4);
    server.new_layer_surface.notify = server_new_layer_surface;
    wl_signal_add(&server.layer_shell->events.new_surface, &server.new_layer_surface);

    server.cursor = wlr_cursor_create();
    wlr_cursor_attach_output_layout(server.cursor, server.output_layout);
    server.cursor_mgr = wlr_xcursor_manager_create(
        server.config.xcursor_theme[0] ? server.config.xcursor_theme : NULL,
        (uint32_t)(server.config.xcursor_size > 0 ? server.config.xcursor_size : 24));
    server.cursor_motion.notify = server_cursor_motion;
    wl_signal_add(&server.cursor->events.motion, &server.cursor_motion);
    server.cursor_motion_absolute.notify = server_cursor_motion_absolute;
    wl_signal_add(&server.cursor->events.motion_absolute, &server.cursor_motion_absolute);
    server.cursor_button.notify = server_cursor_button;
    wl_signal_add(&server.cursor->events.button, &server.cursor_button);
    server.cursor_axis.notify = server_cursor_axis;
    wl_signal_add(&server.cursor->events.axis, &server.cursor_axis);
    server.cursor_frame.notify = server_cursor_frame;
    wl_signal_add(&server.cursor->events.frame, &server.cursor_frame);

    wl_list_init(&server.keyboards);
    server.new_input.notify = server_new_input;
    wl_signal_add(&server.backend->events.new_input, &server.new_input);
    server.seat = wlr_seat_create(server.wl_display, "seat0");
    server.request_cursor.notify = seat_request_cursor;
    wl_signal_add(&server.seat->events.request_set_cursor, &server.request_cursor);
    server.pointer_focus_change.notify = seat_pointer_focus_change;
    wl_signal_add(&server.seat->pointer_state.events.focus_change, &server.pointer_focus_change);
    server.request_set_selection.notify = seat_request_set_selection;
    wl_signal_add(&server.seat->events.request_set_selection, &server.request_set_selection);
    server.request_set_primary_selection.notify = seat_request_set_primary_selection;
    wl_signal_add(&server.seat->events.request_set_primary_selection, &server.request_set_primary_selection);

#ifdef HAVE_XWAYLAND
    server.xwayland = wlr_xwayland_create(server.wl_display, server.compositor, true);
    if (server.xwayland) {
        server.xwayland_ready.notify = server_xwayland_ready;
        wl_signal_add(&server.xwayland->events.ready, &server.xwayland_ready);
        server.new_xwayland_surface.notify = server_new_xwayland_surface;
        wl_signal_add(&server.xwayland->events.new_surface, &server.new_xwayland_surface);
        setenv("DISPLAY", server.xwayland->display_name, 1);
    }
#endif

    server.sig_hup = wl_event_loop_add_signal(server.event_loop, SIGHUP, handle_sighup, &server);
    server.sig_term = wl_event_loop_add_signal(server.event_loop, SIGTERM, handle_sigterm, &server);
    init_ipc(&server);

    const char *socket = wl_display_add_socket_auto(server.wl_display);
    if (!socket) return 1;
    if (!wlr_backend_start(server.backend)) return 1;

    setenv("WAYLAND_DISPLAY", socket, 1);
    wlr_log(WLR_INFO, "cruorwm 0.4.0 listening on WAYLAND_DISPLAY=%s", socket);
    if (startup_cmd) spawn_cmd(&server, startup_cmd);
    for (int i = 0; i < server.config.n_exec_once; i++) {
        spawn_cmd(&server, server.config.exec_once[i]);
    }

    wl_display_run(server.wl_display);

    wl_display_destroy_clients(server.wl_display);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) drop_ipc_client(&server, i);
    if (server.ipc_listen_src) wl_event_source_remove(server.ipc_listen_src);
    if (server.ipc_fd >= 0) {
        close(server.ipc_fd);
        unlink(server.ipc_path);
    }
#ifdef HAVE_XWAYLAND
    if (server.xwayland) wlr_xwayland_destroy(server.xwayland);
#endif
    wlr_scene_node_destroy(&server.scene->tree.node);
    wlr_xcursor_manager_destroy(server.cursor_mgr);
    wlr_cursor_destroy(server.cursor);
    wlr_allocator_destroy(server.allocator);
    wlr_renderer_destroy(server.renderer);
    wlr_backend_destroy(server.backend);
    wl_display_destroy(server.wl_display);
    return 0;
}
