#define _POSIX_C_SOURCE 200809L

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
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#ifdef HAVE_XWAYLAND
#include <wlr/xwayland/xwayland.h>
#endif

#define NUM_WORKSPACES 6
#define MAX_IPC_CLIENTS 16

enum cursor_mode {
    CURSOR_PASSTHROUGH,
    CURSOR_MOVE,
    CURSOR_RESIZE,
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
    struct wlr_xdg_popup *xdg_popup;
    struct wl_listener commit;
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

    struct wlr_xdg_shell *xdg_shell;
    struct wl_listener new_xdg_toplevel;
    struct wl_listener new_xdg_popup;

    struct wlr_xdg_decoration_manager_v1 *xdg_deco;
    struct wl_listener new_xdg_deco;

    struct wlr_layer_shell_v1 *layer_shell;
    struct wl_listener new_layer_surface;
    struct wl_list layers;

#ifdef HAVE_XWAYLAND
    struct wlr_xwayland *xwayland;
    struct wl_listener xwayland_ready;
    struct wl_listener new_xwayland_surface;
#endif

    struct wl_list views;
    struct cruor_view *focused_view;
    int current_ws;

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

    struct wl_event_source *sig_chld;
    struct wl_event_source *sig_hup;
    struct wl_event_source *sig_term;
};

static void arrange_workspace(struct cruor_server *server);
static void arrange_output(struct cruor_output *output);
static void focus_view(struct cruor_view *view);
static void broadcast_ipc(struct cruor_server *server);
static void send_ipc_line(int fd, const char *line);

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

static void update_view_borders(struct cruor_view *v) {
    if (!v || !v->tree || v->override_redirect) return;
    int bw = v->fullscreen ? 0 : v->server->theme.border_width;
    int w = v->geom.width;
    int h = v->geom.height;
    if (w < 2 * bw + 1) w = 2 * bw + 1;
    if (h < 2 * bw + 1) h = 2 * bw + 1;

    bool active = (v == v->server->focused_view);
    const float *col = active ? (const float *)&v->server->col_active : (const float *)&v->server->col_inactive;

    for (int i = 0; i < 4; i++) {
        wlr_scene_node_set_enabled(&v->border[i]->node, bw > 0);
        wlr_scene_rect_set_color(v->border[i], col);
    }
    if (bw > 0) {
        // top, bottom, left, right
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
    int bw = (v->fullscreen || v->override_redirect) ? 0 : v->server->theme.border_width;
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

static struct cruor_output *primary_output(struct cruor_server *server) {
    if (wl_list_empty(&server->outputs)) return NULL;
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        return out;
    }
    return NULL;
}

static void spawn_cmd(struct cruor_server *server, const char *cmd) {
    (void)server;
    if (!cmd || !*cmd) return;
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
        _exit(127);
    }
}

static void reload_theme(struct cruor_server *server) {
    cruor_theme_load(&server->theme);
    cruor_config_load(&server->config);
    server->col_bg = cruor_parse_hex(server->theme.bg_hex, 1.0f);
    server->col_active = cruor_parse_hex(server->theme.border_active_hex, 1.0f);
    server->col_inactive = cruor_parse_hex(server->theme.border_inactive_hex, 1.0f);

    struct cruor_keyboard *kb;
    wl_list_for_each(kb, &server->keyboards, link) {
        wlr_keyboard_set_repeat_info(kb->wlr_keyboard, server->config.repeat_rate, server->config.repeat_delay);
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

static void broadcast_ipc(struct cruor_server *server) {
    unsigned occ = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->mapped && !v->override_redirect && v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
            occ |= (1u << v->workspace);
        }
    }
    const char *mode = "TILE";
    const char *title = "";
    if (server->focused_view && server->focused_view->mapped) {
        mode = server->focused_view->floating ? "FLOAT" : (server->focused_view->fullscreen ? "FULL" : "TILE");
        title = view_title(server->focused_view);
    }
    char sanitized[160];
    size_t si = 0;
    for (size_t i = 0; title[i] && si < sizeof(sanitized) - 1; i++) {
        unsigned char c = (unsigned char)title[i];
        sanitized[si++] = (c < 0x20) ? ' ' : (char)c;
    }
    sanitized[si] = '\0';

    char buf[256];
    snprintf(buf, sizeof(buf), "STATE %d %u %s %s %s\n",
             server->current_ws + 1, occ, mode, server->theme.name, sanitized);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] >= 0) {
            send_ipc_line(server->ipc_clients[i], buf);
        }
    }
}

static void focus_next_on_ws(struct cruor_server *server, int dir) {
    struct cruor_view *candidates[128];
    int count = 0;
    int cur_idx = -1;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->mapped && !v->override_redirect && v->workspace == server->current_ws) {
            if (count < 128) {
                if (v == server->focused_view) cur_idx = count;
                candidates[count++] = v;
            }
        }
    }
    if (count == 0) {
        server->focused_view = NULL;
        broadcast_ipc(server);
        return;
    }
    int next = 0;
    if (cur_idx >= 0) {
        next = (cur_idx + dir + count) % count;
    }
    focus_view(candidates[next]);
}

static void focus_view(struct cruor_view *view) {
    if (!view) return;
    struct cruor_server *server = view->server;
    struct wlr_surface *surface = view_surface(view);
    if (!surface || !view->mapped) return;

    struct cruor_view *prev = server->focused_view;
    if (prev && prev != view) {
        view_set_activated(prev, false);
    }
    server->focused_view = view;
    update_view_borders(prev);
    update_view_borders(view);
    view_set_activated(view, true);

    if (view->floating || view->override_redirect) {
        wlr_scene_node_raise_to_top(&view->tree->node);
    }

    // Do not steal keyboard focus if an exclusive layer-shell surface (fuzzel) owns it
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

static void switch_workspace(struct cruor_server *server, int ws) {
    if (ws < 0 || ws >= NUM_WORKSPACES || ws == server->current_ws) return;
    server->current_ws = ws;
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        wlr_scene_node_set_enabled(&server->ws_trees[i]->node, i == ws);
    }
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->floating && v->mapped && !v->override_redirect) {
            wlr_scene_node_set_enabled(&v->tree->node, v->workspace == ws);
        }
    }

    server->focused_view = NULL;
    struct cruor_view *first_match = NULL;
    wl_list_for_each(v, &server->views, link) {
        if (v->mapped && !v->override_redirect && v->workspace == ws) {
            first_match = v;
            break;
        }
    }
    arrange_workspace(server);
    if (first_match) {
        focus_view(first_match);
    } else {
        wlr_seat_keyboard_clear_focus(server->seat);
        broadcast_ipc(server);
    }
}

static void move_focused_to_ws(struct cruor_server *server, int ws) {
    if (ws < 0 || ws >= NUM_WORKSPACES) return;
    struct cruor_view *v = server->focused_view;
    if (!v || v->override_redirect || v->workspace == ws) return;

    v->workspace = ws;
    if (!v->floating) {
        wlr_scene_node_reparent(&v->tree->node, server->ws_trees[ws]);
    } else {
        wlr_scene_node_set_enabled(&v->tree->node, ws == server->current_ws);
    }

    server->focused_view = NULL;
    struct cruor_view *fallback = NULL;
    struct cruor_view *it;
    wl_list_for_each(it, &server->views, link) {
        if (it->mapped && !it->override_redirect && it->workspace == server->current_ws) {
            fallback = it;
            break;
        }
    }
    arrange_workspace(server);
    if (fallback) {
        focus_view(fallback);
    } else {
        wlr_seat_keyboard_clear_focus(server->seat);
        broadcast_ipc(server);
    }
}

static void arrange_workspace(struct cruor_server *server) {
    struct cruor_output *out = primary_output(server);
    if (!out) return;

    int ow, oh;
    wlr_output_effective_resolution(out->wlr_output, &ow, &oh);

    struct wlr_box ob = {0};
    wlr_output_layout_get_box(out->server->output_layout, out->wlr_output, &ob);
    struct wlr_box area = out->usable_area;
    if (area.width <= 0 || area.height <= 0) {
        area = ob;
    }

    struct cruor_view *tiled[64];
    int n_tiled = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->mapped || v->override_redirect || v->workspace != server->current_ws) continue;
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

    int gap = server->theme.gap;
    int ux = area.x + gap;
    int uy = area.y + gap;
    int uw = area.width - 2 * gap;
    int uh = area.height - 2 * gap;
    if (uw < 64) uw = 64;
    if (uh < 64) uh = 64;

    if (n_tiled == 1) {
        view_configure_geom(tiled[0], ux, uy, uw, uh);
        return;
    }

    // Master-stack layout (55% / 45%)
    int master_w = (uw - gap) * 55 / 100;
    int stack_x = ux + master_w + gap;
    int stack_w = uw - master_w - gap;
    view_configure_geom(tiled[0], ux, uy, master_w, uh);

    int n_stack = n_tiled - 1;
    int total_stack_h = uh - gap * (n_stack - 1);
    int each_h = total_stack_h / n_stack;
    int y = uy;
    for (int i = 0; i < n_stack; i++) {
        int h = (i == n_stack - 1) ? (uy + uh - y) : each_h;
        view_configure_geom(tiled[i + 1], stack_x, y, stack_w, h);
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
    } else {
        wlr_scene_node_reparent(&v->tree->node, v->server->ws_trees[v->workspace]);
    }
    arrange_workspace(v->server);
    broadcast_ipc(v->server);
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

static void keyboard_handle_modifiers(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_keyboard *kb = wl_container_of(listener, kb, modifiers);
    wlr_seat_set_keyboard(kb->server->seat, kb->wlr_keyboard);
    wlr_seat_keyboard_notify_modifiers(kb->server->seat, &kb->wlr_keyboard->modifiers);
}

static void keyboard_handle_key(struct wl_listener *listener, void *data) {
    struct cruor_keyboard *kb = wl_container_of(listener, kb, key);
    struct cruor_server *server = kb->server;
    struct wlr_keyboard_key_event *ev = data;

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
    uint32_t mods = wlr_keyboard_get_modifiers(kb->wlr_keyboard);
    if (ev->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        const struct cruor_keybind *b = cruor_config_match_bind(
            &server->config, mods, syms, nsyms, base_syms, nbase, l0_syms, nl0);
        if (b) handled = run_action(server, b);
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

    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *keymap = xkb_keymap_new_from_names(ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
    wlr_keyboard_set_keymap(wlr_kb, keymap);
    xkb_keymap_unref(keymap);
    xkb_context_unref(ctx);
    wlr_keyboard_set_repeat_info(wlr_kb, server->config.repeat_rate, server->config.repeat_delay);

    kb->modifiers.notify = keyboard_handle_modifiers;
    wl_signal_add(&wlr_kb->events.modifiers, &kb->modifiers);
    kb->key.notify = keyboard_handle_key;
    wl_signal_add(&wlr_kb->events.key, &kb->key);
    kb->destroy.notify = keyboard_handle_destroy;
    wl_signal_add(&dev->events.destroy, &kb->destroy);

    wlr_seat_set_keyboard(server->seat, wlr_kb);
    wl_list_insert(&server->keyboards, &kb->link);
}

static void server_new_input(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_input);
    struct wlr_input_device *dev = data;
    if (dev->type == WLR_INPUT_DEVICE_KEYBOARD) {
        server_new_keyboard(server, dev);
    } else if (dev->type == WLR_INPUT_DEVICE_POINTER) {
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

static void process_cursor_motion(struct cruor_server *server, uint32_t time_msec) {
    if (server->cursor_mode == CURSOR_MOVE && server->grabbed_view) {
        struct cruor_view *v = server->grabbed_view;
        if (!v->floating) toggle_view_floating(v);
        int nx = (int)(server->cursor->x - server->grab_x);
        int ny = (int)(server->cursor->y - server->grab_y);
        v->float_geom.x = nx;
        v->float_geom.y = ny;
        view_configure_geom(v, nx, ny, v->float_geom.width, v->float_geom.height);
        return;
    }
    if (server->cursor_mode == CURSOR_RESIZE && server->grabbed_view) {
        struct cruor_view *v = server->grabbed_view;
        if (!v->floating) toggle_view_floating(v);
        double dx = server->cursor->x - server->grab_x;
        double dy = server->cursor->y - server->grab_y;
        struct wlr_box nb = server->grab_geobox;
        if (server->resize_edges & WLR_EDGE_TOP) { nb.y += (int)dy; nb.height -= (int)dy; }
        if (server->resize_edges & WLR_EDGE_BOTTOM) { nb.height += (int)dy; }
        if (server->resize_edges & WLR_EDGE_LEFT) { nb.x += (int)dx; nb.width -= (int)dx; }
        if (server->resize_edges & WLR_EDGE_RIGHT) { nb.width += (int)dx; }
        if (nb.width < 160) nb.width = 160;
        if (nb.height < 120) nb.height = 120;
        v->float_geom = nb;
        view_configure_geom(v, nb.x, nb.y, nb.width, nb.height);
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
    if (server->config.focus_follows_mouse && view && !view->override_redirect && view != server->focused_view) {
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
    wlr_cursor_move(server->cursor, &ev->pointer->base, ev->delta_x, ev->delta_y);
    process_cursor_motion(server, ev->time_msec);
}

static void server_cursor_motion_absolute(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_motion_absolute);
    struct wlr_pointer_motion_absolute_event *ev = data;
    wlr_cursor_warp_absolute(server->cursor, &ev->pointer->base, ev->x, ev->y);
    process_cursor_motion(server, ev->time_msec);
}

static void begin_interactive(struct cruor_view *v, enum cursor_mode mode, uint32_t edges) {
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

static void server_cursor_button(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_button);
    struct wlr_pointer_button_event *ev = data;

    if (ev->state == WL_POINTER_BUTTON_STATE_RELEASED) {
        reset_cursor_mode(server);
        wlr_seat_pointer_notify_button(server->seat, ev->time_msec, ev->button, ev->state);
        return;
    }

    double sx = 0, sy = 0;
    struct cruor_view *view = NULL;
    struct cruor_layer *layer = NULL;
    struct wlr_surface *surface = NULL;
    desktop_at(server, server->cursor->x, server->cursor->y, &view, &layer, &surface, &sx, &sy);

    if (view && !view->override_redirect) {
        focus_view(view);
        struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
        uint32_t mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;
        if (mods & server->config.main_mod) {
            if (ev->button == 272) { // BTN_LEFT
                begin_interactive(view, CURSOR_MOVE, 0);
                return;
            } else if (ev->button == 273) { // BTN_RIGHT
                begin_interactive(view, CURSOR_RESIZE, WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT);
                return;
            }
        }
    }
    wlr_seat_pointer_notify_button(server->seat, ev->time_msec, ev->button, ev->state);
}

static void server_cursor_axis(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_axis);
    struct wlr_pointer_axis_event *ev = data;
    wlr_seat_pointer_notify_axis(server->seat, ev->time_msec, ev->orientation,
        ev->delta, ev->delta_discrete, ev->source, ev->relative_direction);
}

static void server_cursor_frame(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, cursor_frame);
    wlr_seat_pointer_notify_frame(server->seat);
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
    arrange_output(out);
}

static void output_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_output *out = wl_container_of(listener, out, destroy);
    if (out->bg_rect) wlr_scene_node_destroy(&out->bg_rect->node);
    wl_list_remove(&out->frame.link);
    wl_list_remove(&out->request_state.link);
    wl_list_remove(&out->destroy.link);
    wl_list_remove(&out->link);
    free(out);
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
    wlr_output_commit_state(wlr_out, &state);
    wlr_output_state_finish(&state);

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

    struct wlr_output_layout_output *lo = wlr_output_layout_add_auto(server->output_layout, wlr_out);
    struct wlr_scene_output *so = wlr_scene_output_create(server->scene, wlr_out);
    wlr_scene_output_layout_add_output(server->scene_layout, lo, so);

    int ow, oh;
    wlr_output_effective_resolution(wlr_out, &ow, &oh);
    out->bg_rect = wlr_scene_rect_create(server->bg_tree, ow, oh, (const float *)&server->col_bg);
    out->usable_area = (struct wlr_box){0, 0, ow, oh};
    arrange_output(out);
}

// ---------- XDG toplevel & decorations ----------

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
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v == v->server->focused_view) v->server->focused_view = NULL;
    wl_list_remove(&v->link);
    if (v->tree) wlr_scene_node_destroy(&v->tree->node);
    free(v);
}

static void xdg_toplevel_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, map);
    v->mapped = true;
    arrange_workspace(v->server);
    focus_view(v);
}

static void xdg_toplevel_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, unmap);
    v->mapped = false;
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        focus_next_on_ws(v->server, 1);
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

static void xdg_popup_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_popup *p = wl_container_of(listener, p, commit);
    if (p->xdg_popup->base->initial_commit) {
        wlr_xdg_surface_schedule_configure(p->xdg_popup->base);
    }
}

static void xdg_popup_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_popup *p = wl_container_of(listener, p, destroy);
    wl_list_remove(&p->commit.link);
    wl_list_remove(&p->destroy.link);
    free(p);
}

static void server_new_xdg_popup(struct wl_listener *listener, void *data) {
    (void)listener;
    struct wlr_xdg_popup *popup = data;
    struct cruor_popup *p = calloc(1, sizeof(*p));
    p->xdg_popup = popup;
    if (popup->parent) {
        struct wlr_xdg_surface *parent = wlr_xdg_surface_try_from_wlr_surface(popup->parent);
        if (parent && parent->data) {
            popup->base->data = wlr_scene_xdg_surface_create(parent->data, popup->base);
        }
    }
    p->commit.notify = xdg_popup_commit;
    wl_signal_add(&popup->base->surface->events.commit, &p->commit);
    p->destroy.notify = xdg_popup_destroy;
    wl_signal_add(&popup->events.destroy, &p->destroy);
}

struct deco_ctx {
    struct wlr_xdg_toplevel_decoration_v1 *deco;
    struct wl_listener req;
    struct wl_listener destroy;
};

static void deco_req_mode(struct wl_listener *listener, void *data) {
    (void)data;
    struct deco_ctx *ctx = wl_container_of(listener, ctx, req);
    if (ctx->deco->toplevel->base->initialized) {
        wlr_xdg_toplevel_decoration_v1_set_mode(ctx->deco, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
}

static void deco_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct deco_ctx *ctx = wl_container_of(listener, ctx, destroy);
    wl_list_remove(&ctx->req.link);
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
    ctx->destroy.notify = deco_destroy;
    wl_signal_add(&deco->events.destroy, &ctx->destroy);
}

// ---------- wlr-layer-shell (cruorbar & fuzzel) ----------

static void layer_handle_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, map);
    l->mapped = true;
    struct cruor_output *out;
    wl_list_for_each(out, &l->server->outputs, link) {
        if (out->wlr_output == l->layer_surface->output) arrange_output(out);
    }
    if (l->layer_surface->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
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
    if (l->server->focused_view) {
        struct cruor_view *fv = l->server->focused_view;
        l->server->focused_view = NULL;
        focus_view(fv);
    } else {
        focus_next_on_ws(l->server, 1);
    }
}

static void layer_handle_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, surface_commit);
    if (!l->layer_surface->initialized) return;
    if (l->layer_surface->initial_commit || l->layer_surface->current.committed) {
        wlr_scene_node_reparent(&l->scene_layer->tree->node,
            layer_parent(l->server, l->layer_surface->current.layer));
        struct cruor_output *out;
        wl_list_for_each(out, &l->server->outputs, link) {
            if (out->wlr_output == l->layer_surface->output) arrange_output(out);
        }
    }
}

static void layer_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, destroy);
    wl_list_remove(&l->map.link);
    wl_list_remove(&l->unmap.link);
    wl_list_remove(&l->surface_commit.link);
    wl_list_remove(&l->destroy.link);
    wl_list_remove(&l->link);
    free(l);
}

static void server_new_layer_surface(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_layer_surface);
    struct wlr_layer_surface_v1 *ls = data;
    if (!ls->output) {
        struct cruor_output *out = primary_output(server);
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
    l->destroy.notify = layer_handle_destroy;
    wl_signal_add(&ls->events.destroy, &l->destroy);
}

// ---------- XWayland ----------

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
    v->float_geom = (struct wlr_box){v->xwl->x > 0 ? v->xwl->x : 80, v->xwl->y > 0 ? v->xwl->y : 80,
        v->xwl->width > 64 ? v->xwl->width + 2 * v->server->theme.border_width : 600,
        v->xwl->height > 64 ? v->xwl->height + 2 * v->server->theme.border_width : 420};
    arrange_workspace(v->server);
    focus_view(v);
}

static void xwl_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, unmap);
    v->mapped = false;
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        focus_next_on_ws(v->server, 1);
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
        wlr_xwayland_surface_configure(v->xwl, ev->x, ev->y, ev->width, ev->height);
        if (v->mapped) {
            v->float_geom = (struct wlr_box){ev->x, ev->y, ev->width, ev->height};
            wlr_scene_node_set_position(&v->tree->node, ev->x, ev->y);
        }
    } else {
        view_configure_geom(v, v->geom.x, v->geom.y, v->geom.width, v->geom.height);
    }
}

static void xwl_req_activate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_activate);
    if (v->mapped && !v->override_redirect) {
        if (v->workspace != v->server->current_ws) switch_workspace(v->server, v->workspace);
        focus_view(v);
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

// ---------- UNIX IPC socket ----------

static void handle_ipc_cmd(struct cruor_server *server, const char *line) {
    if (strncmp(line, "ws ", 3) == 0) {
        int n = atoi(line + 3);
        if (n >= 1 && n <= NUM_WORKSPACES) switch_workspace(server, n - 1);
    } else if (strncmp(line, "spawn ", 6) == 0) {
        spawn_cmd(server, line + 6);
    } else if (strcmp(line, "reload") == 0) {
        reload_theme(server);
    } else if (strcmp(line, "toggle_float") == 0) {
        toggle_view_floating(server->focused_view);
    } else if (strcmp(line, "quit") == 0) {
        wl_display_terminate(server->wl_display);
    }
}

static int ipc_client_event(int fd, uint32_t mask, void *data) {
    struct cruor_server *server = data;
    int slot = -1;
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] == fd) { slot = i; break; }
    }
    if (slot < 0) return 0;

    if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) {
        wl_event_source_remove(server->ipc_client_srcs[slot]);
        server->ipc_client_srcs[slot] = NULL;
        close(fd);
        server->ipc_clients[slot] = -1;
        return 0;
    }

    char buf[512];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0) {
        wl_event_source_remove(server->ipc_client_srcs[slot]);
        server->ipc_client_srcs[slot] = NULL;
        close(fd);
        server->ipc_clients[slot] = -1;
        return 0;
    }
    buf[n] = '\0';
    char *p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        size_t len = strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ')) p[--len] = '\0';
        if (*p) handle_ipc_cmd(server, p);
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

static int ipc_accept_event(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct cruor_server *server = data;
    int cfd = accept(fd, NULL, NULL);
    if (cfd < 0) return 0;
    fcntl(cfd, F_SETFD, FD_CLOEXEC);
    fcntl(cfd, F_SETFL, O_NONBLOCK);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] < 0) {
            server->ipc_clients[i] = cfd;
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
    if (!runtime || !*runtime) runtime = "/tmp";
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
        server->ipc_fd = fd;
        server->ipc_listen_src = wl_event_loop_add_fd(
            server->event_loop, fd, WL_EVENT_READABLE, ipc_accept_event, server);
        setenv("CRUORWM_SOCK", server->ipc_path, 1);
    } else {
        close(fd);
        server->ipc_fd = -1;
    }
}

static int handle_sigchld(int sig, void *data) {
    (void)sig; (void)data;
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
    return 0;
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
    server.col_bg = cruor_parse_hex(server.theme.bg_hex, 1.0f);
    server.col_active = cruor_parse_hex(server.theme.border_active_hex, 1.0f);
    server.col_inactive = cruor_parse_hex(server.theme.border_inactive_hex, 1.0f);

    server.wl_display = wl_display_create();
    server.event_loop = wl_display_get_event_loop(server.wl_display);
    server.backend = wlr_backend_autocreate(server.event_loop, NULL);
    if (!server.backend) return 1;

    server.renderer = wlr_renderer_autocreate(server.backend);
    if (!server.renderer) return 1;
    wlr_renderer_init_wl_display(server.renderer, server.wl_display);

    server.allocator = wlr_allocator_autocreate(server.backend, server.renderer);
    if (!server.allocator) return 1;

    server.compositor = wlr_compositor_create(server.wl_display, 5, server.renderer);
    wlr_subcompositor_create(server.wl_display);
    wlr_data_device_manager_create(server.wl_display);

    server.output_layout = wlr_output_layout_create(server.wl_display);
    wl_list_init(&server.outputs);
    server.new_output.notify = server_new_output;
    wl_signal_add(&server.backend->events.new_output, &server.new_output);

    server.scene = wlr_scene_create();
    server.scene_layout = wlr_scene_attach_output_layout(server.scene, server.output_layout);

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

    wl_list_init(&server.views);
    server.xdg_shell = wlr_xdg_shell_create(server.wl_display, 3);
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
    server.cursor_mgr = wlr_xcursor_manager_create(NULL, 24);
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

    server.sig_chld = wl_event_loop_add_signal(server.event_loop, SIGCHLD, handle_sigchld, &server);
    server.sig_hup = wl_event_loop_add_signal(server.event_loop, SIGHUP, handle_sighup, &server);
    server.sig_term = wl_event_loop_add_signal(server.event_loop, SIGTERM, handle_sigterm, &server);
    init_ipc(&server);

    const char *socket = wl_display_add_socket_auto(server.wl_display);
    if (!socket) return 1;
    if (!wlr_backend_start(server.backend)) return 1;

    setenv("WAYLAND_DISPLAY", socket, 1);
    wlr_log(WLR_INFO, "cruorwm listening on WAYLAND_DISPLAY=%s", socket);
    if (startup_cmd) spawn_cmd(&server, startup_cmd);

    wl_display_run(server.wl_display);

    wl_display_destroy_clients(server.wl_display);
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
