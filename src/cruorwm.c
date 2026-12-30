#define _GNU_SOURCE

#include "theme.h"
#include "config.h"

#include <assert.h>
#include <cairo/cairo.h>
#include <ctype.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/session.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_ext_workspace_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_input_method_v2.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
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
#include <wlr/types/wlr_text_input_v3.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_xdg_toplevel_icon_v1.h>
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <xkbcommon/xkbcommon.h>

#ifdef HAVE_XWAYLAND
#include <wlr/xwayland/xwayland.h>
#endif

#ifdef HAVE_LIBINPUT
#include <libinput.h>
#include <wlr/backend/libinput.h>
#endif

#define NUM_WORKSPACES 6
#define MAX_IPC_CLIENTS 32
#define IPC_BUF_CAP 1024
#define MAX_IPC_OUTBUF (256 * 1024)
#define CRUOR_TITLEBAR_H 26
#define CRUOR_BTN_W 28

enum cursor_mode {
    CURSOR_PASSTHROUGH,
    CURSOR_MOVE,
    CURSOR_RESIZE,
    CURSOR_SPLIT_RESIZE,
};

enum ws_mode {
    WS_MODE_TILE = 0,
    WS_MODE_FLOAT = 1,
};

enum node_tag_type {
    NODE_VIEW = 1,
    NODE_LAYER = 2,
};

struct node_tag {
    enum node_tag_type type;
    void *ptr;
};

struct cruor_cairo_buf {
    struct wlr_buffer base;
    cairo_surface_t *surf;
    void *data;
    size_t stride;
};

struct cruor_server;

struct cruor_output {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_output *wlr_output;
    struct wlr_scene_rect *bg_rect;
    struct wlr_scene_buffer *bg_buf;
    struct wlr_scene_rect *lock_bg;
    struct wlr_scene_tree *ws_trees[NUM_WORKSPACES];
    struct wlr_box usable_area;

    int current_ws;
    enum ws_mode ws_modes[NUM_WORKSPACES];
    float ws_master_ratio[NUM_WORKSPACES];
    unsigned urgent_mask;

    struct wlr_ext_workspace_group_handle_v1 *ws_group;
    struct wlr_ext_workspace_handle_v1 *ws_handles[NUM_WORKSPACES];

    struct wlr_buffer *wall_buf;
    int wall_w, wall_h;
    float wall_scale;
    char wall_path[256];
    char wall_mode[16];
    struct timespec wall_mtime;
    off_t wall_size;
    ino_t wall_ino;

    struct wl_listener frame;
    struct wl_listener request_state;
    struct wl_listener destroy;
};

struct deco_ctx;

struct cruor_view {
    struct wl_list link;
    struct wl_list mru_link;
    struct cruor_server *server;
    struct cruor_output *output;

    bool is_xwayland;
    union {
        struct wlr_xdg_toplevel *xdg;
#ifdef HAVE_XWAYLAND
        struct wlr_xwayland_surface *xwl;
#endif
    };

    struct wlr_scene_tree *tree;
    struct wlr_scene_tree *content;
    struct wlr_scene_tree *popup_tree;
    struct wlr_scene_rect *border[4];
    struct wlr_scene_buffer *titlebar_buf;
    struct wlr_buffer *tb_wbuf;
    int tb_w;
    float tb_scale;
    bool tb_active;
    bool tb_max;
    unsigned tb_theme_rev;
    char *tb_title;
    struct node_tag tag;

    struct deco_ctx *deco_ctx;
    bool has_ssd_deco;

    struct wlr_foreign_toplevel_handle_v1 *foreign;
    struct wl_listener ft_activate;
    struct wl_listener ft_fullscreen;
    struct wl_listener ft_close;

    struct cruor_view *swallowed_parent;
    struct cruor_view *swallowed_by;

    int workspace;
    bool mapped;
    bool floating;
    bool auto_floated;
    bool user_tiled;
    bool maximized;
    bool fullscreen;
    bool minimized;
    bool no_border;
    bool rules_applied;
    bool has_ws_rule;
    bool has_float_rule;
    bool xwl_surface_bound;
    bool override_redirect;
    int last_geo_x, last_geo_y;
    int last_geo_w, last_geo_h;
    int frame_w, frame_h;
    struct wlr_box geom;
    struct wlr_box float_geom;
    struct wlr_box restore_geom;

    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener commit;
    struct wl_listener destroy;
    struct wl_listener request_move;
    struct wl_listener request_resize;
    struct wl_listener request_maximize;
    struct wl_listener request_fullscreen;
    struct wl_listener set_title;
    struct wl_listener set_app_id;

#ifdef HAVE_XWAYLAND
    struct wl_listener associate;
    struct wl_listener dissociate;
    struct wl_listener request_configure;
    struct wl_listener request_activate;
    struct wl_listener set_class;
    struct wl_listener set_hints;
    struct wl_listener set_size_hints;
    struct wl_listener set_window_type;
    struct wl_listener content_destroy;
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
    bool focused;
    struct wl_listener commit;
    struct wl_listener destroy;
    struct wl_listener scene_destroy;
};

struct cruor_text_input {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_text_input_v3 *ti;
    struct wl_listener enable;
    struct wl_listener commit;
    struct wl_listener disable;
    struct wl_listener destroy;
};

struct cruor_idle_inhibitor {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_idle_inhibitor_v1 *inhibitor;
    struct wl_listener destroy;
};

struct cruor_keyboard {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_keyboard *wlr_keyboard;
    bool is_virtual;
    uint32_t consumed_keys[16];
    int n_consumed_keys;
    struct wl_listener modifiers;
    struct wl_listener key;
    struct wl_listener destroy;
};

struct cruor_pointer_dev {
    struct wl_list link;
    struct cruor_server *server;
    struct wlr_input_device *dev;
    struct wl_listener destroy;
};

struct cruor_server {
    struct wl_display *wl_display;
    struct wl_event_loop *event_loop;
    struct wlr_backend *backend;
    struct wlr_session *session;
    struct wlr_renderer *renderer;
    struct wlr_allocator *allocator;
    struct wlr_compositor *compositor;
    struct wlr_scene *scene;
    struct wlr_scene_output_layout *scene_layout;

    struct wlr_scene_tree *bg_tree;
    struct wlr_scene_tree *layer_bg;
    struct wlr_scene_tree *layer_bottom;
    struct wlr_scene_tree *tiled_tree;
    struct wlr_scene_tree *float_tree;
    struct wlr_scene_tree *layer_top;
    struct wlr_scene_tree *fullscreen_tree;
    struct wlr_scene_tree *popup_tree;
    struct wlr_scene_tree *layer_overlay;
    struct wlr_scene_tree *lock_tree;

    struct wlr_buffer *wallpaper_buf;
    int wallpaper_w, wallpaper_h;
    char wallpaper_path[256];
    char wallpaper_mode[16];
    bool wall_ipc_override;
    bool wall_out_ipc_override;
    struct timespec wallpaper_mtime;
    off_t wallpaper_size;
    ino_t wallpaper_ino;

    struct wlr_xdg_shell *xdg_shell;
    struct wl_listener new_xdg_toplevel;
    struct wl_listener new_xdg_popup;

    struct wlr_xdg_decoration_manager_v1 *xdg_deco;
    struct wl_listener new_xdg_deco;

    struct wlr_xdg_activation_v1 *xdg_activation;
    struct wl_listener xdg_activation_req;

    struct wlr_cursor_shape_manager_v1 *cursor_shape_mgr;
    struct wl_listener cursor_shape_req;

    struct wlr_foreign_toplevel_manager_v1 *foreign_toplevel_mgr;

    struct wlr_ext_workspace_manager_v1 *ext_ws_mgr;
    struct wl_listener ext_ws_commit;

    struct wlr_text_input_manager_v3 *ti_mgr;
    struct wl_listener xdg_set_icon;
    struct wl_listener new_ti;
    struct wl_list text_inputs;
    struct cruor_text_input *active_ti;

    struct wlr_input_method_manager_v2 *im_mgr;
    struct wl_listener new_im;
    struct wlr_input_method_v2 *active_im;
    struct wl_listener im_commit;
    struct wl_listener im_destroy;

    struct wlr_virtual_pointer_manager_v1 *vptr_mgr;
    struct wl_listener new_vptr;
    struct wlr_virtual_keyboard_manager_v1 *vkb_mgr;
    struct wl_listener new_vkb;
    struct wlr_screencopy_manager_v1 *screencopy_mgr;
    struct wlr_data_control_manager_v1 *data_ctl_mgr;
    struct wlr_ext_data_control_manager_v1 *ext_data_ctl_mgr;

    struct wlr_layer_shell_v1 *layer_shell;
    struct wl_listener new_layer_surface;
    struct wl_list layers;

    struct wlr_output_manager_v1 *output_mgr;
    struct wl_listener output_mgr_apply;
    struct wl_listener output_mgr_test;

    struct wlr_output_power_manager_v1 *power_mgr;
    struct wl_listener power_set_mode;

    struct wlr_session_lock_manager_v1 *lock_mgr;
    struct wlr_session_lock_v1 *cur_lock;
    bool lock_listeners_active;
    struct wl_listener new_lock;
    struct wl_listener lock_new_surface;
    struct wl_listener lock_unlock;
    struct wl_listener lock_destroy;
    struct wl_list lock_surfaces;
    bool locked;
    bool lock_sent;
    bool shutting_down;

    struct wlr_idle_notifier_v1 *idle_notifier;
    struct wlr_idle_inhibit_manager_v1 *idle_inhibit_mgr;
    struct wl_listener new_idle_inhibitor;
    struct wl_list idle_inhibitors;
    struct wlr_tearing_control_manager_v1 *tearing_mgr;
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
    struct wl_list mru_views;
    struct cruor_view *focused_view;
    struct cruor_output *active_out;
    enum cruor_ws_mode prev_default_mode;
    int float_cascade;
    float master_ratio;
    int nmaster;
    int64_t last_motion_cfg_ms;
    int64_t last_tb_click_ms;
    double last_tb_click_x;
    double last_tb_click_y;
    struct cruor_view *last_tb_click_view;
    bool wm_cursor_active;
    unsigned theme_rev;
    PangoFontDescription *tb_font;

    struct wlr_cursor *cursor;
    struct wlr_xcursor_manager *cursor_mgr;
    struct wl_listener cursor_motion;
    struct wl_listener cursor_motion_absolute;
    struct wl_listener cursor_button;
    struct wl_listener cursor_axis;
    struct wl_listener cursor_frame;
    uint32_t consumed_btns[16];
    int n_consumed_btns;

    struct wlr_seat *seat;
    struct wl_listener new_input;
    struct wl_listener request_cursor;
    struct wl_listener pointer_focus_change;
    struct wl_listener request_set_selection;
    struct wl_listener request_set_primary_selection;
    struct wl_list keyboards;
    struct wl_list pointer_devs;

    enum cursor_mode cursor_mode;
    struct cruor_view *grabbed_view;
    struct cruor_output *split_out;
    int split_ux;
    int split_avail_w;
    int split_gap;
    double grab_x, grab_y;
    struct wlr_box grab_geobox;
    uint32_t resize_edges;

    struct wlr_output_layout *output_layout;
    struct wl_list outputs;
    struct wl_listener new_output;

    struct cruor_theme theme;
    struct cruor_config config;
    char prev_kb_layout[64];
    char prev_kb_options[128];
    int64_t last_lock_respawn_ms;
    int lock_respawn_attempts;
    struct wl_event_source *lock_respawn_timer;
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
    bool ipc_discard[MAX_IPC_CLIENTS];
    char *ipc_outbuf[MAX_IPC_CLIENTS];
    size_t ipc_outlen[MAX_IPC_CLIENTS];
    size_t ipc_outoff[MAX_IPC_CLIENTS];
    size_t ipc_outcap[MAX_IPC_CLIENTS];

    struct wl_event_source *sig_hup;
    struct wl_event_source *sig_term;
};

static void arrange_output_views(struct cruor_output *out);
static void arrange_output(struct cruor_output *output);
static void focus_view(struct cruor_view *view);
static void broadcast_ipc(struct cruor_server *server);
static void process_cursor_motion(struct cruor_server *server, uint32_t time_msec);
static void send_ipc_line(struct cruor_server *server, int fd, const char *line);
static void update_output_manager_config(struct cruor_server *server);
static void sync_ext_workspaces(struct cruor_output *out);
static void deactivate_constraint(struct cruor_server *server);
static void maybe_activate_constraint(struct cruor_server *server);
static void update_ime_focus(struct cruor_server *server, struct wlr_surface *surface);
static void update_idle_inhibitors(struct cruor_server *server);
static struct cruor_view *find_view_by_surface(struct cruor_server *server, struct wlr_surface *surface);
static struct cruor_output *active_output(struct cruor_server *server);
static bool view_is_floating(const struct cruor_view *v);
static bool view_has_titlebar(const struct cruor_view *v);
static int view_border_width(const struct cruor_view *v);
static void update_view_frame(struct cruor_view *v);
static void view_configure_geom(struct cruor_view *v, int x, int y, int w, int h);
static void close_view(struct cruor_view *v);
static void toggle_view_maximize(struct cruor_view *v);
static void sync_view_popup_tree(struct cruor_view *v);
static void sync_view_layer(struct cruor_view *v);
static void reconfigure_lock_surfaces(struct cruor_server *server);
static struct cruor_output *output_at_point(struct cruor_server *server, double lx, double ly);
static void format_state_line(struct cruor_server *server, char *buf, size_t cap);
static void format_outstate_line(struct cruor_output *out, char *buf, size_t cap);

static int64_t now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static const char *ws_mode_name(enum ws_mode m) {
    return (m == WS_MODE_FLOAT) ? "float" : "tile";
}

static bool view_is_floating(const struct cruor_view *v) {
    if (!v) return false;
    if (v->floating || v->auto_floated) return true;
    if (v->output && v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
        return v->output->ws_modes[v->workspace] == WS_MODE_FLOAT;
    }
    return false;
}

#ifdef HAVE_XWAYLAND
static bool xwl_is_steam_helper(const struct wlr_xwayland_surface *xwl);
#endif

static bool view_has_titlebar(const struct cruor_view *v) {
    if (!v || v->override_redirect || v->fullscreen || v->no_border) return false;
    if (!view_is_floating(v)) return false;
    if (v->is_xwayland) {
#ifdef HAVE_XWAYLAND
        if (!v->xwl) return false;
        if (v->xwl->decorations & (WLR_XWAYLAND_SURFACE_DECORATIONS_NO_TITLE | WLR_XWAYLAND_SURFACE_DECORATIONS_NO_BORDER)) return false;
        if (xwl_is_steam_helper(v->xwl)) return false;
        return true;
#else
        return false;
#endif
    }
    return v->has_ssd_deco;
}

static void view_size_hints(const struct cruor_view *v, int *min_w, int *min_h, int *max_w, int *max_h) {
    if (min_w) *min_w = 0;
    if (min_h) *min_h = 0;
    if (max_w) *max_w = 0;
    if (max_h) *max_h = 0;
    if (!v) return;
    if (!v->is_xwayland && v->xdg) {
        if (min_w) *min_w = v->xdg->current.min_width;
        if (min_h) *min_h = v->xdg->current.min_height;
        if (max_w) *max_w = v->xdg->current.max_width;
        if (max_h) *max_h = v->xdg->current.max_height;
    }
#ifdef HAVE_XWAYLAND
    else if (v->is_xwayland && v->xwl && v->xwl->size_hints) {
        const xcb_size_hints_t *sh = v->xwl->size_hints;
        if (sh->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) {
            if (min_w && sh->min_width > 0) *min_w = sh->min_width;
            if (min_h && sh->min_height > 0) *min_h = sh->min_height;
        }
        if (sh->flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE) {
            if (max_w && sh->max_width > 0) *max_w = sh->max_width;
            if (max_h && sh->max_height > 0) *max_h = sh->max_height;
        }
    }
#endif
}

static void view_content_origin(const struct cruor_view *v, int *gx, int *gy) {
    *gx = 0;
    *gy = 0;
    if (v && !v->is_xwayland && v->xdg && v->xdg->base) {
        *gx = v->xdg->base->geometry.x;
        *gy = v->xdg->base->geometry.y;
    }
}

static void clamp_float_geom(struct cruor_view *v, struct wlr_box *box) {
    if (!v || !box) return;
    int bw = view_border_width(v);
    int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
    int min_w = 0, min_h = 0, max_w = 0, max_h = 0;
    view_size_hints(v, &min_w, &min_h, &max_w, &max_h);

    int cw = box->width - 2 * bw;
    int ch = box->height - 2 * bw - th;
    if (cw < 160) cw = 160;
    if (ch < 100) ch = 100;
    if (min_w > 0 && cw < min_w) cw = min_w;
    if (min_h > 0 && ch < min_h) ch = min_h;
    if (max_w > 0 && cw > max_w) cw = max_w;
    if (max_h > 0 && ch > max_h) ch = max_h;

    struct cruor_output *out = v->output ? v->output : active_output(v->server);
    if (out && out->usable_area.width > 0 && out->usable_area.height > 0) {
        int max_fw = out->usable_area.width;
        int max_fh = out->usable_area.height;
        if (cw + 2 * bw > max_fw && (min_w == 0 || max_fw - 2 * bw >= min_w)) {
            cw = max_fw - 2 * bw;
        }
        if (ch + 2 * bw + th > max_fh && (min_h == 0 || max_fh - 2 * bw - th >= min_h)) {
            ch = max_fh - 2 * bw - th;
        }
        if (cw < 64) cw = 64;
        if (ch < 48) ch = 48;
    }
    box->width = cw + 2 * bw;
    box->height = ch + 2 * bw + th;

    if (out && out->usable_area.width > 0 && out->usable_area.height > 0) {
        struct wlr_box a = out->usable_area;
        if (box->width <= a.width) {
            if (box->x + box->width > a.x + a.width) box->x = a.x + a.width - box->width;
            if (box->x < a.x) box->x = a.x;
        } else {
            box->x = a.x;
        }
        if (box->height <= a.height) {
            if (box->y + box->height > a.y + a.height) box->y = a.y + a.height - box->height;
            if (box->y < a.y) box->y = a.y;
        } else {
            box->y = a.y;
        }
    }
}

static void init_float_geom(struct cruor_view *v, int hint_w, int hint_h, bool center) {
    struct cruor_output *out = v->output ? v->output : active_output(v->server);
    struct wlr_box a = (out && out->usable_area.width > 0)
        ? out->usable_area
        : (struct wlr_box){0, 0, 1280, 720};
    int bw = view_border_width(v);
    int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;

    int fw = hint_w > 120 ? hint_w : (a.width * 3 / 5);
    int fh = hint_h > 80 ? hint_h : (a.height * 3 / 5);
    if (fw > a.width - 32) fw = a.width - 32;
    if (fh > a.height - 32) fh = a.height - 32;
    if (fw < 240 + 2 * bw) fw = 240 + 2 * bw;
    if (fh < 160 + 2 * bw + th) fh = 160 + 2 * bw + th;

    struct wlr_box b = {0, 0, fw, fh};
    clamp_float_geom(v, &b);
    if (center) {
        b.x = a.x + (a.width - b.width) / 2;
        b.y = a.y + (a.height - b.height) / 2;
    } else {
        int step = (v->server->float_cascade++ % 8) * 28;
        b.x = a.x + (a.width - b.width) / 2 - 56 + step;
        b.y = a.y + (a.height - b.height) / 2 - 42 + step;
        if (b.x < a.x + 8) b.x = a.x + 8;
        if (b.y < a.y + 8) b.y = a.y + 8;
        if (b.x + b.width > a.x + a.width) b.x = a.x + a.width - b.width;
        if (b.y + b.height > a.y + a.height) b.y = a.y + a.height - b.height;
    }
    v->float_geom = b;
}

static void cairo_buf_destroy(struct wlr_buffer *wbuf) {
    struct cruor_cairo_buf *cb = wl_container_of(wbuf, cb, base);
    if (cb->surf) cairo_surface_destroy(cb->surf);
    free(cb);
}

static bool cairo_buf_begin_data_ptr_access(struct wlr_buffer *wbuf, uint32_t flags,
                                            void **data, uint32_t *format, size_t *stride) {
    if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) return false;
    struct cruor_cairo_buf *cb = wl_container_of(wbuf, cb, base);
    *data = cb->data;
    *format = DRM_FORMAT_ARGB8888;
    *stride = cb->stride;
    return true;
}

static void cairo_buf_end_data_ptr_access(struct wlr_buffer *wbuf) {
    (void)wbuf;
}

static const struct wlr_buffer_impl cairo_buf_impl = {
    .destroy = cairo_buf_destroy,
    .begin_data_ptr_access = cairo_buf_begin_data_ptr_access,
    .end_data_ptr_access = cairo_buf_end_data_ptr_access,
};

static bool png_check_ihdr(const char *path, int max_dim) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    unsigned char hdr[24];
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);
    if (n < 24) return false;
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (memcmp(hdr, sig, 8) != 0 || memcmp(hdr + 12, "IHDR", 4) != 0) return false;
    uint32_t w = ((uint32_t)hdr[16] << 24) | ((uint32_t)hdr[17] << 16) |
                 ((uint32_t)hdr[18] << 8) | (uint32_t)hdr[19];
    uint32_t h = ((uint32_t)hdr[20] << 24) | ((uint32_t)hdr[21] << 16) |
                 ((uint32_t)hdr[22] << 8) | (uint32_t)hdr[23];
    return w > 0 && h > 0 && w <= (uint32_t)max_dim && h <= (uint32_t)max_dim;
}

static struct wlr_buffer *load_wallpaper_png(const char *path, int *out_w, int *out_h) {
    if (!path || !*path) return NULL;
    if (!png_check_ihdr(path, 8192)) return NULL;
    cairo_surface_t *raw = cairo_image_surface_create_from_png(path);
    if (!raw || cairo_surface_status(raw) != CAIRO_STATUS_SUCCESS) {
        if (raw) cairo_surface_destroy(raw);
        return NULL;
    }
    int w = cairo_image_surface_get_width(raw);
    int h = cairo_image_surface_get_height(raw);
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        cairo_surface_destroy(raw);
        return NULL;
    }
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (!surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        if (surf) cairo_surface_destroy(surf);
        cairo_surface_destroy(raw);
        return NULL;
    }
    cairo_t *cr = cairo_create(surf);
    cairo_set_source_surface(cr, raw, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(raw);
    cairo_surface_flush(surf);

    struct cruor_cairo_buf *cb = calloc(1, sizeof(*cb));
    if (!cb) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cb->surf = surf;
    cb->data = cairo_image_surface_get_data(surf);
    cb->stride = (size_t)cairo_image_surface_get_stride(surf);
    wlr_buffer_init(&cb->base, &cairo_buf_impl, w, h);
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return &cb->base;
}

static struct wlr_buffer *render_tiled_wallpaper(const char *path, int out_w, int out_h, float scale) {
    if (!path || !*path || out_w <= 0 || out_h <= 0) return NULL;
    float eff = (scale >= 1.0f) ? scale : 1.0f;
    int pw = (int)ceilf((float)out_w * eff);
    int ph = (int)ceilf((float)out_h * eff);
    if (pw > 8192) pw = 8192;
    if (ph > 8192) ph = 8192;
    if (pw <= 0 || ph <= 0) return NULL;
    if (!png_check_ihdr(path, 8192)) return NULL;
    cairo_surface_t *raw = cairo_image_surface_create_from_png(path);
    if (!raw || cairo_surface_status(raw) != CAIRO_STATUS_SUCCESS) {
        if (raw) cairo_surface_destroy(raw);
        return NULL;
    }
    int w = cairo_image_surface_get_width(raw);
    int h = cairo_image_surface_get_height(raw);
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        cairo_surface_destroy(raw);
        return NULL;
    }
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (!surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        if (surf) cairo_surface_destroy(surf);
        cairo_surface_destroy(raw);
        return NULL;
    }
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, (double)pw / (double)out_w, (double)ph / (double)out_h);
    cairo_pattern_t *pat = cairo_pattern_create_for_surface(raw);
    cairo_pattern_set_extend(pat, CAIRO_EXTEND_REPEAT);
    cairo_set_source(cr, pat);
    cairo_paint(cr);
    cairo_pattern_destroy(pat);
    cairo_destroy(cr);
    cairo_surface_destroy(raw);
    cairo_surface_flush(surf);

    struct cruor_cairo_buf *cb = calloc(1, sizeof(*cb));
    if (!cb) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cb->surf = surf;
    cb->data = cairo_image_surface_get_data(surf);
    cb->stride = (size_t)cairo_image_surface_get_stride(surf);
    wlr_buffer_init(&cb->base, &cairo_buf_impl, pw, ph);
    return &cb->base;
}

static bool same_stat(const struct timespec *a, off_t sa, ino_t ia,
                      const struct timespec *b, off_t sb, ino_t ib) {
    return a->tv_sec == b->tv_sec && a->tv_nsec == b->tv_nsec && sa == sb && ia == ib;
}

static void resolve_output_wallpaper(struct cruor_output *out, const char **out_path, const char **out_mode) {
    struct cruor_server *server = out->server;
    for (int i = 0; i < server->theme.n_wall_outputs; i++) {
        if (strcmp(server->theme.wall_outputs[i].output, out->wlr_output->name) == 0) {
            *out_path = server->theme.wall_outputs[i].path;
            *out_mode = server->theme.wall_outputs[i].mode[0] ? server->theme.wall_outputs[i].mode : "fill";
            return;
        }
    }
    *out_path = server->theme.wallpaper;
    *out_mode = server->theme.wallpaper_mode[0] ? server->theme.wallpaper_mode : "fill";
}

static void apply_wallpaper_to_output(struct cruor_output *out) {
    struct cruor_server *server = out->server;
    struct wlr_box full = {0};
    wlr_output_layout_get_box(server->output_layout, out->wlr_output, &full);
    if (out->bg_rect) {
        wlr_scene_node_set_position(&out->bg_rect->node, full.x, full.y);
        wlr_scene_rect_set_size(out->bg_rect, full.width, full.height);
        wlr_scene_rect_set_color(out->bg_rect, (const float *)&server->col_bg);
    }

    const char *wpath = NULL;
    const char *wmode = "fill";
    resolve_output_wallpaper(out, &wpath, &wmode);

    struct wlr_buffer *buf = NULL;
    int bw = 0, bh = 0;
    struct stat sb = {0};
    struct timespec mt = {0};
    off_t fsz = 0;
    ino_t ino = 0;
    if (wpath && *wpath && stat(wpath, &sb) == 0) {
        mt = sb.st_mtim;
        fsz = sb.st_size;
        ino = sb.st_ino;
    }
    if (wpath && *wpath && full.width > 0 && full.height > 0) {
        if (strcmp(wmode, "tile") == 0) {
            float sc = out->wlr_output->scale >= 1.0f ? out->wlr_output->scale : 1.0f;
            int pw = (int)ceilf((float)full.width * sc);
            int ph = (int)ceilf((float)full.height * sc);
            if (pw > 8192) pw = 8192;
            if (ph > 8192) ph = 8192;
            if (strcmp(out->wall_path, wpath) != 0 || strcmp(out->wall_mode, "tile") != 0 ||
                out->wall_w != pw || out->wall_h != ph || fabsf(out->wall_scale - sc) > 0.01f ||
                !same_stat(&out->wall_mtime, out->wall_size, out->wall_ino, &mt, fsz, ino)) {
                if (out->wall_buf) { wlr_buffer_drop(out->wall_buf); out->wall_buf = NULL; }
                snprintf(out->wall_path, sizeof(out->wall_path), "%s", wpath);
                snprintf(out->wall_mode, sizeof(out->wall_mode), "tile");
                out->wall_mtime = mt;
                out->wall_size = fsz;
                out->wall_ino = ino;
                out->wall_buf = render_tiled_wallpaper(wpath, full.width, full.height, sc);
                out->wall_w = pw;
                out->wall_h = ph;
                out->wall_scale = sc;
            }
            buf = out->wall_buf;
            bw = out->wall_w;
            bh = out->wall_h;
        } else if (strcmp(wpath, server->wallpaper_path) == 0 && server->wallpaper_buf &&
                   same_stat(&server->wallpaper_mtime, server->wallpaper_size, server->wallpaper_ino, &mt, fsz, ino)) {
            buf = server->wallpaper_buf;
            bw = server->wallpaper_w;
            bh = server->wallpaper_h;
        } else {
            if (strcmp(out->wall_path, wpath) != 0 || strcmp(out->wall_mode, wmode) != 0 ||
                !same_stat(&out->wall_mtime, out->wall_size, out->wall_ino, &mt, fsz, ino)) {
                if (out->wall_buf) { wlr_buffer_drop(out->wall_buf); out->wall_buf = NULL; }
                snprintf(out->wall_path, sizeof(out->wall_path), "%s", wpath);
                snprintf(out->wall_mode, sizeof(out->wall_mode), "%s", wmode);
                out->wall_mtime = mt;
                out->wall_size = fsz;
                out->wall_ino = ino;
                out->wall_buf = load_wallpaper_png(wpath, &out->wall_w, &out->wall_h);
            }
            buf = out->wall_buf;
            bw = out->wall_w;
            bh = out->wall_h;
        }
    }

    if (!buf || bw <= 0 || bh <= 0 || full.width <= 0 || full.height <= 0) {
        if (out->bg_buf) {
            wlr_scene_node_destroy(&out->bg_buf->node);
            out->bg_buf = NULL;
        }
        return;
    }
    if (!out->bg_buf) {
        out->bg_buf = wlr_scene_buffer_create(server->bg_tree, buf);
    } else {
        wlr_scene_buffer_set_buffer(out->bg_buf, buf);
    }

    struct wlr_fbox src = {0, 0, (double)bw, (double)bh};
    int dx = full.x, dy = full.y, dw = full.width, dh = full.height;
    if (strcmp(wmode, "stretch") == 0 || strcmp(wmode, "tile") == 0) {
        /* use full box */
    } else if (strcmp(wmode, "fit") == 0) {
        double sx = (double)full.width / (double)bw;
        double sy = (double)full.height / (double)bh;
        double sc = (sx < sy) ? sx : sy;
        dw = (int)((double)bw * sc + 0.5);
        dh = (int)((double)bh * sc + 0.5);
        dx = full.x + (full.width - dw) / 2;
        dy = full.y + (full.height - dh) / 2;
    } else if (strcmp(wmode, "center") == 0) {
        int cw = bw < full.width ? bw : full.width;
        int ch = bh < full.height ? bh : full.height;
        src.x = (double)(bw - cw) * 0.5;
        src.y = (double)(bh - ch) * 0.5;
        src.width = (double)cw;
        src.height = (double)ch;
        dw = cw;
        dh = ch;
        dx = full.x + (full.width - dw) / 2;
        dy = full.y + (full.height - dh) / 2;
    } else {
        double sx = (double)bw / (double)full.width;
        double sy = (double)bh / (double)full.height;
        double sc = (sx < sy) ? sx : sy;
        double cw = (double)full.width * sc;
        double ch = (double)full.height * sc;
        src.x = ((double)bw - cw) * 0.5;
        src.y = ((double)bh - ch) * 0.5;
        src.width = cw;
        src.height = ch;
    }
    wlr_scene_buffer_set_source_box(out->bg_buf, &src);
    wlr_scene_buffer_set_dest_size(out->bg_buf, dw, dh);
    wlr_scene_node_set_position(&out->bg_buf->node, dx, dy);
    wlr_scene_node_raise_to_top(&out->bg_buf->node);
}

static void reload_wallpaper(struct cruor_server *server) {
    struct stat sb;
    struct timespec mt = {0};
    off_t fsize = 0;
    ino_t ino = 0;
    if (server->theme.wallpaper[0] && stat(server->theme.wallpaper, &sb) == 0) {
        mt = sb.st_mtim;
        fsize = sb.st_size;
        ino = sb.st_ino;
    }
    const char *mode = server->theme.wallpaper_mode[0] ? server->theme.wallpaper_mode : "fill";
    if (strcmp(server->wallpaper_path, server->theme.wallpaper) != 0 ||
        strcmp(server->wallpaper_mode, mode) != 0 ||
        !same_stat(&server->wallpaper_mtime, server->wallpaper_size, server->wallpaper_ino, &mt, fsize, ino)) {
        snprintf(server->wallpaper_path, sizeof(server->wallpaper_path), "%s", server->theme.wallpaper);
        snprintf(server->wallpaper_mode, sizeof(server->wallpaper_mode), "%s", mode);
        server->wallpaper_mtime = mt;
        server->wallpaper_size = fsize;
        server->wallpaper_ino = ino;
        if (server->wallpaper_buf) {
            wlr_buffer_drop(server->wallpaper_buf);
            server->wallpaper_buf = NULL;
            server->wallpaper_w = 0;
            server->wallpaper_h = 0;
        }
        if (server->wallpaper_path[0] && strcmp(server->wallpaper_mode, "tile") != 0) {
            server->wallpaper_buf = load_wallpaper_png(server->wallpaper_path,
                                                       &server->wallpaper_w, &server->wallpaper_h);
            if (!server->wallpaper_buf) {
                wlr_log(WLR_ERROR, "Failed to load wallpaper PNG: %s", server->wallpaper_path);
            }
        }
    }
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        apply_wallpaper_to_output(out);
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

static bool is_steam_game_id(const char *s) {
    if (!s || !*s) return false;
    return strncasecmp(s, "steam_app_", 10) == 0 ||
           strcasecmp(s, "steam_proton") == 0 ||
           strncasecmp(s, "steamgame", 9) == 0;
}

static bool is_generic_steam_title(const char *s) {
    if (!s || !*s) return true;
    return strncasecmp(s, "steam_app_", 10) == 0 ||
           strncasecmp(s, "steamgame", 9) == 0 ||
           strcasecmp(s, "steam_proton") == 0;
}

static void view_display_name(struct cruor_view *v, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    if (!v) return;

    const char *app = view_app_id(v);
    const char *inst = "";
#ifdef HAVE_XWAYLAND
    if (v->is_xwayland && v->xwl && v->xwl->instance) {
        inst = v->xwl->instance;
    }
#endif
    const char *raw = view_title(v);

    if (is_steam_game_id(app) || is_steam_game_id(inst)) {
        if (!is_generic_steam_title(raw)) {
            snprintf(buf, cap, "%s", raw);
        } else {
            snprintf(buf, cap, "Steam Game");
        }
        return;
    }

    if (raw && *raw && !is_generic_steam_title(raw)) {
        snprintf(buf, cap, "%s", raw);
        return;
    }

    if (app && *app) {
        static const struct {
            const char *needle;
            const char *label;
            bool exact;
        } app_map[] = {
            {"org.mozilla.firefox", "Firefox", false},
            {"firefox", "Firefox", false},
            {"librewolf", "LibreWolf", false},
            {"floorp", "Floorp", false},
            {"zen_browser", "Zen", false},
            {"zen-browser", "Zen", false},
            {"zen-alpha", "Zen", false},
            {"zen-beta", "Zen", false},
            {"zen", "Zen", true},
            {"ungoogled-chromium", "Chromium", false},
            {"chromium", "Chromium", false},
            {"google-chrome", "Chrome", false},
            {"rustchrome", "RustChrome", false},
            {"brave", "Brave", false},
            {"vivaldi", "Vivaldi", false},
            {"microsoft-edge", "Edge", false},
            {"telegram", "Telegram", false},
            {"materialgram", "Materialgram", false},
            {"vesktop", "Vesktop", false},
            {"discord", "Discord", false},
            {"spotifast", "Spotifast", false},
            {"spotify", "Spotify", false},
            {"yapfast", "Yapfast", false},
            {"oxigram", "Oxigram", false},
            {"assemblium", "Assemblium", false},
            {"steam", "Steam", true},
            {"com.valvesoftware.steam", "Steam", true},
            {"obsproject", "OBS", false},
            {"obs", "OBS", true},
            {"footclient", "foot", true},
            {"foot", "foot", true},
            {"vscodium", "VSCodium", false},
            {"codium", "VSCodium", false},
            {"code-oss", "VS Code", false},
            {"code", "VS Code", true},
            {"lutris", "Lutris", false},
            {"heroic", "Heroic", false},
            {"freesm", "Freesm", false},
            {"qbittorrent", "qBittorrent", false},
            {"mpv", "mpv", true},
            {"imv", "imv", true},
            {"swayimg", "swayimg", true},
            {"vlc", "VLC", true},
            {"zathura", "Zathura", true},
            {"pavucontrol", "pavucontrol", false},
        };
        for (size_t i = 0; i < sizeof(app_map) / sizeof(app_map[0]); i++) {
            bool hit = app_map[i].exact
                ? (strcasecmp(app, app_map[i].needle) == 0)
                : (strcasestr(app, app_map[i].needle) != NULL);
            if (hit) {
                snprintf(buf, cap, "%s", app_map[i].label);
                return;
            }
        }
        char tmp[160];
        snprintf(tmp, sizeof(tmp), "%s", app);
        size_t tlen = strlen(tmp);
        if (tlen > 8 && strcasecmp(tmp + tlen - 8, ".desktop") == 0) {
            tmp[tlen - 8] = '\0';
        }
        const char *dot = strrchr(tmp, '.');
        const char *clean = (dot && dot[1]) ? (dot + 1) : tmp;
        snprintf(buf, cap, "%s", clean);
        return;
    }

    if (raw && *raw) {
        snprintf(buf, cap, "%s", raw);
    }
}

static pid_t view_pid(struct cruor_view *v) {
    if (!v) return -1;
    if (!v->is_xwayland) {
        if (!v->xdg || !v->xdg->base || !v->xdg->base->surface) return -1;
        struct wl_client *client = wl_resource_get_client(v->xdg->base->surface->resource);
        if (!client) return -1;
        pid_t pid = -1;
        wl_client_get_credentials(client, &pid, NULL, NULL);
        return pid;
    }
#ifdef HAVE_XWAYLAND
    return v->xwl ? v->xwl->pid : -1;
#else
    return -1;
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
    if (v->foreign) wlr_foreign_toplevel_handle_v1_set_activated(v->foreign, act);
}

static struct cruor_output *active_output(struct cruor_server *server) {
    if (wl_list_empty(&server->outputs)) {
        server->active_out = NULL;
        return NULL;
    }
    struct cruor_output *out;
    struct cruor_output *first_enabled = NULL;
    wl_list_for_each(out, &server->outputs, link) {
        bool en = out->wlr_output && out->wlr_output->enabled;
        if (en && !first_enabled) first_enabled = out;
        if (out == server->active_out && en) return out;
    }
    if (first_enabled) {
        server->active_out = first_enabled;
        return first_enabled;
    }
    wl_list_for_each(out, &server->outputs, link) {
        server->active_out = out;
        return out;
    }
    server->active_out = NULL;
    return NULL;
}

static struct cruor_output *view_output(struct cruor_view *v) {
    if (!v) return NULL;
    if (v->output) return v->output;
    return active_output(v->server);
}

static struct cruor_output *next_output_after(struct cruor_server *server, struct cruor_output *cur) {
    int count = wl_list_length(&server->outputs);
    if (count <= 1) return cur;
    bool take = false;
    struct cruor_output *first = NULL;
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (!first) first = out;
        if (take) return out;
        if (out == cur) take = true;
    }
    return first ? first : cur;
}

static void notify_view_scale(struct cruor_view *v) {
    struct wlr_surface *surf = view_surface(v);
    struct cruor_output *out = view_output(v);
    if (surf && out) {
        wlr_fractional_scale_v1_notify_scale(surf, out->wlr_output->scale);
        int32_t pref = (int32_t)ceilf(out->wlr_output->scale);
        if (pref < 1) pref = 1;
        wlr_surface_set_preferred_buffer_scale(surf, pref);
    }
    if (v && v->mapped) update_view_frame(v);
}

static struct cruor_output *output_at_point(struct cruor_server *server, double lx, double ly) {
    struct wlr_output *wo = wlr_output_layout_output_at(server->output_layout, lx, ly);
    if (wo) {
        struct cruor_output *out;
        wl_list_for_each(out, &server->outputs, link) {
            if (out->wlr_output == wo) return out;
        }
    }
    return active_output(server);
}

static bool view_visible_on_output(const struct cruor_view *v, const struct cruor_output *out) {
    if (!v || !out || !v->mapped || v->override_redirect || v->minimized) return false;
    if (v->swallowed_by != NULL) return false;
    if (v->output != out) return false;
    return v->workspace == out->current_ws;
}

static bool output_has_other_fullscreen(const struct cruor_view *target) {
    if (!target || !target->output || target->fullscreen) return false;
    struct cruor_view *v;
    wl_list_for_each(v, &target->server->views, link) {
        if (v != target && v->fullscreen && view_visible_on_output(v, target->output)) {
            return true;
        }
    }
    return false;
}

static int count_tiled_on_output(struct cruor_output *out) {
    int n = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->views, link) {
        if (view_visible_on_output(v, out) && !view_is_floating(v) && !v->fullscreen) {
            n++;
        }
    }
    return n;
}

static bool csv_matches(const char *csv, const char *app_id) {
    if (!csv || !*csv || !app_id || !*app_id) return false;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", csv);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ", ", &save); tok; tok = strtok_r(NULL, ", ", &save)) {
        if (strcasecmp(tok, app_id) == 0) return true;
    }
    return false;
}

static pid_t parent_pid_of(pid_t pid) {
    if (pid <= 1) return -1;
    char path[64], buf[512];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    char *rp = strrchr(buf, ')');
    if (!rp || !rp[1]) return -1;
    char state = 0;
    int ppid = -1;
    if (sscanf(rp + 2, "%c %d", &state, &ppid) == 2 && ppid > 1) {
        return (pid_t)ppid;
    }
    return -1;
}

static struct cruor_view *find_swallow_parent(struct cruor_view *child) {
    struct cruor_server *server = child->server;
    if (!server->config.swallow_enabled || child->override_redirect) return NULL;
    const char *capp = view_app_id(child);
    if (!csv_matches(server->config.swallow_apps, capp)) return NULL;
    pid_t pid = view_pid(child);
    for (int depth = 0; depth < 6 && pid > 1; depth++) {
        pid = parent_pid_of(pid);
        if (pid <= 1) break;
        struct cruor_view *cand;
        wl_list_for_each(cand, &server->views, link) {
            if (cand == child || !cand->mapped || cand->swallowed_by) continue;
            if (child->output && cand->output != child->output) continue;
            if (!child->has_ws_rule && cand->workspace != child->workspace) continue;
            if (view_pid(cand) == pid && csv_matches(server->config.swallow_terms, view_app_id(cand))) {
                return cand;
            }
        }
    }
    return NULL;
}

static void swallow_view(struct cruor_view *parent, struct cruor_view *child) {
    if (!parent || !child || parent == child) return;
    child->swallowed_parent = parent;
    parent->swallowed_by = child;
    child->output = parent->output;
    if (!child->has_ws_rule) child->workspace = parent->workspace;
    if (!child->has_float_rule) child->floating = parent->floating;
    if (view_is_floating(parent) && !child->has_float_rule) {
        child->float_geom = parent->float_geom;
    }
    if (parent->tree) {
        wlr_scene_node_set_enabled(&parent->tree->node, false);
        sync_view_popup_tree(parent);
    }
    if (child->server->focused_view == parent && child->workspace != parent->workspace) {
        child->server->focused_view = NULL;
        wlr_seat_keyboard_clear_focus(child->server->seat);
        update_ime_focus(child->server, NULL);
    }
    sync_view_layer(child);
    if (child->output) {
        wlr_scene_node_set_enabled(&child->tree->node, view_visible_on_output(child, child->output));
        sync_view_popup_tree(child);
    }
}

static void unswallow_for_child(struct cruor_view *child) {
    struct cruor_view *parent = child->swallowed_parent;
    if (!parent) return;
    child->swallowed_parent = NULL;
    if (parent->swallowed_by == child) {
        parent->swallowed_by = NULL;
        if (parent->tree) {
            wlr_scene_node_set_enabled(&parent->tree->node,
                parent->output ? view_visible_on_output(parent, parent->output) : parent->mapped);
            sync_view_popup_tree(parent);
        }
        if (parent->output) arrange_output_views(parent->output);
    }
}

static void sync_view_layer(struct cruor_view *v) {
    if (!v || !v->tree || v->override_redirect) return;
    struct cruor_server *server = v->server;
    if (v->fullscreen && v->mapped && !v->swallowed_by) {
        wlr_scene_node_reparent(&v->tree->node, server->fullscreen_tree);
    } else if (view_is_floating(v)) {
        wlr_scene_node_reparent(&v->tree->node, server->float_tree);
    } else if (v->output && v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
        wlr_scene_node_reparent(&v->tree->node, v->output->ws_trees[v->workspace]);
    } else {
        wlr_scene_node_reparent(&v->tree->node, server->float_tree);
    }
}

static int view_border_width(const struct cruor_view *v) {
    if (!v || v->fullscreen || v->override_redirect || v->no_border) return 0;
#ifdef HAVE_XWAYLAND
    if (v->is_xwayland && v->xwl &&
        (v->xwl->decorations & WLR_XWAYLAND_SURFACE_DECORATIONS_NO_BORDER)) {
        return 0;
    }
#endif
    struct cruor_output *out = v->output ? v->output : active_output(v->server);
    bool single_tiled = (!view_is_floating(v) && out && count_tiled_on_output(out) == 1);
    if (v->server->config.smart_borders && single_tiled) return 0;
    return v->server->theme.border_width;
}

static struct wlr_buffer *render_titlebar_buf(struct cruor_view *v, int w, float scale, bool active, bool is_max, const char *title) {
    if (w < 8) return NULL;
    int h = CRUOR_TITLEBAR_H;
    float eff = (scale >= 1.0f) ? scale : 1.0f;
    int pw = (int)ceilf((float)w * eff);
    int ph = (int)ceilf((float)h * eff);
    if (pw > 8192) pw = 8192;
    if (ph > 8192) ph = 8192;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (!surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        if (surf) cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, (double)pw / (double)w, (double)ph / (double)h);
    const struct cruor_theme *t = &v->server->theme;
    struct cruor_rgba bg = cruor_parse_hex(active ? t->surface_hex : t->bar_bg_hex, 1.0f);
    struct cruor_rgba sep = cruor_parse_hex(active ? t->border_active_hex : t->border_inactive_hex, 1.0f);
    struct cruor_rgba fg = cruor_parse_hex(active ? t->fg_hex : t->fg_dim_hex, 1.0f);
    struct cruor_rgba acc = cruor_parse_hex(active ? t->accent_hex : t->fg_dim_hex, 1.0f);

    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, bg.r, bg.g, bg.b, 1.0);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_fill(cr);

    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_source_rgba(cr, sep.r, sep.g, sep.b, 1.0);
    cairo_rectangle(cr, 0, h - 1, w, 1);
    cairo_fill(cr);

    int btns_w = (w >= CRUOR_BTN_W * 4) ? (CRUOR_BTN_W * 3) : ((w >= CRUOR_BTN_W * 3) ? (CRUOR_BTN_W * 2) : 0);
    if (btns_w > 0) {
        double cy = floor((double)(h - 1) * 0.5) + 0.5;
        if (btns_w >= CRUOR_BTN_W * 3) {
            double min_cx = floor((double)w - CRUOR_BTN_W * 2.5) + 0.5;
            cairo_set_source_rgba(cr, fg.r, fg.g, fg.b, 0.92);
            cairo_set_line_width(cr, 1.2);
            cairo_move_to(cr, min_cx - 4.0, cy + 3.0);
            cairo_line_to(cr, min_cx + 4.0, cy + 3.0);
            cairo_stroke(cr);
        }
        double max_cx = floor((double)w - CRUOR_BTN_W * 1.5) + 0.5;
        cairo_set_source_rgba(cr, fg.r, fg.g, fg.b, 0.92);
        cairo_set_line_width(cr, 1.0);
        if (is_max) {
            cairo_rectangle(cr, max_cx - 2.0, cy - 5.0, 7.0, 7.0);
            cairo_stroke(cr);
            cairo_rectangle(cr, max_cx - 5.0, cy - 2.0, 7.0, 7.0);
            cairo_set_source_rgba(cr, bg.r, bg.g, bg.b, 1.0);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, fg.r, fg.g, fg.b, 0.92);
            cairo_stroke(cr);
        } else {
            cairo_rectangle(cr, max_cx - 4.0, cy - 4.0, 8.0, 8.0);
            cairo_stroke(cr);
        }

        double cls_cx = floor((double)w - CRUOR_BTN_W * 0.5) + 0.5;
        cairo_set_source_rgba(cr, acc.r, acc.g, acc.b, 1.0);
        cairo_set_line_width(cr, 1.25);
        cairo_move_to(cr, cls_cx - 4.0, cy - 4.0);
        cairo_line_to(cr, cls_cx + 4.0, cy + 4.0);
        cairo_move_to(cr, cls_cx + 4.0, cy - 4.0);
        cairo_line_to(cr, cls_cx - 4.0, cy + 4.0);
        cairo_stroke(cr);
    }

    int text_max_w = w - btns_w - 18;
    if (text_max_w > 12 && title && *title) {
        PangoLayout *layout = pango_cairo_create_layout(cr);
        if (v->server->tb_font) pango_layout_set_font_description(layout, v->server->tb_font);
        pango_layout_set_text(layout, title, -1);
        pango_layout_set_single_paragraph_mode(layout, TRUE);
        pango_layout_set_height(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_width(layout, text_max_w * PANGO_SCALE);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(layout, &tw, &th);
        cairo_set_source_rgba(cr, fg.r, fg.g, fg.b, 1.0);
        cairo_move_to(cr, 10.0, (double)(h - 1 - th) * 0.5);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
    }

    cairo_destroy(cr);
    cairo_surface_flush(surf);

    struct cruor_cairo_buf *cb = calloc(1, sizeof(*cb));
    if (!cb) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cb->surf = surf;
    cb->data = cairo_image_surface_get_data(surf);
    cb->stride = (size_t)cairo_image_surface_get_stride(surf);
    wlr_buffer_init(&cb->base, &cairo_buf_impl, pw, ph);
    return &cb->base;
}

static void sync_view_popup_tree(struct cruor_view *v) {
    if (!v || !v->popup_tree || !v->tree) return;
    int bw = view_border_width(v);
    int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
    int gx = 0, gy = 0;
    view_content_origin(v, &gx, &gy);
    bool en = v->mapped && !v->minimized && !v->swallowed_by && v->tree->node.enabled &&
              !output_has_other_fullscreen(v) &&
              (v->override_redirect || (v->output && v->workspace == v->output->current_ws));
    wlr_scene_node_set_enabled(&v->popup_tree->node, en);
    wlr_scene_node_set_position(&v->popup_tree->node, v->geom.x + bw - gx, v->geom.y + bw + th - gy);
}

static void update_view_content_clip(struct cruor_view *v) {
    if (!v || !v->content) return;
    int bw = view_border_width(v);
    int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
    int fw = v->frame_w > 0 ? v->frame_w : v->geom.width;
    int fh = v->frame_h > 0 ? v->frame_h : v->geom.height;
    int cw = fw - 2 * bw;
    int ch = fh - 2 * bw - th;
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    int gx = 0, gy = 0;
    int gw = 0, gh = 0;
    view_content_origin(v, &gx, &gy);
    if (!v->is_xwayland && v->xdg && v->xdg->base) {
        gw = v->xdg->base->geometry.width;
        gh = v->xdg->base->geometry.height;
    }
    v->last_geo_x = gx;
    v->last_geo_y = gy;
    v->last_geo_w = gw;
    v->last_geo_h = gh;
    wlr_scene_node_set_position(&v->content->node, bw, bw + th);
    struct wlr_box clip = {gx, gy, cw, ch};
    wlr_scene_subsurface_tree_set_clip(&v->content->node, &clip);
    sync_view_popup_tree(v);
}

static void update_view_frame(struct cruor_view *v) {
    if (!v || !v->tree || v->override_redirect) return;
    int bw = view_border_width(v);
    bool show_tb = view_has_titlebar(v);
    int th = show_tb ? CRUOR_TITLEBAR_H : 0;
    int w = v->geom.width;
    int h = v->geom.height;
    bool actively_resizing = (v == v->server->grabbed_view && v->server->cursor_mode == CURSOR_RESIZE);
    if (view_is_floating(v) && !v->fullscreen && !v->maximized && !actively_resizing &&
        v->mapped && !v->is_xwayland && v->xdg && v->xdg->base &&
        v->xdg->base->geometry.width >= 16 && v->xdg->base->geometry.height >= 16) {
        int gw = v->xdg->base->geometry.width;
        int gh = v->xdg->base->geometry.height;
        int max_cw = w - 2 * bw;
        int max_ch = h - 2 * bw - th;
        if (gw < max_cw) w = gw + 2 * bw;
        if (gh < max_ch) h = gh + 2 * bw + th;
    }
    if (w < 2 * bw + 1) w = 2 * bw + 1;
    if (h < 2 * bw + th + 1) h = 2 * bw + th + 1;
    v->frame_w = w;
    v->frame_h = h;

    struct cruor_output *out = view_output(v);
    float scale = (out && out->wlr_output && out->wlr_output->scale >= 1.0f) ? out->wlr_output->scale : 1.0f;

    bool active = (v == v->server->focused_view);
    const float *col = active ? (const float *)&v->server->col_active : (const float *)&v->server->col_inactive;

    if (show_tb) {
        int tb_w = w - 2 * bw;
        if (tb_w < 8) tb_w = 8;
        char ttl_buf[160];
        view_display_name(v, ttl_buf, sizeof(ttl_buf));
        const char *ttl = ttl_buf;
        if (!v->titlebar_buf || !v->tb_wbuf || v->tb_w != tb_w ||
            fabsf(v->tb_scale - scale) > 0.01f ||
            v->tb_active != active || v->tb_max != v->maximized ||
            v->tb_theme_rev != v->server->theme_rev ||
            !v->tb_title || strcmp(v->tb_title, ttl) != 0) {
            struct wlr_buffer *nb = render_titlebar_buf(v, tb_w, scale, active, v->maximized, ttl);
            if (nb) {
                if (!v->titlebar_buf) {
                    v->titlebar_buf = wlr_scene_buffer_create(v->tree, nb);
                } else {
                    wlr_scene_buffer_set_buffer(v->titlebar_buf, nb);
                }
                if (v->tb_wbuf) wlr_buffer_drop(v->tb_wbuf);
                v->tb_wbuf = nb;
                v->tb_w = tb_w;
                v->tb_scale = scale;
                v->tb_active = active;
                v->tb_max = v->maximized;
                v->tb_theme_rev = v->server->theme_rev;
                free(v->tb_title);
                v->tb_title = strdup(ttl);
            }
        }
        if (v->titlebar_buf) {
            wlr_scene_node_set_enabled(&v->titlebar_buf->node, true);
            wlr_scene_buffer_set_dest_size(v->titlebar_buf, tb_w, CRUOR_TITLEBAR_H);
            wlr_scene_node_set_position(&v->titlebar_buf->node, bw, bw);
            wlr_scene_node_raise_to_top(&v->titlebar_buf->node);
        }
    } else if (v->titlebar_buf) {
        wlr_scene_node_set_enabled(&v->titlebar_buf->node, false);
    }

    for (int i = 0; i < 4; i++) {
        wlr_scene_node_set_enabled(&v->border[i]->node, bw > 0);
        wlr_scene_rect_set_color(v->border[i], col);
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
    update_view_content_clip(v);
}

static void view_configure_geom(struct cruor_view *v, int x, int y, int w, int h) {
    if (!v || !v->tree) return;
    struct cruor_output *out = view_output(v);
    int bw = view_border_width(v);
    int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
    if (w < 2 * bw + 16) w = 2 * bw + 16;
    if (h < 2 * bw + th + 16) h = 2 * bw + th + 16;

    v->geom.x = x;
    v->geom.y = y;
    v->geom.width = w;
    v->geom.height = h;
    v->frame_w = w;
    v->frame_h = h;

    wlr_scene_node_set_position(&v->tree->node, x, y);
    update_view_frame(v);

    int cw = w - 2 * bw;
    int ch = h - 2 * bw - th;
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;

    bool floating = view_is_floating(v);
    if (!v->is_xwayland) {
        if (v->xdg) {
            wlr_xdg_toplevel_set_tiled(v->xdg,
                (floating || v->fullscreen || v->maximized) ? WLR_EDGE_NONE
                    : (WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT));
            wlr_xdg_toplevel_set_maximized(v->xdg, !v->fullscreen && v->maximized);
            wlr_xdg_toplevel_set_fullscreen(v->xdg, v->fullscreen);
            if (v->xdg->base->initialized) {
                if (out && out->usable_area.width > 0 && out->usable_area.height > 0) {
                    wlr_xdg_toplevel_set_bounds(v->xdg, out->usable_area.width, out->usable_area.height);
                }
                uint32_t caps = WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN;
                if (floating) caps |= WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE;
                wlr_xdg_toplevel_set_wm_capabilities(v->xdg, caps);
                wlr_xdg_toplevel_set_size(v->xdg, cw, ch);
            }
        }
    } else {
#ifdef HAVE_XWAYLAND
        if (v->xwl) {
            wlr_xwayland_surface_set_maximized(v->xwl, !v->fullscreen && v->maximized, !v->fullscreen && v->maximized);
            wlr_xwayland_surface_set_fullscreen(v->xwl, v->fullscreen);
            wlr_xwayland_surface_configure(v->xwl, x + bw, y + bw + th, (uint16_t)cw, (uint16_t)ch);
        }
#endif
    }
    if (v->foreign) {
        wlr_foreign_toplevel_handle_v1_set_fullscreen(v->foreign, v->fullscreen);
    }
}

static void view_sync_foreign(struct cruor_view *v) {
    if (!v || !v->foreign) return;
    wlr_foreign_toplevel_handle_v1_set_title(v->foreign, view_title(v));
    wlr_foreign_toplevel_handle_v1_set_app_id(v->foreign, view_app_id(v));
    wlr_foreign_toplevel_handle_v1_set_activated(v->foreign, v == v->server->focused_view);
    wlr_foreign_toplevel_handle_v1_set_fullscreen(v->foreign, v->fullscreen);
}

static void foreign_handle_activate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, ft_activate);
    if (!v->mapped || v->override_redirect || !v->output || v->swallowed_by != NULL) return;
    if (v->output->current_ws != v->workspace) {
        v->output->current_ws = v->workspace;
        sync_ext_workspaces(v->output);
        arrange_output_views(v->output);
    }
    focus_view(v);
}

static void set_view_fullscreen(struct cruor_view *v, bool fs) {
    if (!v || v->fullscreen == fs) return;
    if (fs) {
        if (view_is_floating(v) && !v->maximized) {
            v->restore_geom = v->float_geom;
        }
        v->maximized = false;
        v->fullscreen = true;
    } else {
        v->fullscreen = false;
        if (view_is_floating(v) && v->restore_geom.width >= 120 && v->restore_geom.height >= 80) {
            v->float_geom = v->restore_geom;
        }
    }
    sync_view_layer(v);
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    broadcast_ipc(v->server);
}

static void foreign_handle_fullscreen(struct wl_listener *listener, void *data) {
    struct cruor_view *v = wl_container_of(listener, v, ft_fullscreen);
    struct wlr_foreign_toplevel_handle_v1_fullscreen_event *ev = data;
    set_view_fullscreen(v, ev->fullscreen);
}

static void foreign_handle_close(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, ft_close);
    if (!v->is_xwayland && v->xdg) wlr_xdg_toplevel_send_close(v->xdg);
#ifdef HAVE_XWAYLAND
    else if (v->is_xwayland && v->xwl) wlr_xwayland_surface_close(v->xwl);
#endif
}

static void create_foreign_toplevel(struct cruor_view *v) {
    if (!v->server->foreign_toplevel_mgr || v->foreign || v->override_redirect) return;
    v->foreign = wlr_foreign_toplevel_handle_v1_create(v->server->foreign_toplevel_mgr);
    if (!v->foreign) return;
    v->ft_activate.notify = foreign_handle_activate;
    wl_signal_add(&v->foreign->events.request_activate, &v->ft_activate);
    v->ft_fullscreen.notify = foreign_handle_fullscreen;
    wl_signal_add(&v->foreign->events.request_fullscreen, &v->ft_fullscreen);
    v->ft_close.notify = foreign_handle_close;
    wl_signal_add(&v->foreign->events.request_close, &v->ft_close);
    if (v->output && v->output->wlr_output) {
        wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, v->output->wlr_output);
    }
    view_sync_foreign(v);
}

static void destroy_foreign_toplevel(struct cruor_view *v) {
    if (!v->foreign) return;
    wl_list_remove(&v->ft_activate.link);
    wl_list_remove(&v->ft_fullscreen.link);
    wl_list_remove(&v->ft_close.link);
    wlr_foreign_toplevel_handle_v1_destroy(v->foreign);
    v->foreign = NULL;
}

static void format_sanitized_field(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t si = 0;
    for (size_t i = 0; src[i] && si + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[si++] = (c < 0x20) ? ' ' : (char)c;
    }
    while (si > 0 && si + 1 >= cap && ((unsigned char)dst[si - 1] & 0xc0) == 0x80) {
        si--;
    }
    if (si > 0 && si + 1 >= cap && ((unsigned char)dst[si - 1] & 0x80) != 0) {
        unsigned char lead = (unsigned char)dst[si - 1];
        if ((lead & 0xe0) == 0xc0 || (lead & 0xf0) == 0xe0 || (lead & 0xf8) == 0xf0) {
            si--;
        }
    }
    dst[si] = '\0';
}

static bool has_flag_before_sep(const char *s, const char *f1, const char *f2) {
    if (!s) return false;
    while (*s) {
        if (*s == ';' || *s == '|' || *s == '&') break;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == ';' || *s == '|' || *s == '&') break;
        const char *tok = s;
        while (*s && *s != ' ' && *s != '\t' && *s != ';' && *s != '|' && *s != '&') s++;
        size_t len = (size_t)(s - tok);
        if (f1) {
            size_t l1 = strlen(f1);
            if (len == l1 && strncmp(tok, f1, l1) == 0) return true;
            if (len > l1 && tok[l1] == '=' && strncmp(tok, f1, l1) == 0) return true;
        }
        if (f2) {
            size_t l2 = strlen(f2);
            if (len == l2 && strncmp(tok, f2, l2) == 0) return true;
            if (len > l2 && tok[l2] == '=' && strncmp(tok, f2, l2) == 0) return true;
        }
    }
    return false;
}

static void maybe_rewrite_generated_cfg(const char *cmd, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!cmd) return;
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    const char *exe = NULL;
    const char *flag = NULL;
    const char *fname = NULL;
    const char *alt1 = NULL;
    const char *alt2 = NULL;
    if (strncmp(cmd, "foot", 4) == 0 && (cmd[4] == '\0' || cmd[4] == ' ' || cmd[4] == '\t')) {
        exe = "foot"; flag = "-c"; fname = "foot.ini"; alt1 = "-c"; alt2 = "--config";
    } else if (strncmp(cmd, "fuzzel", 6) == 0 && (cmd[6] == '\0' || cmd[6] == ' ' || cmd[6] == '\t')) {
        exe = "fuzzel"; flag = "--config"; fname = "fuzzel.ini"; alt1 = "--config"; alt2 = NULL;
    } else if (strncmp(cmd, "swaylock", 8) == 0 && (cmd[8] == '\0' || cmd[8] == ' ' || cmd[8] == '\t')) {
        exe = "swaylock"; flag = "-C"; fname = "swaylock.conf"; alt1 = "-C"; alt2 = "--config";
    }
    if (exe) {
        size_t exelen = strlen(exe);
        const char *rest = cmd + exelen;
        if (!has_flag_before_sep(rest, alt1, alt2)) {
            const char *xdg = getenv("XDG_CONFIG_HOME");
            const char *home = getenv("HOME");
            char gpath[512] = {0};
            if (xdg && *xdg) {
                snprintf(gpath, sizeof(gpath), "%s/cruor-wm/generated/%s", xdg, fname);
            } else if (home && *home) {
                snprintf(gpath, sizeof(gpath), "%s/.config/cruor-wm/generated/%s", home, fname);
            }
            if (gpath[0] && access(gpath, R_OK) == 0) {
                char esc[768];
                size_t ei = 0;
                for (size_t i = 0; gpath[i] && ei + 5 < sizeof(esc); i++) {
                    if (gpath[i] == '\'') {
                        memcpy(esc + ei, "'\\''", 4);
                        ei += 4;
                    } else {
                        esc[ei++] = gpath[i];
                    }
                }
                esc[ei] = '\0';
                int n = snprintf(out, cap, "%s %s '%s'%s", exe, flag, esc, rest);
                if (n > 0 && (size_t)n < cap) return;
            }
        }
    }
    snprintf(out, cap, "%s", cmd);
}

static void spawn_cmd(struct cruor_server *server, const char *cmd) {
    (void)server;
    if (!cmd || !*cmd) return;
    char rewritten[2048];
    maybe_rewrite_generated_cfg(cmd, rewritten, sizeof(rewritten));
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        pid_t grand = fork();
        if (grand == 0) {
            sigset_t empty;
            sigemptyset(&empty);
            sigprocmask(SIG_SETMASK, &empty, NULL);
            signal(SIGHUP, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            signal(SIGINT, SIG_DFL);
            signal(SIGPIPE, SIG_DFL);
            execl("/bin/sh", "/bin/sh", "-c", rewritten, (void *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        waitpid(pid, NULL, 0);
    }
}

static bool is_aux_keyboard(const struct cruor_keyboard *kb) {
    if (!kb || !kb->wlr_keyboard) return true;
    if (kb->is_virtual) return true;
    const char *dn = kb->wlr_keyboard->base.name ? kb->wlr_keyboard->base.name : "";
    if (strcasestr(dn, "Power Button") || strcasestr(dn, "Sleep Button") ||
        strcasestr(dn, "Video Bus") || strcasestr(dn, "Lid Switch")) {
        return true;
    }
    return false;
}

static void active_kb_layout_short(struct cruor_server *server, char *out, size_t cap) {
    snprintf(out, cap, "US");
    struct cruor_keyboard *pick = NULL;
    struct cruor_keyboard *kb;
    for (int pass = 0; pass < 3 && !pick; pass++) {
        wl_list_for_each(kb, &server->keyboards, link) {
            struct xkb_state *st = kb->wlr_keyboard->xkb_state;
            struct xkb_keymap *km = st ? xkb_state_get_keymap(st) : NULL;
            if (!km) continue;
            if (pass == 0 && (is_aux_keyboard(kb) || xkb_keymap_num_layouts(km) <= 1)) continue;
            if (pass == 1 && is_aux_keyboard(kb)) continue;
            pick = kb;
            break;
        }
    }
    if (!pick) return;
    struct xkb_state *st = pick->wlr_keyboard->xkb_state;
    struct xkb_keymap *km = st ? xkb_state_get_keymap(st) : NULL;
    if (!km) return;
    xkb_layout_index_t idx = xkb_state_serialize_layout(st, XKB_STATE_LAYOUT_EFFECTIVE);
    const char *name = xkb_keymap_layout_get_name(km, idx);
    if (name && *name) {
        if (strstr(name, "Russian") || strstr(name, "russian")) snprintf(out, cap, "RU");
        else if (strstr(name, "German")) snprintf(out, cap, "DE");
        else if (strstr(name, "French")) snprintf(out, cap, "FR");
        else if (strstr(name, "Spanish")) snprintf(out, cap, "ES");
        else if (strstr(name, "Portuguese")) snprintf(out, cap, "PT");
        else if (strstr(name, "Italian")) snprintf(out, cap, "IT");
        else if (strstr(name, "Ukrainian")) snprintf(out, cap, "UA");
        else if (strstr(name, "Polish")) snprintf(out, cap, "PL");
        else if (strstr(name, "Japanese")) snprintf(out, cap, "JP");
        else if (strstr(name, "Czech")) snprintf(out, cap, "CZ");
        else if (strstr(name, "Swedish")) snprintf(out, cap, "SE");
        else if (strstr(name, "Dutch")) snprintf(out, cap, "NL");
        else if (strstr(name, "Turkish")) snprintf(out, cap, "TR");
        else if (strstr(name, "Greek")) snprintf(out, cap, "GR");
        else if (strstr(name, "Chinese")) snprintf(out, cap, "ZH");
        else if (strstr(name, "Korean")) snprintf(out, cap, "KO");
        else if (strstr(name, "UK") || strstr(name, "United Kingdom") || strstr(name, "British")) snprintf(out, cap, "GB");
        else if (strstr(name, "English") || strstr(name, "US")) snprintf(out, cap, "US");
        else {
            size_t i = 0;
            for (; name[i] && i < 2 && i < cap - 1; i++) {
                char ch = name[i];
                out[i] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
            }
            out[i] = '\0';
        }
    }
    if (xkb_state_mod_name_is_active(st, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0) {
        size_t len = strlen(out);
        if (len + 2 < cap) snprintf(out + len, cap - len, "+C");
    }
}

static void cycle_kb_layout(struct cruor_server *server) {
    xkb_layout_index_t target_next = 0;
    bool have_target = false;
    struct cruor_keyboard *kb;
    for (int pass = 0; pass < 2 && !have_target; pass++) {
        wl_list_for_each(kb, &server->keyboards, link) {
            if (pass == 0 && is_aux_keyboard(kb)) continue;
            struct xkb_state *st = kb->wlr_keyboard->xkb_state;
            struct xkb_keymap *km = st ? xkb_state_get_keymap(st) : NULL;
            if (!km) continue;
            xkb_layout_index_t count = xkb_keymap_num_layouts(km);
            if (count <= 1) continue;
            xkb_layout_index_t cur = xkb_state_serialize_layout(st, XKB_STATE_LAYOUT_EFFECTIVE);
            target_next = (cur + 1) % count;
            have_target = true;
            break;
        }
    }
    if (!have_target) return;
    wl_list_for_each(kb, &server->keyboards, link) {
        struct xkb_state *st = kb->wlr_keyboard->xkb_state;
        struct xkb_keymap *km = st ? xkb_state_get_keymap(st) : NULL;
        if (!km) continue;
        xkb_layout_index_t count = xkb_keymap_num_layouts(km);
        if (count <= 1) continue;
        xkb_layout_index_t next = target_next % count;
        wlr_keyboard_notify_modifiers(
            kb->wlr_keyboard,
            kb->wlr_keyboard->modifiers.depressed,
            kb->wlr_keyboard->modifiers.latched,
            kb->wlr_keyboard->modifiers.locked,
            next);
    }
    broadcast_ipc(server);
}

static void notify_output_view_scales(struct cruor_output *out);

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

static void configure_pointer_device(struct cruor_server *server, struct wlr_input_device *dev);
static void apply_output_rule(struct cruor_server *server, struct wlr_output *wlr_out,
                              struct wlr_output_state *state, int *out_px, int *out_py, bool *has_pos);

static void format_tb_font_spec(const char *raw_font, char *out, size_t cap) {
    const char *f = (raw_font && *raw_font) ? raw_font : "DejaVu Sans Mono";
    size_t len = strlen(f);
    while (len > 0 && isspace((unsigned char)f[len - 1])) len--;
    const char *last = f + len;
    while (last > f && !isspace((unsigned char)last[-1])) last--;
    bool has_size = false;
    if (last > f && last < f + len) {
        bool saw_digit = false, saw_dot = false, ok = true;
        for (const char *p = last; p < f + len; p++) {
            if (isdigit((unsigned char)*p)) saw_digit = true;
            else if (*p == '.' && !saw_dot) saw_dot = true;
            else { ok = false; break; }
        }
        has_size = ok && saw_digit;
    }
    if (has_size) snprintf(out, cap, "%.*s", (int)len, f);
    else snprintf(out, cap, "%.*s 9.5", (int)len, f);
}

static void reload_theme(struct cruor_server *server) {
    char prev_wall[sizeof(server->theme.wallpaper)];
    char prev_wall_mode[sizeof(server->theme.wallpaper_mode)];
    int prev_n_wo = server->theme.n_wall_outputs;
    struct cruor_wall_override prev_wo[CRUOR_MAX_WALL_OUT];
    memcpy(prev_wall, server->theme.wallpaper, sizeof(prev_wall));
    memcpy(prev_wall_mode, server->theme.wallpaper_mode, sizeof(prev_wall_mode));
    if (prev_n_wo > 0) memcpy(prev_wo, server->theme.wall_outputs, sizeof(prev_wo));

    float prev_mr = server->config.master_ratio;
    cruor_theme_load(&server->theme);
    cruor_config_load(&server->config);
    if (server->theme.wallpaper[0]) {
        server->wall_ipc_override = false;
    } else if (server->wall_ipc_override && prev_wall[0]) {
        memcpy(server->theme.wallpaper, prev_wall, sizeof(prev_wall));
        memcpy(server->theme.wallpaper_mode, prev_wall_mode, sizeof(prev_wall_mode));
    }
    if (server->theme.n_wall_outputs > 0) {
        server->wall_out_ipc_override = false;
    } else if (server->wall_out_ipc_override && prev_n_wo > 0) {
        server->theme.n_wall_outputs = prev_n_wo;
        memcpy(server->theme.wall_outputs, prev_wo, sizeof(prev_wo));
    }
    server->theme_rev++;
    if (server->tb_font) pango_font_description_free(server->tb_font);
    char tb_font_spec[112];
    format_tb_font_spec(server->theme.font, tb_font_spec, sizeof(tb_font_spec));
    server->tb_font = pango_font_description_from_string(tb_font_spec);
    server->master_ratio = server->config.master_ratio;
    bool mr_changed = fabsf(prev_mr - server->config.master_ratio) > 0.001f;
    server->nmaster = server->config.nmaster;
    struct cruor_rgba raw_bg = cruor_parse_hex(server->theme.bg_hex, 1.0f);
    struct cruor_rgba raw_act = cruor_parse_hex(server->theme.border_active_hex, 1.0f);
    struct cruor_rgba raw_in = cruor_parse_hex(server->theme.border_inactive_hex, 1.0f);
    server->col_bg = (struct cruor_rgba){raw_bg.r * raw_bg.a, raw_bg.g * raw_bg.a, raw_bg.b * raw_bg.a, raw_bg.a};
    server->col_active = (struct cruor_rgba){raw_act.r * raw_act.a, raw_act.g * raw_act.a, raw_act.b * raw_act.a, raw_act.a};
    server->col_inactive = (struct cruor_rgba){raw_in.r * raw_in.a, raw_in.g * raw_in.a, raw_in.b * raw_in.a, raw_in.a};

    int csz = server->config.xcursor_size > 0 ? server->config.xcursor_size : 24;
    struct wlr_xcursor_manager *new_mgr = wlr_xcursor_manager_create(
        server->config.xcursor_theme[0] ? server->config.xcursor_theme : NULL, (uint32_t)csz);
    if (new_mgr) {
        if (server->cursor_mgr) wlr_xcursor_manager_destroy(server->cursor_mgr);
        server->cursor_mgr = new_mgr;
    } else {
        wlr_log(WLR_ERROR, "Failed to reload xcursor manager; keeping previous cursor theme");
    }
    char cur_sz[16];
    snprintf(cur_sz, sizeof(cur_sz), "%d", csz);
    setenv("XCURSOR_SIZE", cur_sz, 1);
    if (server->config.xcursor_theme[0]) setenv("XCURSOR_THEME", server->config.xcursor_theme, 1);

    enum ws_mode prev_def = (server->prev_default_mode == CRUOR_MODE_FLOAT) ? WS_MODE_FLOAT : WS_MODE_TILE;
    enum ws_mode new_def = (server->config.default_mode == CRUOR_MODE_FLOAT) ? WS_MODE_FLOAT : WS_MODE_TILE;
    bool mode_changed = (server->prev_default_mode != server->config.default_mode);
    server->prev_default_mode = server->config.default_mode;

    bool kb_changed = (strcmp(server->prev_kb_layout, server->config.kb_layout) != 0 ||
                       strcmp(server->prev_kb_options, server->config.kb_options) != 0);
    if (kb_changed) {
        snprintf(server->prev_kb_layout, sizeof(server->prev_kb_layout), "%s", server->config.kb_layout);
        snprintf(server->prev_kb_options, sizeof(server->prev_kb_options), "%s", server->config.kb_options);
    }
    struct cruor_keyboard *kb;
    wl_list_for_each(kb, &server->keyboards, link) {
        if (kb_changed) apply_keyboard_keymap(server, kb->wlr_keyboard);
        else wlr_keyboard_set_repeat_info(kb->wlr_keyboard, server->config.repeat_rate, server->config.repeat_delay);
    }
    struct cruor_pointer_dev *pd;
    wl_list_for_each(pd, &server->pointer_devs, link) {
        configure_pointer_device(server, pd->dev);
    }

    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (mr_changed) {
            for (int i = 0; i < NUM_WORKSPACES; i++) {
                out->ws_master_ratio[i] = server->config.master_ratio;
            }
        }
        if (mode_changed) {
            for (int i = 0; i < NUM_WORKSPACES; i++) {
                if (out->ws_modes[i] == prev_def) out->ws_modes[i] = new_def;
            }
        }
        struct wlr_output_state st;
        wlr_output_state_init(&st);
        int px = 0, py = 0;
        bool has_pos = false;
        apply_output_rule(server, out->wlr_output, &st, &px, &py, &has_pos);
        if (st.committed) {
            if (wlr_output_commit_state(out->wlr_output, &st)) {
                if (has_pos) wlr_output_layout_add(server->output_layout, out->wlr_output, px, py);
            } else {
                wlr_log(WLR_ERROR, "Failed to apply output rule on %s during reload", out->wlr_output->name);
            }
        }
        wlr_output_state_finish(&st);
        if (server->cursor_mgr) wlr_xcursor_manager_load(server->cursor_mgr, out->wlr_output->scale);
        notify_output_view_scales(out);
    }
    if (server->cursor_mgr && !server->locked &&
        (server->wm_cursor_active || !server->seat->pointer_state.focused_surface)) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
    }
    reload_wallpaper(server);

    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (mode_changed && v->mapped && !v->override_redirect && v->output && !v->floating) {
            if (v->output->ws_modes[v->workspace] == WS_MODE_FLOAT) {
                if (v->float_geom.width < 120 || v->float_geom.height < 80) init_float_geom(v, 0, 0, false);
            } else {
                v->maximized = false;
            }
            sync_view_layer(v);
        }
        update_view_frame(v);
    }
    wl_list_for_each(out, &server->outputs, link) {
        arrange_output(out);
    }
    if (server->output_mgr) update_output_manager_config(server);
    reconfigure_lock_surfaces(server);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] >= 0) send_ipc_line(server, server->ipc_clients[i], "RELOAD\n");
    }
    broadcast_ipc(server);
}

static void drop_ipc_client(struct cruor_server *server, int slot);

static void send_ipc_slot(struct cruor_server *server, int slot, const char *line) {
    if (slot < 0 || slot >= MAX_IPC_CLIENTS || server->ipc_clients[slot] < 0 || !line) return;
    int fd = server->ipc_clients[slot];
    size_t len = strlen(line);
    if (len == 0) return;

    size_t off = 0;
    if (server->ipc_outlen[slot] == 0) {
        while (off < len) {
            ssize_t n = send(fd, line + off, len - off, MSG_NOSIGNAL);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            drop_ipc_client(server, slot);
            return;
        }
        if (off >= len) return;
    }

    size_t rem = len - off;
    size_t cur = server->ipc_outlen[slot] - server->ipc_outoff[slot];
    if (cur + rem > MAX_IPC_OUTBUF) {
        drop_ipc_client(server, slot);
        return;
    }
    if (server->ipc_outoff[slot] > 0 && server->ipc_outlen[slot] + rem > server->ipc_outcap[slot]) {
        memmove(server->ipc_outbuf[slot], server->ipc_outbuf[slot] + server->ipc_outoff[slot], cur);
        server->ipc_outoff[slot] = 0;
        server->ipc_outlen[slot] = cur;
    }
    size_t need = server->ipc_outlen[slot] + rem;
    if (need > server->ipc_outcap[slot]) {
        size_t ncap = server->ipc_outcap[slot] ? server->ipc_outcap[slot] : 1024;
        while (ncap < need && ncap < MAX_IPC_OUTBUF) ncap *= 2;
        if (ncap > MAX_IPC_OUTBUF) ncap = MAX_IPC_OUTBUF;
        char *nb = realloc(server->ipc_outbuf[slot], ncap);
        if (!nb) {
            drop_ipc_client(server, slot);
            return;
        }
        server->ipc_outbuf[slot] = nb;
        server->ipc_outcap[slot] = ncap;
    }
    memcpy(server->ipc_outbuf[slot] + server->ipc_outlen[slot], line + off, rem);
    server->ipc_outlen[slot] += rem;
    if (server->ipc_client_srcs[slot]) {
        wl_event_source_fd_update(server->ipc_client_srcs[slot], WL_EVENT_READABLE | WL_EVENT_WRITABLE);
    }
}

static void send_ipc_line(struct cruor_server *server, int fd, const char *line) {
    if (fd < 0) return;
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] == fd) {
            send_ipc_slot(server, i, line);
            return;
        }
    }
}

static void broadcast_ipc_raw(struct cruor_server *server, const char *line) {
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] >= 0) send_ipc_slot(server, i, line);
    }
}

static void sync_ext_workspaces(struct cruor_output *out) {
    if (!out || !out->server->ext_ws_mgr) return;
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        if (!out->ws_handles[i]) continue;
        wlr_ext_workspace_handle_v1_set_active(out->ws_handles[i], i == out->current_ws);
        wlr_ext_workspace_handle_v1_set_urgent(out->ws_handles[i], (out->urgent_mask & (1u << i)) != 0);
    }
}

static void sanitize_token(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    size_t di = 0;
    for (size_t i = 0; src && src[i] && di + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[di++] = (c <= 0x20) ? '-' : (char)c;
    }
    dst[di] = '\0';
}

static void format_state_line(struct cruor_server *server, char *buf, size_t cap) {
    struct cruor_output *out = active_output(server);
    int cur_ws = out ? out->current_ws : 0;
    unsigned urg = out ? out->urgent_mask : 0;
    enum ws_mode wm = out ? out->ws_modes[cur_ws] : WS_MODE_TILE;
    unsigned occ = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->mapped && !v->override_redirect && !v->swallowed_by && v->output == out &&
            v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
            occ |= (1u << v->workspace);
        }
    }
    const char *mode = (wm == WS_MODE_FLOAT) ? "FLOAT" : "TILE";
    char title_buf[160] = {0};
    const char *title = "";
    if (server->focused_view && server->focused_view->mapped) {
        mode = server->focused_view->fullscreen ? "FULL"
            : (view_is_floating(server->focused_view) ? "FLOAT" : "TILE");
        view_display_name(server->focused_view, title_buf, sizeof(title_buf));
        title = title_buf;
    }
    char sanitized[160];
    size_t si = 0;
    for (size_t i = 0; title[i] && si < sizeof(sanitized) - 1; i++) {
        unsigned char c = (unsigned char)title[i];
        sanitized[si++] = (c < 0x20) ? ' ' : (char)c;
    }
    sanitized[si] = '\0';

    char theme_tok[64];
    sanitize_token(server->theme.name, theme_tok, sizeof(theme_tok));
    char kb_short[16];
    active_kb_layout_short(server, kb_short, sizeof(kb_short));

    snprintf(buf, cap, "STATE %d %u %u %s %s %s %s %s\n",
             cur_ws + 1, occ, urg, mode,
             theme_tok[0] ? theme_tok : "default", kb_short, ws_mode_name(wm), sanitized);
}

static void format_outstate_line(struct cruor_output *out, char *buf, size_t cap) {
    if (!out || !out->server || !out->wlr_output) {
        if (cap) buf[0] = '\0';
        return;
    }
    struct cruor_server *server = out->server;
    struct wlr_box ob = {0};
    wlr_output_layout_get_box(server->output_layout, out->wlr_output, &ob);
    int cur_ws = out->current_ws;
    unsigned urg = out->urgent_mask;
    enum ws_mode wm = out->ws_modes[cur_ws];
    unsigned occ = 0;
    struct cruor_view *v;
    struct cruor_view *title_v = NULL;
    if (server->focused_view && server->focused_view->mapped && server->focused_view->output == out &&
        server->focused_view->workspace == cur_ws && !server->focused_view->override_redirect &&
        !server->focused_view->swallowed_by) {
        title_v = server->focused_view;
    }
    wl_list_for_each(v, &server->views, link) {
        if (v->mapped && !v->override_redirect && !v->swallowed_by && v->output == out &&
            v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
            occ |= (1u << v->workspace);
        }
    }
    if (!title_v) {
        wl_list_for_each(v, &server->mru_views, mru_link) {
            if (view_visible_on_output(v, out)) { title_v = v; break; }
        }
    }
    const char *mode = (wm == WS_MODE_FLOAT) ? "FLOAT" : "TILE";
    char title_buf[160] = {0};
    const char *title = "";
    if (title_v) {
        mode = title_v->fullscreen ? "FULL" : (view_is_floating(title_v) ? "FLOAT" : "TILE");
        view_display_name(title_v, title_buf, sizeof(title_buf));
        title = title_buf;
    }
    char sanitized[160];
    size_t si = 0;
    for (size_t i = 0; title[i] && si < sizeof(sanitized) - 1; i++) {
        unsigned char c = (unsigned char)title[i];
        sanitized[si++] = (c < 0x20) ? ' ' : (char)c;
    }
    sanitized[si] = '\0';

    char name_tok[64];
    sanitize_token(out->wlr_output->name, name_tok, sizeof(name_tok));

    snprintf(buf, cap, "OUTSTATE %s %d %d %d %d %d %u %u %s %s %s\n",
             name_tok[0] ? name_tok : "default", ob.x, ob.y, ob.width, ob.height,
             cur_ws + 1, occ, urg, mode, ws_mode_name(wm), sanitized);
}

static void format_task_line(struct cruor_server *server, struct cruor_view *v,
                             int idx, const char *ntok, char *buf, size_t cap) {
    int foc = (v == server->focused_view && !v->minimized) ? 1 : 0;
    int minf = v->minimized ? 1 : 0;
    const char *raw_app = view_app_id(v);
    const char *raw_title = view_title(v);
    char disp[160] = {0};
    if (is_steam_game_id(raw_app)) {
        view_display_name(v, disp, sizeof(disp));
        raw_app = disp[0] ? disp : raw_app;
    }
    if (!raw_app || !*raw_app) raw_app = raw_title;
    if (!raw_title || !*raw_title) raw_title = raw_app;
    char app_s[64];
    char title_s[192];
    format_sanitized_field(raw_app, app_s, sizeof(app_s));
    format_sanitized_field(raw_title, title_s, sizeof(title_s));
    snprintf(buf, cap, "TASK %s\t%d\t%d\t%d\t%s\t%s\n",
             ntok[0] ? ntok : "default", idx, foc, minf, app_s, title_s);
}

static void emit_output_tasks_broadcast(struct cruor_server *server, struct cruor_output *out, const char *ntok) {
    char tbuf[384];
    snprintf(tbuf, sizeof(tbuf), "TASKSTART %s\n", ntok[0] ? ntok : "default");
    broadcast_ipc_raw(server, tbuf);
    int idx = 0;
    struct cruor_view *tv;
    wl_list_for_each(tv, &server->views, link) {
        if (!tv->mapped || tv->override_redirect) continue;
        if (tv->output == out && tv->workspace == out->current_ws && !tv->swallowed_by) {
            format_task_line(server, tv, idx, ntok, tbuf, sizeof(tbuf));
            broadcast_ipc_raw(server, tbuf);
        }
        idx++;
    }
    snprintf(tbuf, sizeof(tbuf), "TASKEND %s\n", ntok[0] ? ntok : "default");
    broadcast_ipc_raw(server, tbuf);
}

static bool emit_output_tasks_slot(struct cruor_server *server, int slot, struct cruor_output *out, const char *ntok) {
    char tbuf[384];
    snprintf(tbuf, sizeof(tbuf), "TASKSTART %s\n", ntok[0] ? ntok : "default");
    send_ipc_slot(server, slot, tbuf);
    if (server->ipc_clients[slot] < 0) return false;
    int idx = 0;
    struct cruor_view *tv;
    wl_list_for_each(tv, &server->views, link) {
        if (!tv->mapped || tv->override_redirect) continue;
        if (tv->output == out && tv->workspace == out->current_ws && !tv->swallowed_by) {
            format_task_line(server, tv, idx, ntok, tbuf, sizeof(tbuf));
            send_ipc_slot(server, slot, tbuf);
            if (server->ipc_clients[slot] < 0) return false;
        }
        idx++;
    }
    snprintf(tbuf, sizeof(tbuf), "TASKEND %s\n", ntok[0] ? ntok : "default");
    send_ipc_slot(server, slot, tbuf);
    return server->ipc_clients[slot] >= 0;
}

static void broadcast_ipc(struct cruor_server *server) {
    char buf[384];
    format_state_line(server, buf, sizeof(buf));
    broadcast_ipc_raw(server, buf);
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        format_outstate_line(out, buf, sizeof(buf));
        if (buf[0]) broadcast_ipc_raw(server, buf);
        int min_cnt = 0;
        int vis_cnt = 0;
        struct cruor_view *mv;
        wl_list_for_each(mv, &server->views, link) {
            if (mv->mapped && !mv->override_redirect && mv->minimized && mv->output == out) {
                min_cnt++;
            }
            if (view_visible_on_output(mv, out) && !mv->override_redirect && !mv->swallowed_by) {
                vis_cnt++;
            }
        }
        char ntok[64];
        sanitize_token(out->wlr_output->name, ntok, sizeof(ntok));
        char mbuf[128];
        snprintf(mbuf, sizeof(mbuf), "MIN %s %d\n", ntok[0] ? ntok : "default", min_cnt);
        broadcast_ipc_raw(server, mbuf);
        snprintf(mbuf, sizeof(mbuf), "WINCNT %s %d\n", ntok[0] ? ntok : "default", vis_cnt);
        broadcast_ipc_raw(server, mbuf);
        emit_output_tasks_broadcast(server, out, ntok);
    }
}

static struct cruor_view *mru_candidate(struct cruor_output *out, struct cruor_view *exclude) {
    if (!out) return NULL;
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->mru_views, mru_link) {
        if (v == exclude) continue;
        if (view_visible_on_output(v, out)) return v;
    }
    return NULL;
}

static void deactivate_constraint(struct cruor_server *server) {
    if (!server->active_constraint) return;
    struct wlr_pointer_constraint_v1 *c = server->active_constraint;
    server->active_constraint = NULL;
    wl_list_remove(&server->constraint_destroy.link);
    if (c->current.cursor_hint.enabled && server->focused_view) {
        struct cruor_view *fv = server->focused_view;
        int bw = view_border_width(fv);
        int th = view_has_titlebar(fv) ? CRUOR_TITLEBAR_H : 0;
        int gx = 0, gy = 0;
        view_content_origin(fv, &gx, &gy);
        double lx = fv->geom.x + bw - gx + c->current.cursor_hint.x;
        double ly = fv->geom.y + bw + th - gy + c->current.cursor_hint.y;
        wlr_cursor_warp(server->cursor, NULL, lx, ly);
    }
    wlr_pointer_constraint_v1_send_deactivated(c);
}

static void maybe_activate_constraint(struct cruor_server *server) {
    if (server->locked || !server->focused_view || !server->ptr_constraints) {
        deactivate_constraint(server);
        return;
    }
    struct wlr_surface *fs = view_surface(server->focused_view);
    if (!fs) {
        deactivate_constraint(server);
        return;
    }
    struct wlr_pointer_constraint_v1 *c = wlr_pointer_constraints_v1_constraint_for_surface(
        server->ptr_constraints, fs, server->seat);
    if (c == server->active_constraint) return;
    deactivate_constraint(server);
    if (!c) return;
    server->active_constraint = c;
    wl_signal_add(&c->events.destroy, &server->constraint_destroy);
    wlr_pointer_constraint_v1_send_activated(c);
}

static void update_ime_focus(struct cruor_server *server, struct wlr_surface *surface) {
    struct cruor_text_input *ti;
    wl_list_for_each(ti, &server->text_inputs, link) {
        if (ti->ti->focused_surface && ti->ti->focused_surface != surface) {
            if (server->active_ti == ti) {
                server->active_ti = NULL;
                if (server->active_im) {
                    wlr_input_method_v2_send_deactivate(server->active_im);
                    wlr_input_method_v2_send_done(server->active_im);
                }
            }
            wlr_text_input_v3_send_leave(ti->ti);
        }
    }
    if (!surface) return;
    struct wl_client *sc = wl_resource_get_client(surface->resource);
    wl_list_for_each(ti, &server->text_inputs, link) {
        if (ti->ti->seat == server->seat &&
            wl_resource_get_client(ti->ti->resource) == sc &&
            ti->ti->focused_surface != surface) {
            wlr_text_input_v3_send_enter(ti->ti, surface);
        }
    }
}

static void focus_next_on_output(struct cruor_output *out, int dir) {
    if (!out) return;
    struct cruor_server *server = out->server;
    struct cruor_view *candidates[128];
    int count = 0;
    int cur_idx = -1;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (view_visible_on_output(v, out) && count < 128) {
            if (v == server->focused_view) cur_idx = count;
            candidates[count++] = v;
        }
    }
    if (count == 0) {
        server->focused_view = NULL;
        wlr_seat_keyboard_clear_focus(server->seat);
        update_ime_focus(server, NULL);
        deactivate_constraint(server);
        broadcast_ipc(server);
        return;
    }
    int next = 0;
    if (cur_idx >= 0) next = (cur_idx + dir + count) % count;
    focus_view(candidates[next]);
}

static void focus_view(struct cruor_view *view) {
    if (!view) return;
    struct cruor_server *server = view->server;
    if (server->locked) return;
    if (view->override_redirect) return;
    struct wlr_surface *surface = view_surface(view);
    if (!surface || !view->mapped || view->swallowed_by != NULL) return;
    if (view->minimized) {
        view->minimized = false;
        sync_view_layer(view);
        if (view->output) arrange_output_views(view->output);
    }
    if (!view->override_redirect && view->output && view->workspace != view->output->current_ws) return;

    struct cruor_layer *l;
    wl_list_for_each(l, &server->layers, link) {
        if (l->mapped && l->layer_surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE) {
            if (!view->output || !l->layer_surface->output || l->layer_surface->output == view->output->wlr_output) {
                return;
            }
        }
    }

    struct cruor_view *prev = server->focused_view;
    if (prev && prev != view) {
        view_set_activated(prev, false);
    }
    server->focused_view = view;
    if (!view->override_redirect) {
        wl_list_remove(&view->mru_link);
        wl_list_insert(&server->mru_views, &view->mru_link);
    }
    if (view->output) {
        server->active_out = view->output;
        if (view->workspace >= 0 && view->workspace < NUM_WORKSPACES) {
            view->output->urgent_mask &= ~(1u << view->workspace);
            sync_ext_workspaces(view->output);
        }
    }
    update_view_frame(prev);
    update_view_frame(view);
    view_set_activated(view, true);

    if (view_is_floating(view) || view->override_redirect || view->fullscreen) {
        wlr_scene_node_raise_to_top(&view->tree->node);
    }
    if (view->popup_tree) {
        wlr_scene_node_raise_to_top(&view->popup_tree->node);
    }

    maybe_activate_constraint(server);

    update_ime_focus(server, NULL);
    struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
    if (kb) {
        wlr_seat_keyboard_notify_enter(server->seat, surface, kb->keycodes, kb->num_keycodes, &kb->modifiers);
        if (server->seat->keyboard_state.focused_surface == surface &&
            server->seat->keyboard_state.focused_client != NULL) {
            update_ime_focus(server, surface);
        }
    }
    broadcast_ipc(server);
}

static void sync_output_visibility(struct cruor_output *out) {
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        wlr_scene_node_set_enabled(&out->ws_trees[i]->node, i == out->current_ws);
    }
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->views, link) {
        if (v->override_redirect || v->output != out) continue;
        if (!v->mapped || v->swallowed_by != NULL) {
            if (v->tree) wlr_scene_node_set_enabled(&v->tree->node, false);
            sync_view_popup_tree(v);
            continue;
        }
        wlr_scene_node_set_enabled(&v->tree->node, view_visible_on_output(v, out));
        sync_view_popup_tree(v);
    }
}

static bool apply_window_rules(struct cruor_view *v) {
    if (v->rules_applied || v->override_redirect) return false;
    v->rules_applied = true;
    bool want_center = false;
    struct cruor_output *out = view_output(v);
    const char *app = view_app_id(v);
    const char *ttl = view_title(v);
    for (int i = 0; i < v->server->config.n_rules; i++) {
        const struct cruor_window_rule *r = &v->server->config.rules[i];
        if ((app && *app && strcasestr(app, r->match)) || (ttl && *ttl && strcasestr(ttl, r->match))) {
            if (r->set_float) { v->floating = true; v->has_float_rule = true; }
            if (r->set_tile) { v->floating = false; v->has_float_rule = true; }
            if (r->set_fullscreen) v->fullscreen = true;
            if (r->set_no_border) v->no_border = true;
            if (r->ws_idx >= 0 && r->ws_idx < NUM_WORKSPACES) {
                v->workspace = r->ws_idx;
                v->has_ws_rule = true;
            }
            if (r->set_center) want_center = true;
        }
    }
    sync_view_layer(v);
    if (out) wlr_scene_node_set_enabled(&v->tree->node, view_visible_on_output(v, out));
    sync_view_popup_tree(v);
    return want_center;
}

static void switch_workspace_on_output(struct cruor_output *out, int ws) {
    if (!out || ws < 0 || ws >= NUM_WORKSPACES || ws == out->current_ws) return;
    struct cruor_server *server = out->server;
    out->current_ws = ws;
    out->urgent_mask &= ~(1u << ws);
    sync_output_visibility(out);
    sync_ext_workspaces(out);

    server->active_out = out;
    server->focused_view = NULL;
    deactivate_constraint(server);
    update_idle_inhibitors(server);
    struct cruor_view *match = mru_candidate(out, NULL);
    arrange_output_views(out);
    if (match) {
        focus_view(match);
    } else {
        wlr_seat_keyboard_clear_focus(server->seat);
        update_ime_focus(server, NULL);
        broadcast_ipc(server);
    }
}

static void move_focused_to_ws(struct cruor_server *server, int ws) {
    if (ws < 0 || ws >= NUM_WORKSPACES) return;
    struct cruor_view *v = server->focused_view;
    if (!v || v->override_redirect || !v->output || v->workspace == ws) return;

    struct cruor_output *out = v->output;
    v->workspace = ws;
    if (v->swallowed_parent) {
        v->swallowed_parent->workspace = ws;
        sync_view_layer(v->swallowed_parent);
    }
    sync_view_layer(v);
    sync_output_visibility(out);

    server->focused_view = NULL;
    deactivate_constraint(server);
    struct cruor_view *fallback = mru_candidate(out, NULL);
    arrange_output_views(out);
    if (fallback) {
        focus_view(fallback);
    } else {
        wlr_seat_keyboard_clear_focus(server->seat);
        update_ime_focus(server, NULL);
        broadcast_ipc(server);
    }
}

static void move_focused_to_next_output(struct cruor_server *server) {
    struct cruor_view *v = server->focused_view;
    struct cruor_output *src = v ? view_output(v) : active_output(server);
    if (!v || !src || v->override_redirect) return;
    struct cruor_output *dst = next_output_after(server, src);
    if (dst == src) return;

    if (v->foreign && src->wlr_output) wlr_foreign_toplevel_handle_v1_output_leave(v->foreign, src->wlr_output);
    v->output = dst;
    v->workspace = dst->current_ws;
    if (v->swallowed_parent) {
        v->swallowed_parent->output = dst;
        v->swallowed_parent->workspace = dst->current_ws;
        sync_view_layer(v->swallowed_parent);
    }
    sync_view_layer(v);
    if (v->foreign && dst->wlr_output) wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, dst->wlr_output);
    notify_view_scale(v);

    struct wlr_box db = {0};
    wlr_output_layout_get_box(server->output_layout, dst->wlr_output, &db);
    if (view_is_floating(v)) {
        v->maximized = false;
        v->float_geom.x = dst->usable_area.x + (dst->usable_area.width - v->float_geom.width) / 2;
        v->float_geom.y = dst->usable_area.y + (dst->usable_area.height - v->float_geom.height) / 2;
    }
    wlr_cursor_warp(server->cursor, NULL, db.x + db.width * 0.5, db.y + db.height * 0.5);
    server->active_out = dst;

    arrange_output_views(src);
    arrange_output_views(dst);
    update_idle_inhibitors(server);
    focus_view(v);
}

static void arrange_output_views(struct cruor_output *out) {
    if (!out) return;
    struct cruor_server *server = out->server;

    int ow, oh;
    wlr_output_effective_resolution(out->wlr_output, &ow, &oh);
    struct wlr_box ob = {0};
    wlr_output_layout_get_box(server->output_layout, out->wlr_output, &ob);
    struct wlr_box area = out->usable_area;
    if (area.width <= 0 || area.height <= 0) area = ob;

    sync_output_visibility(out);

    size_t cap = 64, n_tiled = 0;
    struct cruor_view **tiled = malloc(cap * sizeof(*tiled));
    if (!tiled) return;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!view_visible_on_output(v, out)) continue;
        if (!v->floating && v->auto_floated) {
            v->auto_floated = false;
        }
        sync_view_layer(v);
        if (v->fullscreen) {
            view_configure_geom(v, ob.x, ob.y, ow, oh);
            wlr_scene_node_raise_to_top(&v->tree->node);
            if (v->popup_tree) wlr_scene_node_raise_to_top(&v->popup_tree->node);
            continue;
        }
        if (view_is_floating(v)) {
            if (v->maximized) {
                view_configure_geom(v, area.x, area.y, area.width, area.height);
            } else {
                struct wlr_box clamped = v->float_geom;
                clamp_float_geom(v, &clamped);
                view_configure_geom(v, clamped.x, clamped.y, clamped.width, clamped.height);
            }
            continue;
        }
        if (n_tiled == cap) {
            size_t ncap = cap * 2;
            struct cruor_view **nt = realloc(tiled, ncap * sizeof(*tiled));
            if (!nt) continue;
            tiled = nt;
            cap = ncap;
        }
        tiled[n_tiled++] = v;
    }

    if (n_tiled == 0) {
        free(tiled);
        return;
    }

    bool removed_any = true;
    while (removed_any && n_tiled >= 2) {
        removed_any = false;
        int slot_gap = server->theme.gap;
        int suw = area.width - 2 * slot_gap;
        int suh = area.height - 2 * slot_gap;
        float smr = out->ws_master_ratio[out->current_ws];
        if (smr < 0.25f || smr > 0.85f) smr = server->master_ratio;
        size_t snm = (size_t)server->nmaster < n_tiled ? (size_t)server->nmaster : n_tiled;
        size_t sns = n_tiled > snm ? n_tiled - snm : 0;
        int smw = sns > 0 ? (int)((float)(suw - slot_gap) * smr) : suw;
        int ssw = sns > 0 ? (suw - smw - slot_gap) : 0;
        int smh = snm > 0 ? (suh - slot_gap * (int)(snm - 1)) / (int)snm : suh;
        int ssh = sns > 0 ? (suh - slot_gap * (int)(sns - 1)) / (int)sns : suh;
        size_t kept = 0;
        for (size_t i = 0; i < n_tiled; i++) {
            struct cruor_view *tv = tiled[i];
            int min_w = 0, min_h = 0;
            view_size_hints(tv, &min_w, &min_h, NULL, NULL);
            int bw = view_border_width(tv);
            int alloc_w = (i < snm) ? smw : ssw;
            int alloc_h = (i < snm) ? smh : ssh;
            bool too_big = (!tv->has_float_rule && !tv->user_tiled && (min_w > 0 || min_h > 0) &&
                            ((min_w > 0 && min_w + 2 * bw > alloc_w) ||
                             (min_h > 0 && min_h + 2 * bw > alloc_h)));
            if (too_big && (kept + (n_tiled - i - 1)) >= 1) {
                tv->auto_floated = true;
                int th = view_has_titlebar(tv) ? CRUOR_TITLEBAR_H : 0;
                int fw = (min_w > 0 ? min_w : 420) + 2 * bw;
                int fh = (min_h > 0 ? min_h : 320) + 2 * bw + th;
                tv->float_geom = (struct wlr_box){
                    area.x + (area.width - fw) / 2,
                    area.y + (area.height - fh) / 2,
                    fw, fh,
                };
                clamp_float_geom(tv, &tv->float_geom);
                sync_view_layer(tv);
                view_configure_geom(tv, tv->float_geom.x, tv->float_geom.y, tv->float_geom.width, tv->float_geom.height);
                removed_any = true;
                continue;
            }
            tiled[kept++] = tv;
        }
        n_tiled = kept;
    }

    int gap = (server->config.smart_gaps && n_tiled == 1) ? 0 : server->theme.gap;
    int ux = area.x + gap;
    int uy = area.y + gap;
    int uw = area.width - 2 * gap;
    int uh = area.height - 2 * gap;
    if (uw < 64) uw = 64;
    if (uh < 64) uh = 64;

    if (n_tiled == 1) {
        view_configure_geom(tiled[0], ux, uy, uw, uh);
        free(tiled);
        return;
    }

    size_t nmaster = (size_t)server->nmaster < n_tiled ? (size_t)server->nmaster : n_tiled;
    if (nmaster == n_tiled) {
        int y = uy;
        int each = (uh - gap * (int)(n_tiled - 1)) / (int)n_tiled;
        for (size_t i = 0; i < n_tiled; i++) {
            int h = (i == n_tiled - 1) ? (uy + uh - y) : each;
            view_configure_geom(tiled[i], ux, y, uw, h);
            y += h + gap;
        }
        free(tiled);
        return;
    }

    float mr = out->ws_master_ratio[out->current_ws];
    if (mr < 0.25f || mr > 0.85f) mr = server->master_ratio;
    int avail_w = uw - gap;
    int master_w = (int)((float)avail_w * mr);
    int min_master = 0, min_stack = 0;
    for (size_t i = 0; i < nmaster; i++) {
        int mw = 0;
        view_size_hints(tiled[i], &mw, NULL, NULL, NULL);
        int bw = view_border_width(tiled[i]);
        if (mw > 0 && mw + 2 * bw > min_master) min_master = mw + 2 * bw;
    }
    for (size_t i = nmaster; i < n_tiled; i++) {
        int sw = 0;
        view_size_hints(tiled[i], &sw, NULL, NULL, NULL);
        int bw = view_border_width(tiled[i]);
        if (sw > 0 && sw + 2 * bw > min_stack) min_stack = sw + 2 * bw;
    }
    int lo = (int)((float)avail_w * 0.25f);
    int hi = (int)((float)avail_w * 0.85f);
    if (min_master > master_w && min_master <= hi && (avail_w - min_master) >= min_stack) {
        master_w = min_master;
    } else if (min_stack > (avail_w - master_w) && (avail_w - min_stack) >= lo && (avail_w - min_stack) >= min_master) {
        master_w = avail_w - min_stack;
    }
    if (master_w < lo) master_w = lo;
    if (master_w > hi) master_w = hi;

    int my = uy;
    int mh_each = (uh - gap * (int)(nmaster - 1)) / (int)nmaster;
    for (size_t i = 0; i < nmaster; i++) {
        int h = (i == nmaster - 1) ? (uy + uh - my) : mh_each;
        view_configure_geom(tiled[i], ux, my, master_w, h);
        my += h + gap;
    }

    int stack_x = ux + master_w + gap;
    int stack_w = uw - master_w - gap;
    size_t n_stack = n_tiled - nmaster;
    int each_h = (uh - gap * (int)(n_stack - 1)) / (int)n_stack;
    int y = uy;
    for (size_t i = 0; i < n_stack; i++) {
        int h = (i == n_stack - 1) ? (uy + uh - y) : each_h;
        view_configure_geom(tiled[nmaster + i], stack_x, y, stack_w, h);
        y += h + gap;
    }
    free(tiled);
}

static void arrange_output(struct cruor_output *out) {
    struct wlr_box full = {0};
    wlr_output_layout_get_box(out->server->output_layout, out->wlr_output, &full);
    struct wlr_box usable = full;

    apply_wallpaper_to_output(out);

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
    arrange_output_views(out);
    reconfigure_lock_surfaces(server);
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

static void toggle_view_floating(struct cruor_view *v, bool preserve_geom) {
    if (!v || v->override_redirect || v->fullscreen) return;
    struct cruor_output *out = view_output(v);
    if (out && out->ws_modes[v->workspace] == WS_MODE_FLOAT) return;
    v->floating = !(v->floating || v->auto_floated);
    v->auto_floated = false;
    v->user_tiled = !v->floating;
    v->maximized = false;
    if (v->floating) {
        if (preserve_geom) {
            v->float_geom = v->geom;
            if (view_has_titlebar(v)) {
                v->float_geom.height += CRUOR_TITLEBAR_H;
            }
            clamp_float_geom(v, &v->float_geom);
        } else if (v->float_geom.width < 120 || v->float_geom.height < 80) {
            init_float_geom(v, v->geom.width > 240 ? v->geom.width * 3 / 4 : 0,
                            v->geom.height > 180 ? v->geom.height * 3 / 4 : 0, false);
        } else if (!v->has_ssd_deco && !v->is_xwayland) {
            clamp_float_geom(v, &v->float_geom);
        } else {
            clamp_float_geom(v, &v->float_geom);
        }
        sync_view_layer(v);
        wlr_scene_node_raise_to_top(&v->tree->node);
    } else if (out) {
        sync_view_layer(v);
    }
    if (out) arrange_output_views(out);
    broadcast_ipc(v->server);
}

static void toggle_view_maximize(struct cruor_view *v) {
    if (!v || v->override_redirect || v->fullscreen) return;
    if (!view_is_floating(v)) return;
    if (!v->maximized) {
        v->restore_geom = v->float_geom;
        v->maximized = true;
    } else {
        v->maximized = false;
        if (v->restore_geom.width >= 120 && v->restore_geom.height >= 80) {
            v->float_geom = v->restore_geom;
        }
    }
    if (v->output) arrange_output_views(v->output);
    broadcast_ipc(v->server);
}

static void set_workspace_mode(struct cruor_output *out, enum ws_mode new_mode) {
    if (!out) return;
    int ws = out->current_ws;
    if (out->ws_modes[ws] == new_mode) return;
    out->ws_modes[ws] = new_mode;
    struct cruor_server *server = out->server;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->mapped || v->override_redirect || v->output != out || v->workspace != ws) continue;
        if (new_mode == WS_MODE_FLOAT) {
            if (!v->floating) {
                if (v->float_geom.width < 120 || v->float_geom.height < 80) {
                    init_float_geom(v, 0, 0, false);
                }
            }
        } else {
            if (!v->floating) {
                v->maximized = false;
            }
        }
        sync_view_layer(v);
    }
    arrange_output_views(out);
    if (server->focused_view && view_visible_on_output(server->focused_view, out)) {
        update_view_frame(server->focused_view);
        if (new_mode == WS_MODE_FLOAT) {
            wlr_scene_node_raise_to_top(&server->focused_view->tree->node);
        }
    }
    broadcast_ipc(server);
}

static void toggle_workspace_mode(struct cruor_output *out) {
    if (!out) return;
    enum ws_mode cur = out->ws_modes[out->current_ws];
    set_workspace_mode(out, cur == WS_MODE_TILE ? WS_MODE_FLOAT : WS_MODE_TILE);
}

static void focus_next_output(struct cruor_server *server) {
    int count = wl_list_length(&server->outputs);
    if (count <= 1) return;
    struct cruor_output *cur = active_output(server);
    struct cruor_output *out = next_output_after(server, cur);
    server->active_out = out;
    if (out) {
        struct wlr_box ob = {0};
        wlr_output_layout_get_box(server->output_layout, out->wlr_output, &ob);
        wlr_cursor_warp(server->cursor, NULL, ob.x + ob.width * 0.5, ob.y + ob.height * 0.5);
        struct cruor_view *m = mru_candidate(out, NULL);
        if (m) focus_view(m);
        else {
            server->focused_view = NULL;
            wlr_seat_keyboard_clear_focus(server->seat);
            update_ime_focus(server, NULL);
            broadcast_ipc(server);
        }
    }
}

static void close_view(struct cruor_view *v) {
    if (!v) return;
    if (!v->is_xwayland) {
        if (v->xdg) wlr_xdg_toplevel_send_close(v->xdg);
    } else {
#ifdef HAVE_XWAYLAND
        if (v->xwl) wlr_xwayland_surface_close(v->xwl);
#endif
    }
}

static void close_focused_view(struct cruor_server *server) {
    close_view(server->focused_view);
}

static bool run_action(struct cruor_server *server, const struct cruor_keybind *b) {
    struct cruor_output *out = active_output(server);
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
    case CRUOR_ACT_TOGGLE_MODE:
        toggle_workspace_mode(out);
        return true;
    case CRUOR_ACT_TOGGLE_FLOAT:
        toggle_view_floating(server->focused_view, false);
        return true;
    case CRUOR_ACT_MAXIMIZE:
        toggle_view_maximize(server->focused_view);
        return true;
    case CRUOR_ACT_FULLSCREEN:
        if (server->focused_view) {
            set_view_fullscreen(server->focused_view, !server->focused_view->fullscreen);
        }
        return true;
    case CRUOR_ACT_FOCUS_NEXT:
        focus_next_on_output(out, 1);
        return true;
    case CRUOR_ACT_FOCUS_PREV:
        focus_next_on_output(out, -1);
        return true;
    case CRUOR_ACT_MASTER_PROMOTE:
        if (server->focused_view && !view_is_floating(server->focused_view)) {
            struct cruor_output *vo = view_output(server->focused_view);
            wl_list_remove(&server->focused_view->link);
            wl_list_insert(&server->views, &server->focused_view->link);
            if (vo) arrange_output_views(vo);
        }
        return true;
    case CRUOR_ACT_MASTER_GROW: {
        struct cruor_output *vo = server->focused_view ? view_output(server->focused_view) : out;
        if (vo) {
            float *mr = &vo->ws_master_ratio[vo->current_ws];
            *mr += 0.05f;
            if (*mr > 0.85f) *mr = 0.85f;
            arrange_output_views(vo);
        }
        return true;
    }
    case CRUOR_ACT_MASTER_SHRINK: {
        struct cruor_output *vo = server->focused_view ? view_output(server->focused_view) : out;
        if (vo) {
            float *mr = &vo->ws_master_ratio[vo->current_ws];
            *mr -= 0.05f;
            if (*mr < 0.25f) *mr = 0.25f;
            arrange_output_views(vo);
        }
        return true;
    }
    case CRUOR_ACT_OUTPUT_FOCUS_NEXT:
        focus_next_output(server);
        return true;
    case CRUOR_ACT_OUTPUT_MOVE_NEXT:
        move_focused_to_next_output(server);
        return true;
    case CRUOR_ACT_KB_NEXT:
        cycle_kb_layout(server);
        return true;
    case CRUOR_ACT_WS:
        switch_workspace_on_output(out, b->ws_idx);
        return true;
    case CRUOR_ACT_MOVE_WS:
        move_focused_to_ws(server, b->ws_idx);
        return true;
    default:
        return false;
    }
}

static void resize_focused_by(struct cruor_server *server, int dw, int dh) {
    struct cruor_view *v = server->focused_view;
    if (!v || v->fullscreen || v->override_redirect) return;
    if (view_is_floating(v) && !v->maximized) {
        v->float_geom.width += dw;
        v->float_geom.height += dh;
        clamp_float_geom(v, &v->float_geom);
        view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
    } else if (dw != 0 && v->output) {
        float *mr = &v->output->ws_master_ratio[v->workspace];
        *mr += (dw > 0) ? 0.03f : -0.03f;
        if (*mr < 0.25f) *mr = 0.25f;
        if (*mr > 0.85f) *mr = 0.85f;
        arrange_output_views(v->output);
    }
}

static void keyboard_handle_modifiers(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_keyboard *kb = wl_container_of(listener, kb, modifiers);
    wlr_seat_set_keyboard(kb->server->seat, kb->wlr_keyboard);
    wlr_seat_keyboard_notify_modifiers(kb->server->seat, &kb->wlr_keyboard->modifiers);
    broadcast_ipc(kb->server);
}

static void kb_mark_consumed(struct cruor_keyboard *kb, uint32_t keycode) {
    for (int i = 0; i < kb->n_consumed_keys; i++) {
        if (kb->consumed_keys[i] == keycode) return;
    }
    if (kb->n_consumed_keys < 16) kb->consumed_keys[kb->n_consumed_keys++] = keycode;
}

static bool kb_take_consumed(struct cruor_keyboard *kb, uint32_t keycode) {
    for (int i = 0; i < kb->n_consumed_keys; i++) {
        if (kb->consumed_keys[i] == keycode) {
            kb->consumed_keys[i] = kb->consumed_keys[--kb->n_consumed_keys];
            return true;
        }
    }
    return false;
}

static void update_seat_caps(struct cruor_server *server) {
    uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
    if (!wl_list_empty(&server->keyboards)) caps |= WL_SEAT_CAPABILITY_KEYBOARD;
    wlr_seat_set_capabilities(server->seat, caps);
}

static void keyboard_handle_key(struct wl_listener *listener, void *data) {
    struct cruor_keyboard *kb = wl_container_of(listener, kb, key);
    struct cruor_server *server = kb->server;
    struct wlr_keyboard_key_event *ev = data;

    if (server->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
    }

    if (ev->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
        if (kb_take_consumed(kb, ev->keycode)) return;
        wlr_seat_set_keyboard(server->seat, kb->wlr_keyboard);
        wlr_seat_keyboard_notify_key(server->seat, ev->time_msec, ev->keycode, ev->state);
        return;
    }

    if (server->locked && kb->is_virtual) return;

    uint32_t keycode = ev->keycode + 8;
    struct xkb_state *xkb_st = kb->wlr_keyboard->xkb_state;
    const xkb_keysym_t *syms = NULL;
    int nsyms = xkb_state_key_get_syms(xkb_st, keycode, &syms);

    for (int i = 0; i < nsyms; i++) {
        if (syms[i] >= XKB_KEY_XF86Switch_VT_1 && syms[i] <= XKB_KEY_XF86Switch_VT_12) {
            if (!server->locked && server->session) {
                unsigned vt = (unsigned)(syms[i] - XKB_KEY_XF86Switch_VT_1 + 1);
                wlr_session_change_vt(server->session, vt);
            }
            kb_mark_consumed(kb, ev->keycode);
            return;
        }
    }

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
    if (!server->locked) {
        uint32_t mods = wlr_keyboard_get_modifiers(kb->wlr_keyboard);
        const struct cruor_keybind *b = cruor_config_match_bind(
            &server->config, mods, syms, nsyms, base_syms, nbase, l0_syms, nl0);
        if (b) handled = run_action(server, b);
    }
    if (handled) {
        kb_mark_consumed(kb, ev->keycode);
    } else {
        wlr_seat_set_keyboard(server->seat, kb->wlr_keyboard);
        wlr_seat_keyboard_notify_key(server->seat, ev->time_msec, ev->keycode, ev->state);
    }
}

static void keyboard_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_keyboard *kb = wl_container_of(listener, kb, destroy);
    struct cruor_server *server = kb->server;
    wl_list_remove(&kb->modifiers.link);
    wl_list_remove(&kb->key.link);
    wl_list_remove(&kb->destroy.link);
    wl_list_remove(&kb->link);
    free(kb);
    if (!server->shutting_down) update_seat_caps(server);
}

static void server_new_keyboard(struct cruor_server *server, struct wlr_input_device *dev) {
    struct wlr_keyboard *wlr_kb = wlr_keyboard_from_input_device(dev);
    struct cruor_keyboard *kb = calloc(1, sizeof(*kb));
    if (!kb) return;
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

static void pointer_dev_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_pointer_dev *pd = wl_container_of(listener, pd, destroy);
    wl_list_remove(&pd->destroy.link);
    wl_list_remove(&pd->link);
    free(pd);
}

static void server_new_input(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_input);
    struct wlr_input_device *dev = data;
    if (dev->type == WLR_INPUT_DEVICE_KEYBOARD) {
        server_new_keyboard(server, dev);
    } else if (dev->type == WLR_INPUT_DEVICE_POINTER) {
        configure_pointer_device(server, dev);
        struct cruor_pointer_dev *pd = calloc(1, sizeof(*pd));
        if (pd) {
            pd->server = server;
            pd->dev = dev;
            pd->destroy.notify = pointer_dev_destroy;
            wl_signal_add(&dev->events.destroy, &pd->destroy);
            wl_list_insert(&server->pointer_devs, &pd->link);
        }
        wlr_cursor_attach_input_device(server->cursor, dev);
    }
    update_seat_caps(server);
}

static void handle_new_vptr(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_vptr);
    if (server->locked) return;
    struct wlr_virtual_pointer_v1_new_pointer_event *ev = data;
    struct wlr_input_device *dev = &ev->new_pointer->pointer.base;
    wlr_cursor_attach_input_device(server->cursor, dev);
    if (ev->suggested_output) wlr_cursor_map_input_to_output(server->cursor, dev, ev->suggested_output);
}

static void handle_new_vkb(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_vkb);
    if (server->locked) return;
    struct wlr_virtual_keyboard_v1 *vkb = data;
    server_new_keyboard(server, &vkb->keyboard.base);
    struct cruor_keyboard *kb;
    wl_list_for_each(kb, &server->keyboards, link) {
        if (kb->wlr_keyboard == &vkb->keyboard) { kb->is_virtual = true; break; }
    }
    uint32_t caps = WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD;
    wlr_seat_set_capabilities(server->seat, caps);
}

static void seat_request_cursor(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, request_cursor);
    struct wlr_seat_pointer_request_set_cursor_event *ev = data;
    if (server->seat->pointer_state.focused_client == ev->seat_client) {
        wlr_cursor_set_surface(server->cursor, ev->surface, ev->hotspot_x, ev->hotspot_y);
    }
}

static void handle_cursor_shape_req(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_shape_req);
    struct wlr_cursor_shape_manager_v1_request_set_shape_event *ev = data;
    if (server->locked) return;
    if (server->seat->pointer_state.focused_client == ev->seat_client) {
        const char *name = wlr_cursor_shape_v1_name(ev->shape);
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, name ? name : "default");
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
    struct wlr_scene_node *root = server->locked ? &server->lock_tree->node : &server->scene->tree.node;
    struct wlr_scene_node *node = wlr_scene_node_at(root, lx, ly, sx, sy);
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
    if (server->cursor_mode == CURSOR_RESIZE && server->grabbed_view && !server->grabbed_view->is_xwayland && server->grabbed_view->xdg) {
        wlr_xdg_toplevel_set_resizing(server->grabbed_view->xdg, false);
    }
    server->cursor_mode = CURSOR_PASSTHROUGH;
    server->grabbed_view = NULL;
    server->split_out = NULL;
    server->wm_cursor_active = false;
}

static bool find_tile_split_x(struct cruor_output *out, double lx, double ly,
                              int *out_ux, int *out_avail_w, int *out_gap) {
    if (!out || out->ws_modes[out->current_ws] != WS_MODE_TILE) return false;
    struct cruor_server *server = out->server;
    int gap = server->theme.gap;
    struct wlr_box a = out->usable_area;
    int ux = a.x + gap;
    int uy = a.y + gap;
    int uw = a.width - 2 * gap;
    int uh = a.height - 2 * gap;
    if (uw <= 0 || uh <= 0 || ly < uy || ly > uy + uh) return false;

    size_t n_tiled = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (view_visible_on_output(v, out) && !view_is_floating(v) && !v->fullscreen) {
            n_tiled++;
        }
    }
    if (n_tiled < 2) return false;
    size_t nmaster = (size_t)server->nmaster < n_tiled ? (size_t)server->nmaster : n_tiled;
    if (nmaster >= n_tiled) return false;

    int avail_w = uw - gap;
    if (avail_w <= 0) return false;
    float mr = out->ws_master_ratio[out->current_ws];
    if (mr < 0.25f || mr > 0.85f) mr = server->master_ratio;
    int master_w = (int)((float)avail_w * mr);
    int min_master = 0, min_stack = 0;
    size_t ti = 0;
    wl_list_for_each(v, &server->views, link) {
        if (!view_visible_on_output(v, out) || view_is_floating(v) || v->fullscreen) continue;
        int mw = 0;
        view_size_hints(v, &mw, NULL, NULL, NULL);
        int bw = view_border_width(v);
        if (mw > 0) {
            if (ti < nmaster) {
                if (mw + 2 * bw > min_master) min_master = mw + 2 * bw;
            } else {
                if (mw + 2 * bw > min_stack) min_stack = mw + 2 * bw;
            }
        }
        ti++;
    }
    int lo = (int)((float)avail_w * 0.25f);
    int hi = (int)((float)avail_w * 0.85f);
    if (min_master > master_w && min_master <= hi && (avail_w - min_master) >= min_stack) {
        master_w = min_master;
    } else if (min_stack > (avail_w - master_w) && (avail_w - min_stack) >= lo && (avail_w - min_stack) >= min_master) {
        master_w = avail_w - min_stack;
    }
    if (master_w < lo) master_w = lo;
    if (master_w > hi) master_w = hi;

    double split_x = (double)ux + (double)master_w + (double)gap * 0.5;
    double tol = gap > 6 ? (double)gap * 0.5 + 4.0 : (gap <= 2 ? 4.0 : 5.0);
    if (fabs(lx - split_x) <= tol) {
        if (out_ux) *out_ux = ux;
        if (out_avail_w) *out_avail_w = avail_w;
        if (out_gap) *out_gap = gap;
        return true;
    }
    return false;
}

static uint32_t border_resize_edges(const struct cruor_view *v, double lx, double ly) {
    if (!v || !view_is_floating(v) || v->fullscreen || v->maximized || v->override_redirect) return 0;
    int bw = view_border_width(v);
    int inside = bw > 2 ? bw : 2;
    int outside = 6;
    int corner = 16;
    int fw = v->frame_w > 0 ? v->frame_w : v->geom.width;
    int fh = v->frame_h > 0 ? v->frame_h : v->geom.height;
    double x0 = v->geom.x, y0 = v->geom.y;
    double x1 = x0 + fw, y1 = y0 + fh;
    if (lx < x0 - outside || lx > x1 + outside || ly < y0 - outside || ly > y1 + outside) return 0;

    bool on_l = (lx <= x0 + inside);
    bool on_r = (lx >= x1 - inside);
    bool on_t = (ly <= y0 + inside);
    bool on_b = (ly >= y1 - inside);
    if (!on_l && !on_r && !on_t && !on_b) return 0;

    uint32_t edges = 0;
    if (on_l || ((on_t || on_b) && lx <= x0 + corner)) edges |= WLR_EDGE_LEFT;
    else if (on_r || ((on_t || on_b) && lx >= x1 - corner)) edges |= WLR_EDGE_RIGHT;
    if (on_t || ((on_l || on_r) && ly <= y0 + corner)) edges |= WLR_EDGE_TOP;
    else if (on_b || ((on_l || on_r) && ly >= y1 - corner)) edges |= WLR_EDGE_BOTTOM;
    return edges;
}

static const char *xcursor_for_edges(uint32_t edges) {
    if ((edges & WLR_EDGE_TOP) && (edges & WLR_EDGE_LEFT)) return "top_left_corner";
    if ((edges & WLR_EDGE_TOP) && (edges & WLR_EDGE_RIGHT)) return "top_right_corner";
    if ((edges & WLR_EDGE_BOTTOM) && (edges & WLR_EDGE_LEFT)) return "bottom_left_corner";
    if ((edges & WLR_EDGE_BOTTOM) && (edges & WLR_EDGE_RIGHT)) return "bottom_right_corner";
    if (edges & WLR_EDGE_LEFT) return "left_side";
    if (edges & WLR_EDGE_RIGHT) return "right_side";
    if (edges & WLR_EDGE_TOP) return "top_side";
    if (edges & WLR_EDGE_BOTTOM) return "bottom_side";
    return "default";
}

static bool point_in_titlebar(const struct cruor_view *v, double lx, double ly, int *out_btn) {
    if (out_btn) *out_btn = 0;
    if (!view_has_titlebar(v)) return false;
    int bw = view_border_width(v);
    int fw = v->frame_w > 0 ? v->frame_w : v->geom.width;
    double bx = lx - v->geom.x;
    double by = ly - v->geom.y;
    if (bx < bw || bx >= fw - bw) return false;
    if (by < bw || by >= bw + CRUOR_TITLEBAR_H) return false;
    if (out_btn) {
        int tb_w = fw - 2 * bw;
        if (tb_w >= CRUOR_BTN_W * 4) {
            if (bx >= fw - bw - CRUOR_BTN_W) *out_btn = 2;
            else if (bx >= fw - bw - CRUOR_BTN_W * 2) *out_btn = 1;
            else if (bx >= fw - bw - CRUOR_BTN_W * 3) *out_btn = 3;
        } else if (tb_w >= CRUOR_BTN_W * 3) {
            if (bx >= fw - bw - CRUOR_BTN_W) *out_btn = 2;
            else if (bx >= fw - bw - CRUOR_BTN_W * 2) *out_btn = 1;
        }
    }
    return true;
}

static void snap_to_edges(struct cruor_output *out, int *nx, int *ny, int w, int h) {
    if (!out) return;
    const int thr = 12;
    struct wlr_box a = out->usable_area;
    if (abs(*nx - a.x) < thr) *nx = a.x;
    if (abs(*ny - a.y) < thr) *ny = a.y;
    if (abs((*nx + w) - (a.x + a.width)) < thr) *nx = a.x + a.width - w;
    if (abs((*ny + h) - (a.y + a.height)) < thr) *ny = a.y + a.height - h;
}

static void move_view_to_output(struct cruor_view *v, struct cruor_output *dst) {
    if (!v || !dst || v->output == dst) return;
    struct cruor_output *src = v->output;
    if (v->foreign && src && src->wlr_output) {
        wlr_foreign_toplevel_handle_v1_output_leave(v->foreign, src->wlr_output);
    }
    v->output = dst;
    v->workspace = dst->current_ws;
    if (v->swallowed_parent) {
        v->swallowed_parent->output = dst;
        v->swallowed_parent->workspace = dst->current_ws;
        sync_view_layer(v->swallowed_parent);
    }
    sync_view_layer(v);
    if (v->foreign && dst->wlr_output) {
        wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, dst->wlr_output);
    }
    notify_view_scale(v);
    v->server->active_out = dst;
}

static void btn_mark_consumed(struct cruor_server *server, uint32_t btn) {
    for (int i = 0; i < server->n_consumed_btns; i++) {
        if (server->consumed_btns[i] == btn) return;
    }
    if (server->n_consumed_btns < 16) server->consumed_btns[server->n_consumed_btns++] = btn;
}

static bool btn_take_consumed(struct cruor_server *server, uint32_t btn) {
    for (int i = 0; i < server->n_consumed_btns; i++) {
        if (server->consumed_btns[i] == btn) {
            server->consumed_btns[i] = server->consumed_btns[--server->n_consumed_btns];
            return true;
        }
    }
    return false;
}

static void process_cursor_motion(struct cruor_server *server, uint32_t time_msec) {
    if (server->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
    }
    if (server->cursor_mode == CURSOR_SPLIT_RESIZE && server->split_out) {
        struct cruor_output *so = server->split_out;
        if (server->split_avail_w > 0) {
            float mr = (float)((server->cursor->x - (double)server->split_ux - (double)server->split_gap * 0.5) / (double)server->split_avail_w);
            if (mr < 0.25f) mr = 0.25f;
            if (mr > 0.85f) mr = 0.85f;
            so->ws_master_ratio[so->current_ws] = mr;
            int64_t now_ms = now_mono_ms();
            if (now_ms - server->last_motion_cfg_ms >= 16) {
                server->last_motion_cfg_ms = now_ms;
                arrange_output_views(so);
            }
        }
        return;
    }
    if (server->cursor_mode == CURSOR_MOVE && server->grabbed_view) {
        struct cruor_view *v = server->grabbed_view;
        struct cruor_output *cur_out = output_at_point(server, server->cursor->x, server->cursor->y);
        int nx = (int)(server->cursor->x - server->grab_x);
        int ny = (int)(server->cursor->y - server->grab_y);
        int fw = v->frame_w > 0 ? v->frame_w : v->float_geom.width;
        int fh = v->frame_h > 0 ? v->frame_h : v->float_geom.height;
        snap_to_edges(cur_out, &nx, &ny, fw, fh);
        if (cur_out && cur_out->usable_area.width > 0 && cur_out->usable_area.height > 0) {
            struct wlr_box a = cur_out->usable_area;
            if (fw <= a.width) {
                if (nx + fw > a.x + a.width) nx = a.x + a.width - fw;
                if (nx < a.x) nx = a.x;
            }
            if (fh <= a.height) {
                if (ny + fh > a.y + a.height) ny = a.y + a.height - fh;
                if (ny < a.y) ny = a.y;
            } else if (ny < a.y) {
                ny = a.y;
            }
        }
        v->float_geom.x = nx;
        v->float_geom.y = ny;
        if (cur_out && cur_out != v->output) {
            move_view_to_output(v, cur_out);
        }
        int64_t now_ms = now_mono_ms();
        if (now_ms - server->last_motion_cfg_ms >= 16) {
            server->last_motion_cfg_ms = now_ms;
            view_configure_geom(v, nx, ny, v->float_geom.width, v->float_geom.height);
        } else {
            v->geom.x = nx;
            v->geom.y = ny;
            wlr_scene_node_set_position(&v->tree->node, nx, ny);
            sync_view_popup_tree(v);
        }
        return;
    }
    if (server->cursor_mode == CURSOR_RESIZE && server->grabbed_view) {
        struct cruor_view *v = server->grabbed_view;
        double dx = server->cursor->x - server->grab_x;
        double dy = server->cursor->y - server->grab_y;
        struct wlr_box nb = server->grab_geobox;
        int bw = view_border_width(v);
        int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
        int min_cw = 160, min_ch = 100, max_cw = 0, max_ch = 0;
        view_size_hints(v, &min_cw, &min_ch, &max_cw, &max_ch);
        if (min_cw < 160) min_cw = 160;
        if (min_ch < 100) min_ch = 100;
        int min_w = min_cw + 2 * bw;
        int min_h = min_ch + 2 * bw + th;
        int max_w = max_cw > 0 ? max_cw + 2 * bw : 0;
        int max_h = max_ch > 0 ? max_ch + 2 * bw + th : 0;

        if (server->resize_edges & WLR_EDGE_TOP) {
            int max_y = nb.y + nb.height - min_h;
            nb.y += (int)dy;
            nb.height -= (int)dy;
            if (nb.y > max_y) { nb.y = max_y; nb.height = min_h; }
            if (max_h > 0 && nb.height > max_h) { nb.y = nb.y + nb.height - max_h; nb.height = max_h; }
        }
        if (server->resize_edges & WLR_EDGE_BOTTOM) {
            nb.height += (int)dy;
            if (nb.height < min_h) nb.height = min_h;
            if (max_h > 0 && nb.height > max_h) nb.height = max_h;
        }
        if (server->resize_edges & WLR_EDGE_LEFT) {
            int max_x = nb.x + nb.width - min_w;
            nb.x += (int)dx;
            nb.width -= (int)dx;
            if (nb.x > max_x) { nb.x = max_x; nb.width = min_w; }
            if (max_w > 0 && nb.width > max_w) { nb.x = nb.x + nb.width - max_w; nb.width = max_w; }
        }
        if (server->resize_edges & WLR_EDGE_RIGHT) {
            nb.width += (int)dx;
            if (nb.width < min_w) nb.width = min_w;
            if (max_w > 0 && nb.width > max_w) nb.width = max_w;
        }
        clamp_float_geom(v, &nb);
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
    bool ptr_locked = (server->active_constraint &&
                       server->active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED);
    if (!server->locked && !ptr_locked && view && !view->override_redirect &&
        (!surface || surface == view_surface(view))) {
        if (!server->locked && !ptr_locked && server->config.focus_follows_mouse &&
            view && !view->override_redirect && view != server->focused_view) {
            focus_view(view);
        }
        uint32_t redges = border_resize_edges(view, server->cursor->x, server->cursor->y);
        if (redges) {
            wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, xcursor_for_edges(redges));
            server->wm_cursor_active = true;
            wlr_seat_pointer_clear_focus(server->seat);
            return;
        }
        if (point_in_titlebar(view, server->cursor->x, server->cursor->y, NULL)) {
            wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
            server->wm_cursor_active = true;
            wlr_seat_pointer_clear_focus(server->seat);
            return;
        }
    }
    if (!server->locked && !ptr_locked && !layer) {
        struct cruor_output *co = output_at_point(server, server->cursor->x, server->cursor->y);
        if (find_tile_split_x(co, server->cursor->x, server->cursor->y, NULL, NULL, NULL)) {
            wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "ew-resize");
            server->wm_cursor_active = true;
            wlr_seat_pointer_clear_focus(server->seat);
            return;
        }
    }
    if (!view && !layer) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
        server->wm_cursor_active = false;
    } else if (server->wm_cursor_active) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
        server->wm_cursor_active = false;
    }
    if (!server->locked && !ptr_locked && server->config.focus_follows_mouse &&
        view && !view->override_redirect && view != server->focused_view) {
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
    double dx = ev->delta_x;
    double dy = ev->delta_y;
    if (server->active_constraint && !server->locked && server->focused_view) {
        if (server->active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
            process_cursor_motion(server, ev->time_msec);
            return;
        }
        if (server->active_constraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED) {
            struct cruor_view *fv = server->focused_view;
            int bw = view_border_width(fv);
            int th = view_has_titlebar(fv) ? CRUOR_TITLEBAR_H : 0;
            int gx = 0, gy = 0;
            view_content_origin(fv, &gx, &gy);
            double sx1 = server->cursor->x - (fv->geom.x + bw - gx);
            double sy1 = server->cursor->y - (fv->geom.y + bw + th - gy);
            double sx2 = sx1 + dx;
            double sy2 = sy1 + dy;
            double ox = sx1, oy = sy1;
            if (wlr_region_confine(&server->active_constraint->region, sx1, sy1, sx2, sy2, &ox, &oy)) {
                dx = ox - sx1;
                dy = oy - sy1;
            }
        }
    }
    wlr_cursor_move(server->cursor, &ev->pointer->base, dx, dy);
    process_cursor_motion(server, ev->time_msec);
}

static void server_cursor_motion_absolute(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, cursor_motion_absolute);
    struct wlr_pointer_motion_absolute_event *ev = data;
    if (server->active_constraint && !server->locked && server->focused_view) {
        if (server->active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
            process_cursor_motion(server, ev->time_msec);
            return;
        }
        if (server->active_constraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED) {
            double nx = 0.0, ny = 0.0;
            wlr_cursor_absolute_to_layout_coords(server->cursor, &ev->pointer->base, ev->x, ev->y, &nx, &ny);
            struct cruor_view *fv = server->focused_view;
            int bw = view_border_width(fv);
            int th = view_has_titlebar(fv) ? CRUOR_TITLEBAR_H : 0;
            int gx = 0, gy = 0;
            view_content_origin(fv, &gx, &gy);
            double org_x = fv->geom.x + bw - gx;
            double org_y = fv->geom.y + bw + th - gy;
            double sx1 = server->cursor->x - org_x;
            double sy1 = server->cursor->y - org_y;
            double sx2 = nx - org_x;
            double sy2 = ny - org_y;
            double ox = sx1, oy = sy1;
            if (wlr_region_confine(&server->active_constraint->region, sx1, sy1, sx2, sy2, &ox, &oy)) {
                nx = org_x + ox;
                ny = org_y + oy;
            } else {
                nx = server->cursor->x;
                ny = server->cursor->y;
            }
            wlr_cursor_warp(server->cursor, &ev->pointer->base, nx, ny);
            process_cursor_motion(server, ev->time_msec);
            return;
        }
    }
    wlr_cursor_warp_absolute(server->cursor, &ev->pointer->base, ev->x, ev->y);
    process_cursor_motion(server, ev->time_msec);
}

static void begin_interactive(struct cruor_view *v, enum cursor_mode mode, uint32_t edges) {
    if (!v || v->fullscreen || v->override_redirect || v->server->locked) return;
    struct cruor_server *server = v->server;
    if (!view_is_floating(v)) {
        toggle_view_floating(v, true);
    }
    if (mode == CURSOR_MOVE && v->maximized) {
        double ratio = (v->geom.width > 0) ? (server->cursor->x - v->geom.x) / (double)v->geom.width : 0.5;
        if (ratio < 0.05) ratio = 0.05;
        if (ratio > 0.95) ratio = 0.95;
        v->maximized = false;
        if (v->restore_geom.width >= 120 && v->restore_geom.height >= 80) {
            v->float_geom = v->restore_geom;
        }
        v->float_geom.x = (int)(server->cursor->x - v->float_geom.width * ratio);
        v->float_geom.y = (int)(server->cursor->y - CRUOR_TITLEBAR_H * 0.5);
        view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
    }
    wlr_scene_node_raise_to_top(&v->tree->node);
    server->grabbed_view = v;
    server->cursor_mode = mode;
    server->grab_geobox = (struct wlr_box){
        v->geom.x,
        v->geom.y,
        v->frame_w > 0 ? v->frame_w : v->geom.width,
        v->frame_h > 0 ? v->frame_h : v->geom.height,
    };
    if (mode == CURSOR_MOVE) {
        server->grab_x = server->cursor->x - v->geom.x;
        server->grab_y = server->cursor->y - v->geom.y;
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "grabbing");
        server->wm_cursor_active = true;
    } else {
        server->grab_x = server->cursor->x;
        server->grab_y = server->cursor->y;
        server->resize_edges = edges;
        if (!v->is_xwayland && v->xdg) wlr_xdg_toplevel_set_resizing(v->xdg, true);
        wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, xcursor_for_edges(edges));
        server->wm_cursor_active = true;
    }
}

static uint32_t nearest_resize_edges(struct cruor_view *v, double cx, double cy) {
    uint32_t edges = 0;
    int fw = v->frame_w > 0 ? v->frame_w : v->geom.width;
    int fh = v->frame_h > 0 ? v->frame_h : v->geom.height;
    double mx = v->geom.x + fw * 0.5;
    double my = v->geom.y + fh * 0.5;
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
        if (server->cursor_mode == CURSOR_SPLIT_RESIZE && server->split_out) {
            arrange_output_views(server->split_out);
            reset_cursor_mode(server);
            process_cursor_motion(server, ev->time_msec);
            btn_take_consumed(server, ev->button);
            return;
        }
        if (server->cursor_mode != CURSOR_PASSTHROUGH && server->grabbed_view) {
            struct cruor_view *v = server->grabbed_view;
            enum cursor_mode prev_mode = server->cursor_mode;
            if (prev_mode == CURSOR_MOVE) {
                struct cruor_output *dst = output_at_point(server, server->cursor->x, server->cursor->y);
                if (dst && dst != v->output) {
                    move_view_to_output(v, dst);
                }
                if (!v->maximized) {
                    struct wlr_box before = v->float_geom;
                    clamp_float_geom(v, &v->float_geom);
                    if (v->float_geom.x != before.x || v->float_geom.y != before.y) {
                        view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
                    }
                }
            } else if (!v->maximized) {
                struct wlr_box before = v->float_geom;
                clamp_float_geom(v, &v->float_geom);
                if (v->float_geom.x != before.x || v->float_geom.y != before.y ||
                    v->float_geom.width != before.width || v->float_geom.height != before.height) {
                    view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
                } else {
                    update_view_frame(v);
                }
            }
            reset_cursor_mode(server);
            process_cursor_motion(server, ev->time_msec);
            btn_take_consumed(server, ev->button);
            return;
        }
        if (btn_take_consumed(server, ev->button)) return;
        wlr_seat_pointer_notify_button(server->seat, ev->time_msec, ev->button, ev->state);
        return;
    }

    double sx = 0, sy = 0;
    struct cruor_view *view = NULL;
    struct cruor_layer *layer = NULL;
    struct wlr_surface *surface = NULL;
    desktop_at(server, server->cursor->x, server->cursor->y, &view, &layer, &surface, &sx, &sy);

    if (server->locked) {
        if (surface) {
            struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
            if (kb) {
                wlr_seat_keyboard_notify_enter(server->seat, surface, kb->keycodes, kb->num_keycodes, &kb->modifiers);
            }
        }
        wlr_seat_pointer_notify_button(server->seat, ev->time_msec, ev->button, ev->state);
        return;
    }

    if (!layer && ev->button == BTN_LEFT) {
        struct cruor_output *co = output_at_point(server, server->cursor->x, server->cursor->y);
        int sux = 0, sav = 0, sgap = 0;
        if (find_tile_split_x(co, server->cursor->x, server->cursor->y, &sux, &sav, &sgap)) {
            btn_mark_consumed(server, ev->button);
            server->cursor_mode = CURSOR_SPLIT_RESIZE;
            server->split_out = co;
            server->split_ux = sux;
            server->split_avail_w = sav;
            server->split_gap = sgap;
            wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "ew-resize");
            server->wm_cursor_active = true;
            wlr_seat_pointer_clear_focus(server->seat);
            return;
        }
    }

    if (view && !view->override_redirect) {
        bool on_popup = (surface && surface != view_surface(view));
        int pre_btn = 0;
        bool on_min_btn = (!on_popup && ev->button == BTN_LEFT &&
                           !border_resize_edges(view, server->cursor->x, server->cursor->y) &&
                           point_in_titlebar(view, server->cursor->x, server->cursor->y, &pre_btn) &&
                           pre_btn == 3);
        if (!on_min_btn) focus_view(view);
        struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
        uint32_t mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;
        if (!on_popup && cruor_config_main_mod_active(&server->config, mods)) {
            if (ev->button == BTN_LEFT) {
                btn_mark_consumed(server, ev->button);
                begin_interactive(view, CURSOR_MOVE, 0);
                return;
            } else if (ev->button == BTN_RIGHT) {
                btn_mark_consumed(server, ev->button);
                begin_interactive(view, CURSOR_RESIZE, nearest_resize_edges(view, server->cursor->x, server->cursor->y));
                return;
            }
        }
        if (!on_popup && ev->button == BTN_LEFT) {
            uint32_t redges = border_resize_edges(view, server->cursor->x, server->cursor->y);
            if (redges) {
                btn_mark_consumed(server, ev->button);
                begin_interactive(view, CURSOR_RESIZE, redges);
                return;
            }
            int btn = 0;
            if (point_in_titlebar(view, server->cursor->x, server->cursor->y, &btn)) {
                btn_mark_consumed(server, ev->button);
                if (btn == 2) {
                    close_view(view);
                    return;
                }
                if (btn == 3) {
                    view->minimized = true;
                    sync_view_layer(view);
                    if (view->tree) wlr_scene_node_set_enabled(&view->tree->node, false);
                    sync_view_popup_tree(view);
                    if (server->focused_view == view) {
                        server->focused_view = NULL;
                        deactivate_constraint(server);
                        struct cruor_view *fb = mru_candidate(view->output, view);
                        if (fb) focus_view(fb);
                        else {
                            wlr_seat_keyboard_clear_focus(server->seat);
                            update_ime_focus(server, NULL);
                        }
                    }
                    if (view->output) arrange_output_views(view->output);
                    broadcast_ipc(server);
                    return;
                }
                if (btn == 1) {
                    toggle_view_maximize(view);
                    return;
                }
                int64_t now_ms = now_mono_ms();
                double dcx = fabs(server->cursor->x - server->last_tb_click_x);
                double dcy = fabs(server->cursor->y - server->last_tb_click_y);
                if (server->last_tb_click_view == view && (now_ms - server->last_tb_click_ms) < 350 &&
                    dcx <= 6.0 && dcy <= 6.0) {
                    server->last_tb_click_view = NULL;
                    server->last_tb_click_ms = 0;
                    toggle_view_maximize(view);
                    return;
                }
                server->last_tb_click_view = view;
                server->last_tb_click_ms = now_ms;
                server->last_tb_click_x = server->cursor->x;
                server->last_tb_click_y = server->cursor->y;
                begin_interactive(view, CURSOR_MOVE, 0);
                return;
            }
        }
    }
    if (!view && !layer) {
        struct wlr_surface *kbs = server->seat->keyboard_state.focused_surface;
        if (kbs) {
            struct wlr_layer_surface_v1 *kls = wlr_layer_surface_v1_try_from_wlr_surface(kbs);
            if (kls && kls->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND) {
                wlr_seat_keyboard_clear_focus(server->seat);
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

static void update_idle_inhibitors(struct cruor_server *server) {
    if (!server->idle_notifier) return;
    bool inhibited = false;
    if (!server->locked) {
        struct cruor_idle_inhibitor *inh;
        wl_list_for_each(inh, &server->idle_inhibitors, link) {
            struct wlr_surface *surf = inh->inhibitor ? inh->inhibitor->surface : NULL;
            if (!surf || !surf->mapped) continue;
            struct cruor_view *v = find_view_by_surface(server, surf);
            if (!v) {
                inhibited = true;
                break;
            }
            if (v->mapped && v->output && view_visible_on_output(v, v->output)) {
                inhibited = true;
                break;
            }
        }
    }
    wlr_idle_notifier_v1_set_inhibited(server->idle_notifier, inhibited);
}

static void idle_inhibitor_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_idle_inhibitor *inh = wl_container_of(listener, inh, destroy);
    struct cruor_server *server = inh->server;
    wl_list_remove(&inh->destroy.link);
    wl_list_remove(&inh->link);
    free(inh);
    update_idle_inhibitors(server);
}

static void handle_new_idle_inhibitor(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_idle_inhibitor);
    struct wlr_idle_inhibitor_v1 *wi = data;
    struct cruor_idle_inhibitor *inh = calloc(1, sizeof(*inh));
    if (!inh) return;
    inh->server = server;
    inh->inhibitor = wi;
    inh->destroy.notify = idle_inhibitor_destroy;
    wl_signal_add(&wi->events.destroy, &inh->destroy);
    wl_list_insert(&server->idle_inhibitors, &inh->link);
    update_idle_inhibitors(server);
}

static void constraint_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, constraint_destroy);
    wl_list_remove(&server->constraint_destroy.link);
    server->active_constraint = NULL;
}

static void server_new_ptr_constraint(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, new_ptr_constraint);
    maybe_activate_constraint(server);
}

static struct cruor_view *find_view_by_surface(struct cruor_server *server, struct wlr_surface *surface) {
    if (!surface) return NULL;
    struct wlr_surface *root = wlr_surface_get_root_surface(surface);
    if (!root) root = surface;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (view_surface(v) == root) return v;
    }
    return NULL;
}

static void handle_xdg_activation_req(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, xdg_activation_req);
    struct wlr_xdg_activation_v1_request_activate_event *ev = data;
    if (server->locked) return;
    struct cruor_view *v = find_view_by_surface(server, ev->surface);
    if (!v || !v->mapped || v->override_redirect || !v->output) return;
    if (v->workspace != v->output->current_ws) {
        v->output->urgent_mask |= (1u << v->workspace);
        sync_ext_workspaces(v->output);
        broadcast_ipc(server);
    } else {
        focus_view(v);
    }
}

static void ti_handle_enable(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_text_input *ti = wl_container_of(listener, ti, enable);
    if (!ti->ti->focused_surface ||
        ti->ti->focused_surface != ti->server->seat->keyboard_state.focused_surface) {
        return;
    }
    ti->server->active_ti = ti;
    if (ti->server->active_im) {
        wlr_input_method_v2_send_activate(ti->server->active_im);
        wlr_input_method_v2_send_done(ti->server->active_im);
    }
}

static void ti_handle_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_text_input *ti = wl_container_of(listener, ti, commit);
    if (ti->server->active_ti != ti || !ti->server->active_im) return;
    if (ti->ti->current.features & WLR_TEXT_INPUT_V3_FEATURE_SURROUNDING_TEXT) {
        wlr_input_method_v2_send_surrounding_text(ti->server->active_im,
            ti->ti->current.surrounding.text ? ti->ti->current.surrounding.text : "",
            ti->ti->current.surrounding.cursor,
            ti->ti->current.surrounding.anchor);
    }
    if (ti->ti->current.features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) {
        wlr_input_method_v2_send_content_type(ti->server->active_im,
            ti->ti->current.content_type.hint,
            ti->ti->current.content_type.purpose);
    }
    wlr_input_method_v2_send_text_change_cause(ti->server->active_im, ti->ti->current.text_change_cause);
    wlr_input_method_v2_send_done(ti->server->active_im);
}

static void ti_handle_disable(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_text_input *ti = wl_container_of(listener, ti, disable);
    if (ti->server->active_ti == ti) {
        ti->server->active_ti = NULL;
        if (ti->server->active_im) {
            wlr_input_method_v2_send_deactivate(ti->server->active_im);
            wlr_input_method_v2_send_done(ti->server->active_im);
        }
    }
}

static void ti_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_text_input *ti = wl_container_of(listener, ti, destroy);
    if (ti->server->active_ti == ti) ti->server->active_ti = NULL;
    wl_list_remove(&ti->enable.link);
    wl_list_remove(&ti->commit.link);
    wl_list_remove(&ti->disable.link);
    wl_list_remove(&ti->destroy.link);
    wl_list_remove(&ti->link);
    free(ti);
}

static void handle_new_ti(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_ti);
    struct wlr_text_input_v3 *wti = data;
    struct cruor_text_input *ti = calloc(1, sizeof(*ti));
    if (!ti) return;
    ti->server = server;
    ti->ti = wti;
    ti->enable.notify = ti_handle_enable;
    wl_signal_add(&wti->events.enable, &ti->enable);
    ti->commit.notify = ti_handle_commit;
    wl_signal_add(&wti->events.commit, &ti->commit);
    ti->disable.notify = ti_handle_disable;
    wl_signal_add(&wti->events.disable, &ti->disable);
    ti->destroy.notify = ti_handle_destroy;
    wl_signal_add(&wti->events.destroy, &ti->destroy);
    wl_list_insert(&server->text_inputs, &ti->link);
}

static void im_handle_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, im_commit);
    struct wlr_input_method_v2 *im = server->active_im;
    if (!im || !server->active_ti) return;
    struct wlr_text_input_v3 *ti = server->active_ti->ti;
    if (im->current.preedit.text) {
        wlr_text_input_v3_send_preedit_string(ti, im->current.preedit.text,
            im->current.preedit.cursor_begin, im->current.preedit.cursor_end);
    } else {
        wlr_text_input_v3_send_preedit_string(ti, NULL, 0, 0);
    }
    if (im->current.commit_text) {
        wlr_text_input_v3_send_commit_string(ti, im->current.commit_text);
    }
    if (im->current.delete.before_length || im->current.delete.after_length) {
        wlr_text_input_v3_send_delete_surrounding_text(ti,
            im->current.delete.before_length, im->current.delete.after_length);
    }
    wlr_text_input_v3_send_done(ti);
}

static void im_handle_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, im_destroy);
    wl_list_remove(&server->im_commit.link);
    wl_list_remove(&server->im_destroy.link);
    server->active_im = NULL;
}

static void handle_new_im(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_im);
    struct wlr_input_method_v2 *im = data;
    if (server->active_im) {
        wlr_input_method_v2_send_unavailable(im);
        return;
    }
    server->active_im = im;
    server->im_commit.notify = im_handle_commit;
    wl_signal_add(&im->events.commit, &server->im_commit);
    server->im_destroy.notify = im_handle_destroy;
    wl_signal_add(&im->events.destroy, &server->im_destroy);
}

static void handle_ext_ws_commit(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, ext_ws_commit);
    struct wlr_ext_workspace_v1_commit_event *ev = data;
    struct wlr_ext_workspace_v1_request *req;
    wl_list_for_each(req, ev->requests, link) {
        if (req->type == WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE && req->activate.workspace) {
            struct cruor_output *out;
            wl_list_for_each(out, &server->outputs, link) {
                for (int i = 0; i < NUM_WORKSPACES; i++) {
                    if (out->ws_handles[i] == req->activate.workspace) {
                        switch_workspace_on_output(out, i);
                    }
                }
            }
        }
    }
}

static void apply_output_rule(struct cruor_server *server, struct wlr_output *wlr_out,
                              struct wlr_output_state *state, int *out_px, int *out_py, bool *has_pos) {
    const struct cruor_output_rule *wild = NULL;
    const struct cruor_output_rule *exact = NULL;
    for (int i = 0; i < server->config.n_output_rules; i++) {
        const struct cruor_output_rule *r = &server->config.output_rules[i];
        if (strcmp(r->name, wlr_out->name) == 0) {
            exact = r;
            break;
        }
        if (strcmp(r->name, "*") == 0 && !wild) {
            wild = r;
        }
    }
    const struct cruor_output_rule *r = exact ? exact : wild;
    if (!r) return;
    if (r->disabled) {
        wlr_output_state_set_enabled(state, false);
        return;
    }
    if (r->width > 0 && r->height > 0) {
        struct wlr_output_mode *best = NULL;
        struct wlr_output_mode *m;
        wl_list_for_each(m, &wlr_out->modes, link) {
            if (m->width == r->width && m->height == r->height) {
                if (!best ||
                    (r->refresh_mhz > 0 && abs(m->refresh - r->refresh_mhz) < abs(best->refresh - r->refresh_mhz)) ||
                    (r->refresh_mhz == 0 && m->refresh > best->refresh)) {
                    best = m;
                }
            }
        }
        if (best) wlr_output_state_set_mode(state, best);
        else wlr_output_state_set_custom_mode(state, r->width, r->height, r->refresh_mhz);
    }
    if (r->scale >= 0.5f) wlr_output_state_set_scale(state, r->scale);
    if (r->has_transform) wlr_output_state_set_transform(state, (enum wl_output_transform)r->transform);
    bool cur_vrr = (wlr_out->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED);
    if (r->vrr != cur_vrr) {
        bool had_as = (state->committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED) != 0;
        bool prev_as = state->adaptive_sync_enabled;
        bool had_en = (state->committed & WLR_OUTPUT_STATE_ENABLED) != 0;
        bool prev_en = state->enabled;
        wlr_output_state_set_enabled(state, true);
        wlr_output_state_set_adaptive_sync_enabled(state, r->vrr);
        if (!wlr_output_test_state(wlr_out, state)) {
            if (had_as) {
                state->adaptive_sync_enabled = prev_as;
            } else {
                state->committed &= ~(uint32_t)WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
                state->adaptive_sync_enabled = false;
            }
        }
        if (!had_en) {
            state->committed &= ~(uint32_t)WLR_OUTPUT_STATE_ENABLED;
            state->enabled = false;
        } else {
            state->enabled = prev_en;
        }
    }
    if (r->has_pos) {
        *out_px = r->pos_x;
        *out_py = r->pos_y;
        *has_pos = true;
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

static void notify_output_view_scales(struct cruor_output *out) {
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->views, link) {
        if (v->output == out) notify_view_scale(v);
    }
}

static void output_mgr_apply_or_test(struct cruor_server *server, struct wlr_output_configuration_v1 *cfg, bool test) {
    size_t n = (size_t)wl_list_length(&cfg->heads);
    struct head_plan {
        struct wlr_output_configuration_head_v1 *head;
        struct wlr_output_state next;
        struct wlr_output_state prev;
        struct wlr_box prev_box;
        bool had_in_layout;
        bool committed;
    };
    struct head_plan *plans = n > 0 ? calloc(n, sizeof(*plans)) : NULL;
    if (n > 0 && !plans) {
        wlr_output_configuration_v1_send_failed(cfg);
        wlr_output_configuration_v1_destroy(cfg);
        return;
    }

    size_t idx = 0;
    bool ok = true;
    struct wlr_output_configuration_head_v1 *head;
    wl_list_for_each(head, &cfg->heads, link) {
        struct head_plan *p = &plans[idx++];
        p->head = head;
        struct wlr_output *wlr_out = head->state.output;
        wlr_output_state_init(&p->next);
        wlr_output_state_init(&p->prev);
        wlr_output_state_set_enabled(&p->next, head->state.enabled);
        if (head->state.enabled) {
            if (head->state.mode) wlr_output_state_set_mode(&p->next, head->state.mode);
            else if (head->state.custom_mode.width > 0) {
                wlr_output_state_set_custom_mode(&p->next,
                    head->state.custom_mode.width, head->state.custom_mode.height, head->state.custom_mode.refresh);
            }
            wlr_output_state_set_scale(&p->next, head->state.scale);
            wlr_output_state_set_transform(&p->next, head->state.transform);
            wlr_output_state_set_adaptive_sync_enabled(&p->next, head->state.adaptive_sync_enabled);
        }
        wlr_output_state_set_enabled(&p->prev, wlr_out->enabled);
        if (wlr_out->current_mode) wlr_output_state_set_mode(&p->prev, wlr_out->current_mode);
        else if (wlr_out->width > 0 && wlr_out->height > 0) {
            wlr_output_state_set_custom_mode(&p->prev, wlr_out->width, wlr_out->height, wlr_out->refresh);
        }
        wlr_output_state_set_scale(&p->prev, wlr_out->scale);
        wlr_output_state_set_transform(&p->prev, wlr_out->transform);
        wlr_output_state_set_adaptive_sync_enabled(&p->prev, wlr_out->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED);
        struct wlr_output_layout_output *lo = wlr_output_layout_get(server->output_layout, wlr_out);
        p->had_in_layout = (lo != NULL);
        if (lo) {
            p->prev_box.x = lo->x;
            p->prev_box.y = lo->y;
        }
        if (!wlr_output_test_state(wlr_out, &p->next)) {
            ok = false;
        }
    }

    if (ok && !test) {
        for (size_t i = 0; i < idx; i++) {
            struct wlr_output *wlr_out = plans[i].head->state.output;
            if (!wlr_output_commit_state(wlr_out, &plans[i].next)) {
                ok = false;
                for (size_t r = 0; r < i; r++) {
                    if (!plans[r].committed) continue;
                    struct wlr_output *ro = plans[r].head->state.output;
                    wlr_output_commit_state(ro, &plans[r].prev);
                    if (plans[r].had_in_layout) {
                        wlr_output_layout_add(server->output_layout, ro, plans[r].prev_box.x, plans[r].prev_box.y);
                    } else {
                        wlr_output_layout_remove(server->output_layout, ro);
                    }
                }
                break;
            }
            plans[i].committed = true;
            if (plans[i].head->state.enabled) {
                wlr_output_layout_add(server->output_layout, wlr_out, plans[i].head->state.x, plans[i].head->state.y);
                wlr_xcursor_manager_load(server->cursor_mgr, wlr_out->scale);
            } else {
                wlr_output_layout_remove(server->output_layout, wlr_out);
                struct cruor_output *disabled_out = NULL, *cand;
                wl_list_for_each(cand, &server->outputs, link) {
                    if (cand->wlr_output == wlr_out) { disabled_out = cand; break; }
                }
                if (disabled_out && server->split_out == disabled_out) {
                    reset_cursor_mode(server);
                }
                struct cruor_output *fb_out = active_output(server);
                if (disabled_out && fb_out && fb_out != disabled_out) {
                    struct cruor_view *v;
                    wl_list_for_each(v, &server->views, link) {
                        if (v->output == disabled_out && !v->override_redirect) {
                            if (v->foreign && disabled_out->wlr_output) {
                                wlr_foreign_toplevel_handle_v1_output_leave(v->foreign, disabled_out->wlr_output);
                            }
                            bool was_floating = view_is_floating(v);
                            v->output = fb_out;
                            if (!was_floating && v->tree) {
                                sync_view_layer(v);
                                wlr_scene_node_set_enabled(&v->tree->node, view_visible_on_output(v, fb_out));
                            }
                            if (server->focused_view == v && !view_visible_on_output(v, fb_out)) {
                                server->focused_view = NULL;
                                deactivate_constraint(server);
                                wlr_seat_keyboard_clear_focus(server->seat);
                                update_ime_focus(server, NULL);
                            }
                            if (v->foreign && fb_out->wlr_output) {
                                wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, fb_out->wlr_output);
                            }
                            notify_view_scale(v);
                            sync_view_popup_tree(v);
                        }
                    }
                } else if (disabled_out) {
                    struct cruor_view *v;
                    wl_list_for_each(v, &server->views, link) {
                        if (v->output == disabled_out && server->focused_view == v) {
                            server->focused_view = NULL;
                            deactivate_constraint(server);
                            wlr_seat_keyboard_clear_focus(server->seat);
                            update_ime_focus(server, NULL);
                        }
                    }
                }
            }
        }
    }

    for (size_t i = 0; i < idx; i++) {
        wlr_output_state_finish(&plans[i].next);
        wlr_output_state_finish(&plans[i].prev);
    }
    free(plans);

    if (ok) wlr_output_configuration_v1_send_succeeded(cfg);
    else wlr_output_configuration_v1_send_failed(cfg);
    wlr_output_configuration_v1_destroy(cfg);
    if (!test && ok) {
        struct cruor_output *out;
        wl_list_for_each(out, &server->outputs, link) {
            arrange_output(out);
            notify_output_view_scales(out);
        }
        reconfigure_lock_surfaces(server);
        update_output_manager_config(server);
    }
}

static void handle_power_set_mode(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, power_set_mode);
    struct wlr_output_power_v1_set_mode_event *ev = data;
    bool enable = (ev->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON);
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, enable);
    if (!wlr_output_commit_state(ev->output, &state)) {
        wlr_log(WLR_ERROR, "Failed to set power mode (%s) on %s", enable ? "on" : "off", ev->output->name);
    } else if (!enable && server->active_out && server->active_out->wlr_output == ev->output) {
        struct cruor_output *alt = NULL;
        struct cruor_output *cand;
        wl_list_for_each(cand, &server->outputs, link) {
            if (cand->wlr_output != ev->output && cand->wlr_output->enabled) {
                alt = cand;
                break;
            }
        }
        server->active_out = alt;
    }
    wlr_output_state_finish(&state);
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
    struct cruor_server *server = out->server;
    struct wlr_scene_output *so = wlr_scene_get_scene_output(server->scene, out->wlr_output);
    if (!so) return;

    bool want_tearing = false;
    if (server->tearing_mgr && !server->locked) {
        struct cruor_view *v;
        wl_list_for_each(v, &server->views, link) {
            if (v->mapped && v->fullscreen && v->output == out && view_visible_on_output(v, out)) {
                struct wlr_surface *surf = view_surface(v);
                if (surf &&
                    wlr_tearing_control_manager_v1_surface_hint_from_surface(server->tearing_mgr, surf) ==
                        WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC) {
                    want_tearing = true;
                    break;
                }
            }
        }
    }

    if (want_tearing) {
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        if (wlr_scene_output_build_state(so, &state, NULL)) {
            state.tearing_page_flip = true;
            if (!wlr_output_test_state(out->wlr_output, &state)) {
                state.tearing_page_flip = false;
            }
            if (!wlr_output_commit_state(out->wlr_output, &state)) {
                if (state.tearing_page_flip) {
                    state.tearing_page_flip = false;
                    if (!wlr_output_commit_state(out->wlr_output, &state)) {
                        static int64_t last_t_err = 0;
                        int64_t now_ms = now_mono_ms();
                        if (now_ms - last_t_err >= 5000) {
                            last_t_err = now_ms;
                            wlr_log(WLR_ERROR, "Failed to commit frame on %s", out->wlr_output->name);
                        }
                    }
                } else {
                    static int64_t last_err = 0;
                    int64_t now_ms = now_mono_ms();
                    if (now_ms - last_err >= 5000) {
                        last_err = now_ms;
                        wlr_log(WLR_ERROR, "Failed to commit frame on %s", out->wlr_output->name);
                    }
                }
            }
        } else {
            if (!wlr_scene_output_commit(so, NULL)) {
                static int64_t last_sc_err = 0;
                int64_t now_ms = now_mono_ms();
                if (now_ms - last_sc_err >= 5000) {
                    last_sc_err = now_ms;
                    wlr_log(WLR_ERROR, "Failed to commit scene output on %s", out->wlr_output->name);
                }
            }
        }
        wlr_output_state_finish(&state);
    } else {
        if (!wlr_scene_output_commit(so, NULL)) {
            static int64_t last_err = 0;
            int64_t now_ms = now_mono_ms();
            if (now_ms - last_err >= 5000) {
                last_err = now_ms;
                wlr_log(WLR_ERROR, "Failed to commit scene output on %s", out->wlr_output->name);
            }
        }
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_scene_output_send_frame_done(so, &now);
}

static void output_request_state(struct wl_listener *listener, void *data) {
    struct cruor_output *out = wl_container_of(listener, out, request_state);
    const struct wlr_output_event_request_state *ev = data;
    if (!wlr_output_commit_state(out->wlr_output, ev->state)) {
        wlr_log(WLR_ERROR, "Failed to commit requested state on %s", out->wlr_output->name);
        return;
    }
    wlr_xcursor_manager_load(out->server->cursor_mgr, out->wlr_output->scale);
    arrange_output(out);
    notify_output_view_scales(out);
    update_output_manager_config(out->server);
}

static void maybe_send_locked(struct cruor_server *server);

static void output_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_output *out = wl_container_of(listener, out, destroy);
    struct cruor_server *server = out->server;
    wl_list_remove(&out->frame.link);
    wl_list_remove(&out->request_state.link);
    wl_list_remove(&out->destroy.link);
    wl_list_remove(&out->link);
    if (server->active_out == out) server->active_out = NULL;
    if (server->split_out == out) {
        server->split_out = NULL;
        if (!server->shutting_down) reset_cursor_mode(server);
    }

    if (server->shutting_down) {
        if (out->wall_buf) wlr_buffer_drop(out->wall_buf);
        free(out);
        return;
    }

    struct cruor_output *fallback = wl_list_empty(&server->outputs) ? NULL : active_output(server);
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->output == out) {
            if (v->foreign && out->wlr_output) {
                wlr_foreign_toplevel_handle_v1_output_leave(v->foreign, out->wlr_output);
            }
            bool was_floating = view_is_floating(v);
            v->output = fallback;
            if (fallback) {
                if ((!v->override_redirect && !was_floating && v->tree) ||
                    (v->tree && v->tree->node.parent &&
                     v->workspace >= 0 && v->workspace < NUM_WORKSPACES &&
                     v->tree->node.parent == out->ws_trees[v->workspace])) {
                    sync_view_layer(v);
                    wlr_scene_node_set_enabled(&v->tree->node, view_visible_on_output(v, fallback));
                }
                if (server->focused_view == v && !view_visible_on_output(v, fallback)) {
                    server->focused_view = NULL;
                    deactivate_constraint(server);
                    wlr_seat_keyboard_clear_focus(server->seat);
                    update_ime_focus(server, NULL);
                }
                if (v->foreign && fallback->wlr_output) {
                    wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, fallback->wlr_output);
                }
                notify_view_scale(v);
                sync_view_popup_tree(v);
            } else {
                if (server->focused_view == v) {
                    server->focused_view = NULL;
                    deactivate_constraint(server);
                    wlr_seat_keyboard_clear_focus(server->seat);
                    update_ime_focus(server, NULL);
                }
                if (v->tree) {
                    wlr_scene_node_reparent(&v->tree->node, server->float_tree);
                    wlr_scene_node_set_enabled(&v->tree->node, false);
                }
                sync_view_popup_tree(v);
            }
        }
    }
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        if (out->ws_trees[i]) {
            struct cruor_view *rv;
            wl_list_for_each(rv, &server->views, link) {
                if (rv->tree && rv->tree->node.parent == out->ws_trees[i]) {
                    wlr_scene_node_reparent(&rv->tree->node, server->float_tree);
                    wlr_scene_node_set_enabled(&rv->tree->node, false);
                }
            }
        }
        if (out->ws_handles[i]) wlr_ext_workspace_handle_v1_destroy(out->ws_handles[i]);
        if (out->ws_trees[i]) wlr_scene_node_destroy(&out->ws_trees[i]->node);
    }
    if (out->ws_group) wlr_ext_workspace_group_handle_v1_destroy(out->ws_group);
    if (out->wall_buf) wlr_buffer_drop(out->wall_buf);
    if (out->bg_buf) wlr_scene_node_destroy(&out->bg_buf->node);
    if (out->bg_rect) wlr_scene_node_destroy(&out->bg_rect->node);
    if (out->lock_bg) wlr_scene_node_destroy(&out->lock_bg->node);
    free(out);
    if (fallback) arrange_output_views(fallback);
    if (server->output_mgr) update_output_manager_config(server);
    reconfigure_lock_surfaces(server);
    update_idle_inhibitors(server);
    maybe_send_locked(server);
    broadcast_ipc(server);
}

static int cmp_output_modes_desc(const void *a, const void *b) {
    const struct wlr_output_mode *ma = *(const struct wlr_output_mode *const *)a;
    const struct wlr_output_mode *mb = *(const struct wlr_output_mode *const *)b;
    int64_t area_a = (int64_t)ma->width * (int64_t)ma->height;
    int64_t area_b = (int64_t)mb->width * (int64_t)mb->height;
    if (area_a != area_b) return (area_b > area_a) ? 1 : -1;
    if (ma->refresh != mb->refresh) return (mb->refresh > ma->refresh) ? 1 : -1;
    if (ma->preferred != mb->preferred) return mb->preferred ? 1 : -1;
    return 0;
}

static struct wlr_output_mode *pick_best_output_mode(struct wlr_output *wlr_out) {
    struct wlr_output_mode *pref = wlr_output_preferred_mode(wlr_out);
    if (pref) {
        struct wlr_output_mode *best_pref = NULL;
        struct wlr_output_mode *m;
        wl_list_for_each(m, &wlr_out->modes, link) {
            if (m->width != pref->width || m->height != pref->height) continue;
            if (best_pref && m->refresh <= best_pref->refresh) continue;
            struct wlr_output_state test;
            wlr_output_state_init(&test);
            wlr_output_state_set_enabled(&test, true);
            wlr_output_state_set_mode(&test, m);
            bool ok = wlr_output_test_state(wlr_out, &test);
            wlr_output_state_finish(&test);
            if (ok) best_pref = m;
        }
        if (best_pref) return best_pref;
    }
    size_t count = (size_t)wl_list_length(&wlr_out->modes);
    if (count == 0) return pref;
    struct wlr_output_mode **list = calloc(count, sizeof(*list));
    if (!list) return pref;
    size_t i = 0;
    struct wlr_output_mode *m;
    wl_list_for_each(m, &wlr_out->modes, link) {
        if (i < count) list[i++] = m;
    }
    qsort(list, i, sizeof(*list), cmp_output_modes_desc);

    struct wlr_output_mode *chosen = NULL;
    for (size_t k = 0; k < i; k++) {
        struct wlr_output_state test;
        wlr_output_state_init(&test);
        wlr_output_state_set_enabled(&test, true);
        wlr_output_state_set_mode(&test, list[k]);
        bool ok = wlr_output_test_state(wlr_out, &test);
        wlr_output_state_finish(&test);
        if (ok) {
            chosen = list[k];
            break;
        }
    }
    free(list);
    return chosen ? chosen : pref;
}

static void server_new_output(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_output);
    struct wlr_output *wlr_out = data;

    wlr_output_init_render(wlr_out, server->allocator, server->renderer);
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);
    struct wlr_output_mode *mode = pick_best_output_mode(wlr_out);
    if (mode) wlr_output_state_set_mode(&state, mode);
    int px = 0, py = 0;
    bool has_pos = false;
    apply_output_rule(server, wlr_out, &state, &px, &py, &has_pos);
    if (!wlr_output_commit_state(wlr_out, &state)) {
        struct wlr_output_mode *pref = wlr_output_preferred_mode(wlr_out);
        wlr_log(WLR_ERROR, "output %s: commit failed for %dx%d@%.2fHz, falling back to preferred mode (%dx%d@%.2fHz)",
                wlr_out->name,
                mode ? mode->width : 0, mode ? mode->height : 0,
                mode ? (double)mode->refresh / 1000.0 : 0.0,
                pref ? pref->width : 0, pref ? pref->height : 0,
                pref ? (double)pref->refresh / 1000.0 : 0.0);
        struct wlr_output_state fb;
        wlr_output_state_init(&fb);
        wlr_output_state_set_enabled(&fb, true);
        wlr_output_state_set_scale(&fb, 1.0f);
        wlr_output_state_set_adaptive_sync_enabled(&fb, false);
        if (pref) wlr_output_state_set_mode(&fb, pref);
        if (!wlr_output_commit_state(wlr_out, &fb)) {
            wlr_log(WLR_ERROR, "output %s: fallback commit to preferred mode also failed", wlr_out->name);
        }
        wlr_output_state_finish(&fb);
    }
    wlr_output_state_finish(&state);
    wlr_log(WLR_INFO, "output %s: %dx%d@%.2fHz", wlr_out->name,
            wlr_out->width, wlr_out->height, (double)wlr_out->refresh / 1000.0);
    wlr_xcursor_manager_load(server->cursor_mgr, wlr_out->scale);

    struct cruor_output *out = calloc(1, sizeof(*out));
    if (!out) return;
    out->server = server;
    out->wlr_output = wlr_out;

    enum ws_mode def_mode = (server->config.default_mode == CRUOR_MODE_FLOAT) ? WS_MODE_FLOAT : WS_MODE_TILE;
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        out->ws_modes[i] = def_mode;
        out->ws_master_ratio[i] = server->config.master_ratio;
        out->ws_trees[i] = wlr_scene_tree_create(server->tiled_tree);
        wlr_scene_node_set_enabled(&out->ws_trees[i]->node, i == 0);
    }

    if (server->ext_ws_mgr) {
        out->ws_group = wlr_ext_workspace_group_handle_v1_create(server->ext_ws_mgr, 0);
        wlr_ext_workspace_group_handle_v1_output_enter(out->ws_group, wlr_out);
        for (int i = 0; i < NUM_WORKSPACES; i++) {
            char name[16], id[80];
            snprintf(name, sizeof(name), "%d", i + 1);
            snprintf(id, sizeof(id), "%s-%d", wlr_out->name, i + 1);
            out->ws_handles[i] = wlr_ext_workspace_handle_v1_create(
                server->ext_ws_mgr, id, EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE);
            wlr_ext_workspace_handle_v1_set_group(out->ws_handles[i], out->ws_group);
            wlr_ext_workspace_handle_v1_set_name(out->ws_handles[i], name);
            uint32_t coord = (uint32_t)(i + 1);
            wlr_ext_workspace_handle_v1_set_coordinates(out->ws_handles[i], &coord, 1);
        }
        sync_ext_workspaces(out);
    }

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
    static const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    out->lock_bg = wlr_scene_rect_create(server->lock_tree, ow > 0 ? ow : 1, oh > 0 ? oh : 1, black);
    wlr_scene_node_lower_to_bottom(&out->lock_bg->node);
    out->usable_area = (struct wlr_box){0, 0, ow, oh};

    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->output) {
            v->output = out;
            if (!view_is_floating(v) && v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
                wlr_scene_node_reparent(&v->tree->node, out->ws_trees[v->workspace]);
                wlr_scene_node_set_enabled(&v->tree->node, v->mapped && v->workspace == out->current_ws);
            }
            if (v->foreign && out->wlr_output) {
                wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, out->wlr_output);
            }
            notify_view_scale(v);
        }
    }

    arrange_output(out);
    reconfigure_lock_surfaces(server);
    update_idle_inhibitors(server);
    update_output_manager_config(server);
}

static void reconfigure_lock_surfaces(struct cruor_server *server) {
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (!out->lock_bg) continue;
        struct wlr_box box = {0};
        wlr_output_layout_get_box(server->output_layout, out->wlr_output, &box);
        if (box.width > 0 && box.height > 0) {
            wlr_scene_node_set_position(&out->lock_bg->node, box.x, box.y);
            wlr_scene_rect_set_size(out->lock_bg, box.width, box.height);
            wlr_scene_node_lower_to_bottom(&out->lock_bg->node);
        }
    }
    struct cruor_lock_surface *ls;
    wl_list_for_each(ls, &server->lock_surfaces, link) {
        if (!ls->lock_surface || !ls->lock_surface->output || !ls->scene_tree) continue;
        struct wlr_box box = {0};
        wlr_output_layout_get_box(server->output_layout, ls->lock_surface->output, &box);
        if (box.width <= 0 || box.height <= 0) continue;
        wlr_scene_node_set_position(&ls->scene_tree->node, box.x, box.y);
        wlr_session_lock_surface_v1_configure(ls->lock_surface, (uint32_t)box.width, (uint32_t)box.height);
    }
}

static void maybe_send_locked(struct cruor_server *server) {
    if (!server->cur_lock || server->lock_sent) return;
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        bool covered = false;
        struct cruor_lock_surface *ls;
        wl_list_for_each(ls, &server->lock_surfaces, link) {
            if (ls->lock_surface->output == out->wlr_output && ls->lock_surface->surface->mapped) {
                covered = true;
                break;
            }
        }
        if (!covered) return;
    }
    server->lock_sent = true;
    wlr_session_lock_v1_send_locked(server->cur_lock);
}

static void lock_surface_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_lock_surface *ls = wl_container_of(listener, ls, commit);
    struct cruor_server *server = ls->server;
    if (!server->cur_lock || !ls->lock_surface->surface->mapped) return;
    maybe_send_locked(server);
    if (!ls->focused) {
        ls->focused = true;
        if (!server->seat->keyboard_state.focused_surface) {
            struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
            if (kb) {
                wlr_seat_keyboard_notify_enter(server->seat, ls->lock_surface->surface,
                    kb->keycodes, kb->num_keycodes, &kb->modifiers);
            }
        }
    }
}

static void lock_surface_scene_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_lock_surface *ls = wl_container_of(listener, ls, scene_destroy);
    if (ls->scene_destroy.link.next) {
        wl_list_remove(&ls->scene_destroy.link);
        ls->scene_destroy.link.next = NULL;
    }
    ls->scene_tree = NULL;
}

static void lock_surface_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_lock_surface *ls = wl_container_of(listener, ls, destroy);
    struct cruor_server *server = ls->server;
    bool had_kb = (ls->lock_surface &&
                   server->seat->keyboard_state.focused_surface == ls->lock_surface->surface);
    wl_list_remove(&ls->commit.link);
    wl_list_remove(&ls->destroy.link);
    wl_list_remove(&ls->link);
    if (ls->scene_destroy.link.next) {
        wl_list_remove(&ls->scene_destroy.link);
        ls->scene_destroy.link.next = NULL;
    }
    if (ls->scene_tree) {
        struct wlr_scene_tree *old = ls->scene_tree;
        ls->scene_tree = NULL;
        wlr_scene_node_destroy(&old->node);
    }
    free(ls);
    if (had_kb && server->locked && !server->shutting_down) {
        struct cruor_lock_surface *other;
        wl_list_for_each(other, &server->lock_surfaces, link) {
            if (other->lock_surface && other->lock_surface->surface->mapped) {
                struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
                if (kb) {
                    wlr_seat_keyboard_notify_enter(server->seat, other->lock_surface->surface,
                        kb->keycodes, kb->num_keycodes, &kb->modifiers);
                }
                return;
            }
        }
        wlr_seat_keyboard_clear_focus(server->seat);
    }
}

static void handle_lock_new_surface(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, lock_new_surface);
    struct wlr_session_lock_surface_v1 *lock_surf = data;
    struct cruor_lock_surface *ls = calloc(1, sizeof(*ls));
    if (!ls) return;
    ls->server = server;
    ls->lock_surface = lock_surf;
    ls->scene_tree = wlr_scene_subsurface_tree_create(server->lock_tree, lock_surf->surface);
    if (ls->scene_tree) {
        ls->scene_destroy.notify = lock_surface_scene_destroy;
        wl_signal_add(&ls->scene_tree->node.events.destroy, &ls->scene_destroy);
    }
    struct wlr_box box = {0};
    wlr_output_layout_get_box(server->output_layout, lock_surf->output, &box);
    if (box.width > 0 && box.height > 0) {
        wlr_scene_node_set_position(&ls->scene_tree->node, box.x, box.y);
        wlr_session_lock_surface_v1_configure(lock_surf, (uint32_t)box.width, (uint32_t)box.height);
    }

    ls->commit.notify = lock_surface_commit;
    wl_signal_add(&lock_surf->surface->events.commit, &ls->commit);
    ls->destroy.notify = lock_surface_destroy;
    wl_signal_add(&lock_surf->events.destroy, &ls->destroy);
    wl_list_insert(&server->lock_surfaces, &ls->link);
}

static void detach_lock_listeners(struct cruor_server *server) {
    if (server->lock_listeners_active) {
        wl_list_remove(&server->lock_new_surface.link);
        wl_list_remove(&server->lock_unlock.link);
        wl_list_remove(&server->lock_destroy.link);
        server->lock_listeners_active = false;
    }
    server->cur_lock = NULL;
    server->lock_sent = false;
}

static void clear_lock_state(struct cruor_server *server) {
    server->locked = false;
    server->lock_respawn_attempts = 0;
    if (server->lock_respawn_timer) {
        wl_event_source_timer_update(server->lock_respawn_timer, 0);
    }
    wlr_scene_node_set_enabled(&server->lock_tree->node, false);
    detach_lock_listeners(server);
    if (!server->shutting_down) {
        struct cruor_output *out = active_output(server);
        struct cruor_view *fv = mru_candidate(out, NULL);
        if (fv) focus_view(fv);
        else {
            wlr_seat_keyboard_clear_focus(server->seat);
            update_ime_focus(server, NULL);
        }
        update_idle_inhibitors(server);
    }
}

static void handle_lock_unlock(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, lock_unlock);
    clear_lock_state(server);
}

static int lock_respawn_timer_cb(void *data) {
    struct cruor_server *server = data;
    if (server->locked && !server->cur_lock && !server->shutting_down) {
        server->last_lock_respawn_ms = now_mono_ms();
        spawn_cmd(server, "swaylock");
    }
    return 0;
}

static void handle_lock_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, lock_destroy);
    detach_lock_listeners(server);
    if (!server->shutting_down) {
        wlr_log(WLR_ERROR, "session lock client died while locked; keeping session locked");
        reconfigure_lock_surfaces(server);
        wlr_seat_keyboard_clear_focus(server->seat);
        wlr_seat_pointer_clear_focus(server->seat);
        update_ime_focus(server, NULL);
        if (server->locked) {
            int64_t now_ms = now_mono_ms();
            int64_t elapsed = now_ms - server->last_lock_respawn_ms;
            if (elapsed >= 2000) {
                server->lock_respawn_attempts = 1;
                server->last_lock_respawn_ms = now_ms;
                spawn_cmd(server, "swaylock");
            } else if (server->lock_respawn_attempts < 5) {
                server->lock_respawn_attempts++;
                if (!server->lock_respawn_timer) {
                    server->lock_respawn_timer = wl_event_loop_add_timer(server->event_loop, lock_respawn_timer_cb, server);
                }
                if (server->lock_respawn_timer) {
                    int delay_ms = (int)(2000 - elapsed);
                    if (delay_ms < 200) delay_ms = 200;
                    wl_event_source_timer_update(server->lock_respawn_timer, delay_ms);
                }
            } else {
                wlr_log(WLR_ERROR, "swaylock crash loop detected; retrying every 15s (switch to VT2 with Ctrl+Alt+F2 to recover)");
                if (!server->lock_respawn_timer) {
                    server->lock_respawn_timer = wl_event_loop_add_timer(server->event_loop, lock_respawn_timer_cb, server);
                }
                if (server->lock_respawn_timer) {
                    wl_event_source_timer_update(server->lock_respawn_timer, 15000);
                }
            }
        }
    }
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
    server->lock_sent = false;
    deactivate_constraint(server);
    reconfigure_lock_surfaces(server);
    wlr_scene_node_set_enabled(&server->lock_tree->node, true);
    wlr_scene_node_raise_to_top(&server->lock_tree->node);
    wlr_seat_keyboard_clear_focus(server->seat);
    wlr_seat_pointer_clear_focus(server->seat);
    update_ime_focus(server, NULL);

    server->lock_new_surface.notify = handle_lock_new_surface;
    wl_signal_add(&lock->events.new_surface, &server->lock_new_surface);
    server->lock_unlock.notify = handle_lock_unlock;
    wl_signal_add(&lock->events.unlock, &server->lock_unlock);
    server->lock_destroy.notify = handle_lock_destroy;
    wl_signal_add(&lock->events.destroy, &server->lock_destroy);
    server->lock_listeners_active = true;
    update_idle_inhibitors(server);
    maybe_send_locked(server);
}

static struct cruor_view *create_view(struct cruor_server *server, struct cruor_output *out) {
    struct cruor_view *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->server = server;
    v->output = out;
    v->workspace = out ? out->current_ws : 0;
    wl_list_init(&v->mru_link);
    struct wlr_scene_tree *parent = (out && out->ws_trees[v->workspace]) ? out->ws_trees[v->workspace] : server->float_tree;
    v->tree = wlr_scene_tree_create(parent);
    v->popup_tree = wlr_scene_tree_create(server->popup_tree);
    v->tag.type = NODE_VIEW;
    v->tag.ptr = v;
    v->tree->node.data = &v->tag;
    v->popup_tree->node.data = &v->tag;
    wlr_scene_node_set_enabled(&v->popup_tree->node, false);
    for (int i = 0; i < 4; i++) {
        v->border[i] = wlr_scene_rect_create(v->tree, 1, 1, (const float *)&server->col_inactive);
    }
    return v;
}

struct deco_ctx {
    struct wlr_xdg_toplevel_decoration_v1 *deco;
    struct cruor_view *view;
    struct wl_listener req;
    struct wl_listener commit;
    struct wl_listener destroy;
};

static struct cruor_view *find_view_by_xdg(struct cruor_server *server, struct wlr_xdg_toplevel *tl) {
    if (!tl) return NULL;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->is_xwayland && v->xdg == tl) return v;
    }
    return NULL;
}

static void destroy_view_common(struct cruor_view *v) {
    struct cruor_server *server = v->server;
    struct cruor_output *out = v->output;
    bool was_focused = (v == server->focused_view);
    bool was_mapped = v->mapped;
    if (v->deco_ctx) {
        v->deco_ctx->view = NULL;
        v->deco_ctx = NULL;
    }
    if (server->last_tb_click_view == v) {
        server->last_tb_click_view = NULL;
        server->last_tb_click_ms = 0;
    }
    destroy_foreign_toplevel(v);
    if (v->swallowed_by) {
        v->swallowed_by->swallowed_parent = NULL;
        v->swallowed_by = NULL;
    }
    unswallow_for_child(v);
    if (v == server->grabbed_view) reset_cursor_mode(server);
    if (was_focused) {
        server->focused_view = NULL;
        deactivate_constraint(server);
    }
    wl_list_remove(&v->link);
    wl_list_remove(&v->mru_link);
    if (v->tb_wbuf) {
        wlr_buffer_drop(v->tb_wbuf);
        v->tb_wbuf = NULL;
    }
    free(v->tb_title);
    v->tb_title = NULL;
    if (v->popup_tree) wlr_scene_node_destroy(&v->popup_tree->node);
    if (v->tree) wlr_scene_node_destroy(&v->tree->node);
    free(v);
    if (!server->shutting_down && (was_mapped || was_focused)) {
        if (out) arrange_output_views(out);
        if (was_focused) {
            struct cruor_view *fb = mru_candidate(out ? out : active_output(server), NULL);
            if (fb) focus_view(fb);
            else {
                wlr_seat_keyboard_clear_focus(server->seat);
                update_ime_focus(server, NULL);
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
    if (!v->output) v->output = active_output(v->server);
    if (v->xdg->parent != NULL) v->floating = true;
    int min_w = 0, min_h = 0, max_w = 0, max_h = 0;
    view_size_hints(v, &min_w, &min_h, &max_w, &max_h);
    if (min_w > 0 && min_h > 0 && min_w == max_w && min_h == max_h) v->floating = true;
    bool want_center = apply_window_rules(v);
    if (v->float_geom.width < 120 || v->float_geom.height < 80) {
        struct wlr_box geo = v->xdg->base->geometry;
        int bw = view_border_width(v);
        int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
        init_float_geom(v, geo.width > 120 ? geo.width + 2 * bw : 0,
                        geo.height > 80 ? geo.height + 2 * bw + th : 0, want_center);
    } else if (want_center && view_is_floating(v)) {
        init_float_geom(v, v->float_geom.width, v->float_geom.height, true);
    }
    sync_view_layer(v);
    struct cruor_view *swp = find_swallow_parent(v);
    if (swp) swallow_view(swp, v);
    notify_view_scale(v);
    create_foreign_toplevel(v);
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    if (v->output && view_visible_on_output(v, v->output)) {
        focus_view(v);
    } else {
        broadcast_ipc(v->server);
    }
}

static void xdg_toplevel_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, unmap);
    v->mapped = false;
    if (v->tree) wlr_scene_node_set_enabled(&v->tree->node, false);
    sync_view_popup_tree(v);
    if (v->server->last_tb_click_view == v) {
        v->server->last_tb_click_view = NULL;
        v->server->last_tb_click_ms = 0;
    }
    destroy_foreign_toplevel(v);
    struct cruor_view *parent = v->swallowed_parent;
    unswallow_for_child(v);
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        deactivate_constraint(v->server);
        struct cruor_view *fb = parent ? parent : mru_candidate(v->output, v);
        if (fb && fb->mapped) focus_view(fb);
        else {
            wlr_seat_keyboard_clear_focus(v->server->seat);
            update_ime_focus(v->server, NULL);
        }
    }
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    broadcast_ipc(v->server);
}

static void xdg_toplevel_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, commit);
    if (v->xdg->base->initial_commit) {
        struct cruor_output *out = view_output(v);
        wlr_xdg_toplevel_set_wm_capabilities(v->xdg,
            WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE |
            WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
        if (out && out->usable_area.width > 0 && out->usable_area.height > 0) {
            wlr_xdg_toplevel_set_bounds(v->xdg, out->usable_area.width, out->usable_area.height);
        }
        wlr_xdg_toplevel_set_size(v->xdg, 0, 0);
        notify_view_scale(v);
    } else if (v->mapped) {
        struct wlr_box geo = v->xdg->base->geometry;
        if (geo.width != v->last_geo_w || geo.height != v->last_geo_h) {
            update_view_frame(v);
        } else if (geo.x != v->last_geo_x || geo.y != v->last_geo_y) {
            update_view_content_clip(v);
        }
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
    wl_list_remove(&v->set_app_id.link);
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
    if (view_is_floating(v) && !v->fullscreen) {
        if (v->xdg->requested.maximized && !v->maximized) {
            v->restore_geom = v->float_geom;
            v->maximized = true;
        } else if (!v->xdg->requested.maximized && v->maximized) {
            v->maximized = false;
            if (v->restore_geom.width >= 120 && v->restore_geom.height >= 80) {
                v->float_geom = v->restore_geom;
            }
        }
        if (v->output) arrange_output_views(v->output);
    } else if (v->xdg->base->initialized) {
        wlr_xdg_toplevel_set_maximized(v->xdg, false);
        wlr_xdg_surface_schedule_configure(v->xdg->base);
    }
}

static void xdg_toplevel_req_fs(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_fullscreen);
    set_view_fullscreen(v, v->xdg->requested.fullscreen);
}

static void maybe_broadcast_view_meta(struct cruor_view *v) {
    if (!v || !v->server) return;
    if (v == v->server->focused_view ||
        (v->mapped && !v->override_redirect && !v->swallowed_by &&
         v->output && v->workspace == v->output->current_ws)) {
        broadcast_ipc(v->server);
    }
}

static void view_handle_set_meta(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_title);
    view_sync_foreign(v);
    update_view_frame(v);
    maybe_broadcast_view_meta(v);
}

static void view_handle_set_app_id(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_app_id);
    view_sync_foreign(v);
    maybe_broadcast_view_meta(v);
}

static void server_new_xdg_toplevel(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_xdg_toplevel);
    struct wlr_xdg_toplevel *xdg = data;

    struct cruor_view *v = create_view(server, active_output(server));
    if (!v) return;
    v->is_xwayland = false;
    v->xdg = xdg;
    v->content = wlr_scene_xdg_surface_create(v->tree, xdg->base);
    xdg->base->data = v->popup_tree;
    wl_list_insert(&server->views, &v->link);
    wl_list_insert(&server->mru_views, &v->mru_link);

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
    v->set_title.notify = view_handle_set_meta;
    wl_signal_add(&xdg->events.set_title, &v->set_title);
    v->set_app_id.notify = view_handle_set_app_id;
    wl_signal_add(&xdg->events.set_app_id, &v->set_app_id);
}

static void unconstrain_popup(struct cruor_popup *p) {
    struct wlr_surface *root_surf = p->xdg_popup->parent;
    while (root_surf) {
        struct wlr_xdg_surface *xs = wlr_xdg_surface_try_from_wlr_surface(root_surf);
        if (xs && xs->role == WLR_XDG_SURFACE_ROLE_POPUP && xs->popup && xs->popup->parent) {
            root_surf = xs->popup->parent;
        } else {
            break;
        }
    }
    struct cruor_output *out = NULL;
    int plx = 0, ply = 0;
    if (root_surf) {
        struct cruor_view *v = find_view_by_surface(p->server, root_surf);
        if (v) {
            out = view_output(v);
            if (v->popup_tree) wlr_scene_node_coords(&v->popup_tree->node, &plx, &ply);
        } else {
            struct cruor_layer *l;
            wl_list_for_each(l, &p->server->layers, link) {
                if (l->layer_surface && l->layer_surface->surface == root_surf) {
                    struct cruor_output *lo;
                    wl_list_for_each(lo, &p->server->outputs, link) {
                        if (lo->wlr_output == l->layer_surface->output) { out = lo; break; }
                    }
                    if (l->scene_layer) wlr_scene_node_coords(&l->scene_layer->tree->node, &plx, &ply);
                    break;
                }
            }
        }
    }
    if (!out) out = active_output(p->server);
    if (!out) return;
    struct wlr_box box = {0};
    wlr_output_layout_get_box(p->server->output_layout, out->wlr_output, &box);
    box.x -= plx;
    box.y -= ply;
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
    if (!p) return;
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

static void deco_apply_ssd(struct deco_ctx *ctx) {
    enum wlr_xdg_toplevel_decoration_v1_mode mode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
    bool use_ssd = true;
    if (ctx->deco->requested_mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE) {
        mode = WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
        use_ssd = false;
    }
    if (ctx->deco->toplevel->base->initialized) {
        wlr_xdg_toplevel_decoration_v1_set_mode(ctx->deco, mode);
    }
    if (ctx->view) {
        ctx->view->has_ssd_deco = use_ssd;
        if (ctx->view->mapped) update_view_frame(ctx->view);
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
    if (ctx->view && ctx->view->deco_ctx == ctx) {
        ctx->view->deco_ctx = NULL;
        ctx->view->has_ssd_deco = false;
        if (ctx->view->mapped) update_view_frame(ctx->view);
    }
    wl_list_remove(&ctx->req.link);
    wl_list_remove(&ctx->commit.link);
    wl_list_remove(&ctx->destroy.link);
    free(ctx);
}

static void handle_xdg_set_icon(struct wl_listener *listener, void *data) {
    (void)listener;
    (void)data;
}

static void server_new_xdg_deco(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_xdg_deco);
    struct wlr_xdg_toplevel_decoration_v1 *deco = data;
    struct deco_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return;
    ctx->deco = deco;
    ctx->view = find_view_by_xdg(server, deco->toplevel);
    if (ctx->view) ctx->view->deco_ctx = ctx;
    ctx->req.notify = deco_req_mode;
    wl_signal_add(&deco->events.request_mode, &ctx->req);
    ctx->commit.notify = deco_commit;
    wl_signal_add(&deco->toplevel->base->surface->events.commit, &ctx->commit);
    ctx->destroy.notify = deco_destroy;
    wl_signal_add(&deco->events.destroy, &ctx->destroy);
    deco_apply_ssd(ctx);
}

static void layer_focus_if_requested(struct cruor_layer *l) {
    if (l->server->locked || !l->mapped) return;
    enum zwlr_layer_surface_v1_keyboard_interactivity ki = l->layer_surface->current.keyboard_interactive;
    if (ki == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) return;
    if (ki == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND) {
        struct cruor_layer *other;
        wl_list_for_each(other, &l->server->layers, link) {
            if (other != l && other->mapped &&
                other->layer_surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE) {
                return;
            }
        }
    }
    struct wlr_keyboard *kb = wlr_seat_get_keyboard(l->server->seat);
    if (kb) {
        wlr_seat_keyboard_notify_enter(l->server->seat, l->layer_surface->surface,
            kb->keycodes, kb->num_keycodes, &kb->modifiers);
    }
}

static void layer_handle_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, map);
    l->mapped = true;
    struct cruor_output *out;
    wl_list_for_each(out, &l->server->outputs, link) {
        if (out->wlr_output == l->layer_surface->output) arrange_output(out);
    }
    layer_focus_if_requested(l);
}

static void layer_handle_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, unmap);
    l->mapped = false;
    struct cruor_output *out;
    wl_list_for_each(out, &l->server->outputs, link) {
        if (out->wlr_output == l->layer_surface->output) arrange_output(out);
    }
    if (!l->server->locked && !l->server->shutting_down &&
        l->layer_surface->surface == l->server->seat->keyboard_state.focused_surface) {
        if (l->server->focused_view) {
            struct cruor_view *fv = l->server->focused_view;
            l->server->focused_view = NULL;
            focus_view(fv);
        } else {
            focus_next_on_output(active_output(l->server), 1);
        }
        if (l->layer_surface->surface == l->server->seat->keyboard_state.focused_surface) {
            wlr_seat_keyboard_clear_focus(l->server->seat);
            update_ime_focus(l->server, NULL);
        }
    }
}

static void layer_handle_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_layer *l = wl_container_of(listener, l, surface_commit);
    if (!l->layer_surface->initialized || !l->layer_surface->output) return;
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
    if (committed & WLR_LAYER_SURFACE_V1_STATE_KEYBOARD_INTERACTIVITY) {
        if (l->layer_surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE &&
            l->server->seat->keyboard_state.focused_surface == l->layer_surface->surface &&
            !l->server->locked) {
            if (l->server->focused_view) focus_view(l->server->focused_view);
            else wlr_seat_keyboard_clear_focus(l->server->seat);
        } else {
            layer_focus_if_requested(l);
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
    if (!l) return;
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
static bool xwl_is_steam_helper(const struct wlr_xwayland_surface *xwl) {
    const char *cls = xwl->class ? xwl->class : "";
    if (!strcasestr(cls, "steam")) return false;
    const char *ttl = xwl->title ? xwl->title : "";
    if (!*ttl || strcasecmp(ttl, "Steam") == 0) return false;
    if (strcasestr(ttl, "Friends") || strcasestr(ttl, "Settings") ||
        strcasestr(ttl, "Special Offers") || strcasestr(ttl, "Sign in") ||
        strcasestr(ttl, "News") || strcasestr(ttl, "Steam Guard") ||
        strcasestr(ttl, "Properties") || strcasestr(ttl, "Shutdown") ||
        strcasestr(ttl, "Screenshot") || strcasestr(ttl, "Install") ||
        strcasestr(ttl, "Update")) {
        return true;
    }
    return (xwl->width > 0 && xwl->height > 0 && xwl->width <= 480 && xwl->height <= 360);
}

static bool xwl_should_float(const struct wlr_xwayland_surface *xwl) {
    if (!xwl) return false;
    if (xwl->parent != NULL || xwl->modal) return true;
    static const enum wlr_xwayland_net_wm_window_type float_types[] = {
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DIALOG,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_SPLASH,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLBAR,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_MENU,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_POPUP_MENU,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DROPDOWN_MENU,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_COMBO,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_NOTIFICATION,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLTIP,
        WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DND,
    };
    for (size_t i = 0; i < sizeof(float_types) / sizeof(float_types[0]); i++) {
        if (wlr_xwayland_surface_has_window_type(xwl, float_types[i])) return true;
    }
    if (xwl->size_hints) {
        const xcb_size_hints_t *sh = xwl->size_hints;
        if ((sh->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) &&
            (sh->flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE) &&
            sh->min_width > 0 && sh->min_height > 0 &&
            sh->min_width == sh->max_width && sh->min_height == sh->max_height) {
            return true;
        }
    }
    if (xwl_is_steam_helper(xwl)) return true;
    return false;
}

static void xwl_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, map);
    v->mapped = true;
    if (!v->output) v->output = active_output(v->server);
    v->override_redirect = v->xwl->override_redirect;
    if (v->override_redirect) {
        for (int i = 0; i < 4; i++) wlr_scene_node_set_enabled(&v->border[i]->node, false);
        if (v->titlebar_buf) wlr_scene_node_set_enabled(&v->titlebar_buf->node, false);
        wlr_scene_node_reparent(&v->tree->node, v->server->layer_overlay);
        wlr_scene_node_set_enabled(&v->tree->node, true);
        wlr_scene_node_set_position(&v->tree->node, v->xwl->x, v->xwl->y);
        if (v->content) wlr_scene_node_set_position(&v->content->node, 0, 0);
        if (!v->server->locked && wlr_xwayland_surface_override_redirect_wants_focus(v->xwl)) {
            struct wlr_keyboard *kb = wlr_seat_get_keyboard(v->server->seat);
            if (kb && v->xwl->surface) {
                wlr_seat_keyboard_notify_enter(v->server->seat, v->xwl->surface,
                                               kb->keycodes, kb->num_keycodes, &kb->modifiers);
            }
        }
        return;
    }
    if (xwl_should_float(v->xwl)) v->floating = true;
    if (v->xwl->fullscreen) v->fullscreen = true;
    bool want_center = apply_window_rules(v);
    if (v->xwl->maximized_horz && v->xwl->maximized_vert && view_is_floating(v)) v->maximized = true;
    int bw = view_border_width(v);
    int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
    int hint_w = v->xwl->width > 64 ? v->xwl->width + 2 * bw : 0;
    int hint_h = v->xwl->height > 64 ? v->xwl->height + 2 * bw + th : 0;
    if (!want_center && v->output && v->xwl->x > 0 && v->xwl->y > 0 && hint_w > 0 && hint_h > 0 &&
        v->xwl->x < v->output->usable_area.x + v->output->usable_area.width - 48 &&
        v->xwl->y < v->output->usable_area.y + v->output->usable_area.height - 32) {
        v->float_geom = (struct wlr_box){v->xwl->x - bw, v->xwl->y - bw - th, hint_w, hint_h};
        clamp_float_geom(v, &v->float_geom);
    } else {
        init_float_geom(v, hint_w, hint_h, want_center || v->xwl->parent != NULL || v->xwl->modal);
    }
    sync_view_layer(v);
    struct cruor_view *swp = find_swallow_parent(v);
    if (swp) swallow_view(swp, v);
    create_foreign_toplevel(v);
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    if (v->output && view_visible_on_output(v, v->output)) {
        focus_view(v);
    } else {
        broadcast_ipc(v->server);
    }
}

static void xwl_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, unmap);
    v->mapped = false;
    if (v->tree) wlr_scene_node_set_enabled(&v->tree->node, false);
    sync_view_popup_tree(v);
    if (v->server->last_tb_click_view == v) {
        v->server->last_tb_click_view = NULL;
        v->server->last_tb_click_ms = 0;
    }
    destroy_foreign_toplevel(v);
    struct cruor_view *parent = v->swallowed_parent;
    unswallow_for_child(v);
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v->override_redirect && v->xwl && v->xwl->surface &&
        v->server->seat->keyboard_state.focused_surface == v->xwl->surface) {
        struct cruor_view *fb = mru_candidate(v->output ? v->output : active_output(v->server), v);
        if (fb && fb->mapped) focus_view(fb);
        else {
            wlr_seat_keyboard_clear_focus(v->server->seat);
            update_ime_focus(v->server, NULL);
        }
    }
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        deactivate_constraint(v->server);
        struct cruor_view *fb = parent ? parent : mru_candidate(v->output, v);
        if (fb && fb->mapped) focus_view(fb);
        else {
            wlr_seat_keyboard_clear_focus(v->server->seat);
            update_ime_focus(v->server, NULL);
        }
    }
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    broadcast_ipc(v->server);
}

static void xwl_content_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, content_destroy);
    if (v->content_destroy.link.next) {
        wl_list_remove(&v->content_destroy.link);
        v->content_destroy.link.next = NULL;
    }
    v->content = NULL;
}

static void xwl_associate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, associate);
    if (v->content_destroy.link.next) {
        wl_list_remove(&v->content_destroy.link);
        v->content_destroy.link.next = NULL;
    }
    if (v->content) {
        struct wlr_scene_tree *old = v->content;
        v->content = NULL;
        wlr_scene_node_destroy(&old->node);
    }
    v->content = wlr_scene_subsurface_tree_create(v->tree, v->xwl->surface);
    if (v->content) {
        v->content_destroy.notify = xwl_content_destroy;
        wl_signal_add(&v->content->node.events.destroy, &v->content_destroy);
    }
    v->map.notify = xwl_map;
    wl_signal_add(&v->xwl->surface->events.map, &v->map);
    v->unmap.notify = xwl_unmap;
    wl_signal_add(&v->xwl->surface->events.unmap, &v->unmap);
    v->xwl_surface_bound = true;
}

static void xwl_dissociate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, dissociate);
    v->mapped = false;
    if (v->tree) wlr_scene_node_set_enabled(&v->tree->node, false);
    sync_view_popup_tree(v);
    if (v->server->last_tb_click_view == v) {
        v->server->last_tb_click_view = NULL;
        v->server->last_tb_click_ms = 0;
    }
    destroy_foreign_toplevel(v);
    struct cruor_view *parent = v->swallowed_parent;
    unswallow_for_child(v);
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v->override_redirect && v->xwl && v->xwl->surface && !v->server->shutting_down &&
        v->server->seat->keyboard_state.focused_surface == v->xwl->surface) {
        struct cruor_view *fb = mru_candidate(v->output ? v->output : active_output(v->server), v);
        if (fb && fb->mapped) focus_view(fb);
        else {
            wlr_seat_keyboard_clear_focus(v->server->seat);
            update_ime_focus(v->server, NULL);
        }
    }
    if (v == v->server->focused_view && !v->server->shutting_down) {
        v->server->focused_view = NULL;
        deactivate_constraint(v->server);
        struct cruor_view *fb = parent ? parent : mru_candidate(v->output, v);
        if (fb && fb->mapped) focus_view(fb);
        else {
            wlr_seat_keyboard_clear_focus(v->server->seat);
            update_ime_focus(v->server, NULL);
        }
    }
    if (v->xwl_surface_bound) {
        wl_list_remove(&v->map.link);
        wl_list_remove(&v->unmap.link);
        v->xwl_surface_bound = false;
    }
    if (v->content_destroy.link.next) {
        wl_list_remove(&v->content_destroy.link);
        v->content_destroy.link.next = NULL;
    }
    if (v->content) {
        struct wlr_scene_tree *old = v->content;
        v->content = NULL;
        wlr_scene_node_destroy(&old->node);
    }
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    broadcast_ipc(v->server);
}

static void xwl_req_configure(struct wl_listener *listener, void *data) {
    struct cruor_view *v = wl_container_of(listener, v, request_configure);
    struct wlr_xwayland_surface_configure_event *ev = data;
    if (v->xwl->override_redirect) {
        wlr_xwayland_surface_configure(v->xwl, ev->x, ev->y, ev->width, ev->height);
        if (v->mapped) {
            v->geom = (struct wlr_box){ev->x, ev->y, ev->width, ev->height};
            wlr_scene_node_set_position(&v->tree->node, ev->x, ev->y);
        }
        return;
    }
    if (view_is_floating(v) && !v->fullscreen && !v->maximized) {
        int bw = view_border_width(v);
        int th = view_has_titlebar(v) ? CRUOR_TITLEBAR_H : 0;
        bool has_x = (ev->mask & XCB_CONFIG_WINDOW_X) != 0;
        bool has_y = (ev->mask & XCB_CONFIG_WINDOW_Y) != 0;
        bool has_w = (ev->mask & XCB_CONFIG_WINDOW_WIDTH) != 0;
        bool has_h = (ev->mask & XCB_CONFIG_WINDOW_HEIGHT) != 0;
        int bx = (!has_x) ? (v->mapped ? v->float_geom.x : (v->xwl->x - bw)) : (ev->x - bw);
        int by = (!has_y) ? (v->mapped ? v->float_geom.y : (v->xwl->y - bw - th)) : (ev->y - bw - th);
        int bwid = (!has_w) ? (v->mapped ? v->float_geom.width : (v->xwl->width + 2 * bw)) : (ev->width + 2 * bw);
        int bhgt = (!has_h) ? (v->mapped ? v->float_geom.height : (v->xwl->height + 2 * bw + th)) : (ev->height + 2 * bw + th);
        struct wlr_box b = {bx, by, bwid, bhgt};
        clamp_float_geom(v, &b);
        int cw = b.width - 2 * bw;
        int ch = b.height - 2 * bw - th;
        if (cw < 1) cw = 1;
        if (ch < 1) ch = 1;
        wlr_xwayland_surface_configure(v->xwl, b.x + bw, b.y + bw + th, (uint16_t)cw, (uint16_t)ch);
        if (v->mapped) {
            v->geom = b;
            v->float_geom = b;
            wlr_scene_node_set_position(&v->tree->node, b.x, b.y);
            update_view_frame(v);
        }
    } else {
        view_configure_geom(v, v->geom.x, v->geom.y, v->geom.width, v->geom.height);
    }
}

static void xwl_req_activate(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_activate);
    if (v->mapped && !v->override_redirect && v->output) {
        if (v->workspace != v->output->current_ws) {
            v->output->urgent_mask |= (1u << v->workspace);
            sync_ext_workspaces(v->output);
            broadcast_ipc(v->server);
        } else {
            focus_view(v);
        }
    }
}

static void xwl_req_move(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_move);
    begin_interactive(v, CURSOR_MOVE, 0);
}

static void xwl_req_resize(struct wl_listener *listener, void *data) {
    struct cruor_view *v = wl_container_of(listener, v, request_resize);
    struct wlr_xwayland_resize_event *ev = data;
    begin_interactive(v, CURSOR_RESIZE, ev->edges);
}

static void xwl_req_max(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_maximize);
    if (view_is_floating(v) && !v->fullscreen) {
        toggle_view_maximize(v);
    } else if (v->xwl) {
        wlr_xwayland_surface_set_maximized(v->xwl, false, false);
    }
}

static void xwl_req_fs(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_fullscreen);
    if (v->xwl) set_view_fullscreen(v, v->xwl->fullscreen);
}

static void xwl_handle_set_class(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_class);
    view_sync_foreign(v);
    update_view_frame(v);
    maybe_broadcast_view_meta(v);
}

static void xwl_handle_set_hints(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_hints);
    if (!v->mapped) return;
    if (v->xwl && v->xwl->hints && (v->xwl->hints->flags & XCB_ICCCM_WM_HINT_X_URGENCY)) {
        if (v->output && v->workspace != v->output->current_ws) {
            v->output->urgent_mask |= (1u << v->workspace);
            sync_ext_workspaces(v->output);
            broadcast_ipc(v->server);
        }
    }
}

static void xwl_handle_set_size_hints(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_size_hints);
    if (!v->mapped || v->override_redirect) return;
    if (!v->has_float_rule && xwl_should_float(v->xwl) && !v->floating) {
        v->floating = true;
        sync_view_layer(v);
    }
    if (v->output) arrange_output_views(v->output);
}

static void xwl_handle_set_window_type(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_window_type);
    if (!v->mapped || v->override_redirect) return;
    if (!v->has_float_rule && xwl_should_float(v->xwl) && !v->floating) {
        v->floating = true;
        sync_view_layer(v);
        if (v->output) arrange_output_views(v->output);
    }
}

static void xwl_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, destroy);
    if (v->xwl_surface_bound) {
        wl_list_remove(&v->map.link);
        wl_list_remove(&v->unmap.link);
        v->xwl_surface_bound = false;
    }
    if (v->content_destroy.link.next) {
        wl_list_remove(&v->content_destroy.link);
        v->content_destroy.link.next = NULL;
    }
    wl_list_remove(&v->associate.link);
    wl_list_remove(&v->dissociate.link);
    wl_list_remove(&v->request_configure.link);
    wl_list_remove(&v->request_activate.link);
    wl_list_remove(&v->request_move.link);
    wl_list_remove(&v->request_resize.link);
    wl_list_remove(&v->request_maximize.link);
    wl_list_remove(&v->request_fullscreen.link);
    wl_list_remove(&v->set_title.link);
    wl_list_remove(&v->set_class.link);
    wl_list_remove(&v->set_hints.link);
    wl_list_remove(&v->set_size_hints.link);
    wl_list_remove(&v->set_window_type.link);
    wl_list_remove(&v->destroy.link);
    destroy_view_common(v);
}

static void server_new_xwayland_surface(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_xwayland_surface);
    struct wlr_xwayland_surface *xwl = data;

    struct cruor_view *v = create_view(server, active_output(server));
    if (!v) return;
    v->is_xwayland = true;
    v->xwl = xwl;
    wl_list_insert(&server->views, &v->link);
    wl_list_insert(&server->mru_views, &v->mru_link);

    v->associate.notify = xwl_associate;
    wl_signal_add(&xwl->events.associate, &v->associate);
    v->dissociate.notify = xwl_dissociate;
    wl_signal_add(&xwl->events.dissociate, &v->dissociate);
    v->request_configure.notify = xwl_req_configure;
    wl_signal_add(&xwl->events.request_configure, &v->request_configure);
    v->request_activate.notify = xwl_req_activate;
    wl_signal_add(&xwl->events.request_activate, &v->request_activate);
    v->request_move.notify = xwl_req_move;
    wl_signal_add(&xwl->events.request_move, &v->request_move);
    v->request_resize.notify = xwl_req_resize;
    wl_signal_add(&xwl->events.request_resize, &v->request_resize);
    v->request_maximize.notify = xwl_req_max;
    wl_signal_add(&xwl->events.request_maximize, &v->request_maximize);
    v->request_fullscreen.notify = xwl_req_fs;
    wl_signal_add(&xwl->events.request_fullscreen, &v->request_fullscreen);
    v->set_title.notify = view_handle_set_meta;
    wl_signal_add(&xwl->events.set_title, &v->set_title);
    v->set_class.notify = xwl_handle_set_class;
    wl_signal_add(&xwl->events.set_class, &v->set_class);
    v->set_hints.notify = xwl_handle_set_hints;
    wl_signal_add(&xwl->events.set_hints, &v->set_hints);
    v->set_size_hints.notify = xwl_handle_set_size_hints;
    wl_signal_add(&xwl->events.set_size_hints, &v->set_size_hints);
    v->set_window_type.notify = xwl_handle_set_window_type;
    wl_signal_add(&xwl->events.set_window_type, &v->set_window_type);
    v->destroy.notify = xwl_destroy;
    wl_signal_add(&xwl->events.destroy, &v->destroy);
}

static void server_xwayland_ready(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_server *server = wl_container_of(listener, server, xwayland_ready);
    wlr_xwayland_set_seat(server->xwayland, server->seat);
    setenv("DISPLAY", server->xwayland->display_name, 1);
    wlr_log(WLR_INFO, "XWayland ready on DISPLAY=%s", server->xwayland->display_name);
}
#endif

struct strbuf {
    char *data;
    size_t len;
    size_t cap;
};

static void sb_append(struct strbuf *sb, const char *s, size_t n) {
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2 : 1024;
        while (ncap < sb->len + n + 1) ncap *= 2;
        char *nd = realloc(sb->data, ncap);
        if (!nd) return;
        sb->data = nd;
        sb->cap = ncap;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_append_str(struct strbuf *sb, const char *s) {
    if (s) sb_append(sb, s, strlen(s));
}

static void sb_append_json_str(struct strbuf *sb, const char *s) {
    sb_append(sb, "\"", 1);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            if (*p == '"') sb_append(sb, "\\\"", 2);
            else if (*p == '\\') sb_append(sb, "\\\\", 2);
            else if (*p == '\n') sb_append(sb, "\\n", 2);
            else if (*p == '\r') sb_append(sb, "\\r", 2);
            else if (*p == '\t') sb_append(sb, "\\t", 2);
            else if (*p < 0x20) {
                char esc[8];
                int k = snprintf(esc, sizeof(esc), "\\u%04x", *p);
                if (k > 0) sb_append(sb, esc, (size_t)k);
            } else {
                sb_append(sb, (const char *)p, 1);
            }
        }
    }
    sb_append(sb, "\"", 1);
}

static void ipc_send_outputs(struct cruor_server *server, int cfd) {
    struct strbuf sb = {0};
    sb_append_str(&sb, "[");
    bool first = true;
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        int w = 0, h = 0;
        bool en = out->wlr_output->enabled;
        if (en) wlr_output_effective_resolution(out->wlr_output, &w, &h);
        if (!first) sb_append_str(&sb, ",");
        first = false;
        const char *m = ws_mode_name(out->ws_modes[out->current_ws]);
        sb_append_str(&sb, "{\"name\":");
        sb_append_json_str(&sb, out->wlr_output->name);
        char tail[224];
        snprintf(tail, sizeof(tail),
            ",\"enabled\":%s,\"width\":%d,\"height\":%d,\"scale\":%.2f,\"ws\":%d,\"mode\":\"%s\",\"layout\":\"%s\"}",
            en ? "true" : "false", w, h, out->wlr_output->scale, out->current_ws + 1, m, m);
        sb_append_str(&sb, tail);
    }
    sb_append_str(&sb, "]\n");
    if (sb.data) send_ipc_line(server, cfd, sb.data);
    free(sb.data);
}

static void ipc_send_clients(struct cruor_server *server, int cfd) {
    struct strbuf sb = {0};
    sb_append_str(&sb, "[");
    bool first = true;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->mapped || v->override_redirect) continue;
        if (!first) sb_append_str(&sb, ",");
        first = false;
        const char *oname = (v->output && v->output->wlr_output) ? v->output->wlr_output->name : "";
        sb_append_str(&sb, "{\"output\":");
        sb_append_json_str(&sb, oname);
        char mid[160];
        snprintf(mid, sizeof(mid),
            ",\"ws\":%d,\"floating\":%s,\"maximized\":%s,\"fullscreen\":%s,\"minimized\":%s,\"title\":",
            v->workspace + 1, view_is_floating(v) ? "true" : "false",
            v->maximized ? "true" : "false", v->fullscreen ? "true" : "false",
            v->minimized ? "true" : "false");
        sb_append_str(&sb, mid);
        sb_append_json_str(&sb, view_title(v));
        sb_append_str(&sb, "}");
    }
    sb_append_str(&sb, "]\n");
    if (sb.data) send_ipc_line(server, cfd, sb.data);
    free(sb.data);
}

static bool is_valid_wall_mode(const char *m) {
    return strcmp(m, "fill") == 0 || strcmp(m, "fit") == 0 ||
           strcmp(m, "stretch") == 0 || strcmp(m, "center") == 0 ||
           strcmp(m, "tile") == 0;
}

static void handle_ipc_cmd(struct cruor_server *server, int cfd, const char *line) {
    if (server->locked &&
        strcmp(line, "outputs") != 0 &&
        strcmp(line, "clients") != 0 &&
        strcmp(line, "state") != 0) {
        send_ipc_line(server, cfd, "ERROR screen locked\n");
        return;
    }
    struct cruor_output *out = active_output(server);
    if (strncmp(line, "ws ", 3) == 0) {
        char *endp = NULL;
        long n = strtol(line + 3, &endp, 10);
        if (endp == line + 3 || n < 1 || n > NUM_WORKSPACES) {
            send_ipc_line(server, cfd, "ERROR invalid workspace\n");
            return;
        }
        while (*endp == ' ') endp++;
        struct cruor_output *target = out;
        if (*endp) {
            target = NULL;
            struct cruor_output *cand;
            wl_list_for_each(cand, &server->outputs, link) {
                char tok[64];
                sanitize_token(cand->wlr_output->name, tok, sizeof(tok));
                if (strcmp(cand->wlr_output->name, endp) == 0 || strcmp(tok, endp) == 0) {
                    target = cand;
                    break;
                }
            }
            if (!target) {
                send_ipc_line(server, cfd, "ERROR unknown output\n");
                return;
            }
        }
        if (!target) {
            send_ipc_line(server, cfd, "ERROR no active output\n");
            return;
        }
        switch_workspace_on_output(target, (int)n - 1);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strncmp(line, "spawn ", 6) == 0) {
        if (!line[6]) {
            send_ipc_line(server, cfd, "ERROR empty command\n");
            return;
        }
        spawn_cmd(server, line + 6);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strcmp(line, "reload") == 0) {
        reload_theme(server);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strncmp(line, "wallpaper ", 10) == 0) {
        char argbuf[1024];
        snprintf(argbuf, sizeof(argbuf), "%s", line + 10);
        char *p1 = argbuf;
        while (*p1 == ' ') p1++;
        if (strncmp(p1, "clear", 5) == 0 && (p1[5] == '\0' || p1[5] == ' ')) {
            char *oname = p1 + 5;
            while (*oname == ' ') oname++;
            if (*oname) {
                for (int i = 0; i < server->theme.n_wall_outputs; ) {
                    if (strcmp(server->theme.wall_outputs[i].output, oname) == 0) {
                        for (int j = i; j < server->theme.n_wall_outputs - 1; j++) {
                            server->theme.wall_outputs[j] = server->theme.wall_outputs[j + 1];
                        }
                        server->theme.n_wall_outputs--;
                    } else {
                        i++;
                    }
                }
                if (server->theme.n_wall_outputs == 0) server->wall_out_ipc_override = false;
            } else {
                server->theme.wallpaper[0] = '\0';
                server->theme.n_wall_outputs = 0;
                server->wall_ipc_override = false;
                server->wall_out_ipc_override = false;
            }
            reload_wallpaper(server);
            send_ipc_line(server, cfd, "OK\n");
        } else {
            char wpath[512] = {0}, wmode[16] = "fill", wout[64] = {0};
            if (*p1 == '"') {
                p1++;
                size_t wi = 0;
                bool closed = false;
                bool too_long = false;
                while (*p1) {
                    if (*p1 == '\\' && (p1[1] == '"' || p1[1] == '\\')) {
                        p1++;
                    } else if (*p1 == '"') {
                        closed = true;
                        p1++;
                        break;
                    }
                    if (wi + 1 < sizeof(wpath)) wpath[wi++] = *p1;
                    else too_long = true;
                    p1++;
                }
                wpath[wi] = '\0';
                if (!closed) {
                    send_ipc_line(server, cfd, "ERROR unclosed quote in wallpaper command\n");
                    return;
                }
                if (too_long) {
                    send_ipc_line(server, cfd, "ERROR wallpaper path too long\n");
                    return;
                }
                while (*p1 == ' ') p1++;
            } else {
                char *sp = strchr(p1, ' ');
                size_t plen = sp ? (size_t)(sp - p1) : strlen(p1);
                if (plen >= sizeof(wpath)) {
                    send_ipc_line(server, cfd, "ERROR wallpaper path too long\n");
                    return;
                }
                memcpy(wpath, p1, plen);
                wpath[plen] = '\0';
                if (sp) {
                    p1 = sp + 1;
                    while (*p1 == ' ') p1++;
                } else {
                    p1 = "";
                }
            }
            if (wpath[0] == '~' && (wpath[1] == '/' || wpath[1] == '\0')) {
                const char *home = getenv("HOME");
                if (home && *home) {
                    char exp[512];
                    int en = snprintf(exp, sizeof(exp), "%s%s", home, wpath + 1);
                    if (en < 0 || (size_t)en >= sizeof(wpath)) {
                        send_ipc_line(server, cfd, "ERROR wallpaper path too long\n");
                        return;
                    }
                    memcpy(wpath, exp, (size_t)en + 1);
                }
            }
            if (!wpath[0]) {
                send_ipc_line(server, cfd, "ERROR missing wallpaper path\n");
                return;
            }
            if (access(wpath, R_OK) != 0) {
                send_ipc_line(server, cfd, "ERROR wallpaper file not found\n");
                return;
            }
            if (*p1) {
                char *sp = strchr(p1, ' ');
                if (sp) {
                    *sp = '\0';
                    snprintf(wmode, sizeof(wmode), "%.15s", p1);
                    p1 = sp + 1;
                    while (*p1 == ' ') p1++;
                    if (*p1) snprintf(wout, sizeof(wout), "%.63s", p1);
                } else {
                    snprintf(wmode, sizeof(wmode), "%.15s", p1);
                }
            }
            if (!is_valid_wall_mode(wmode)) {
                send_ipc_line(server, cfd, "ERROR invalid wallpaper mode\n");
                return;
            }
            if (wout[0]) {
                bool found_out = false;
                struct cruor_output *co;
                wl_list_for_each(co, &server->outputs, link) {
                    if (co->wlr_output && strcmp(co->wlr_output->name, wout) == 0) { found_out = true; break; }
                }
                if (!found_out) {
                    send_ipc_line(server, cfd, "ERROR unknown output\n");
                    return;
                }
            }
            struct stat wsb;
            bool have_wsb = (stat(wpath, &wsb) == 0);
            int test_w = 0, test_h = 0;
            struct wlr_buffer *test_buf = load_wallpaper_png(wpath, &test_w, &test_h);
            if (!test_buf) {
                send_ipc_line(server, cfd, "ERROR invalid wallpaper image\n");
                return;
            }
            if (wout[0]) {
                int idx = -1;
                for (int i = 0; i < server->theme.n_wall_outputs; i++) {
                    if (strcmp(server->theme.wall_outputs[i].output, wout) == 0) { idx = i; break; }
                }
                if (idx < 0) {
                    if (server->theme.n_wall_outputs >= CRUOR_MAX_WALL_OUT) {
                        wlr_buffer_drop(test_buf);
                        send_ipc_line(server, cfd, "ERROR too many per-output wallpapers\n");
                        return;
                    }
                    idx = server->theme.n_wall_outputs++;
                }
                snprintf(server->theme.wall_outputs[idx].output, sizeof(server->theme.wall_outputs[idx].output), "%s", wout);
                snprintf(server->theme.wall_outputs[idx].path, sizeof(server->theme.wall_outputs[idx].path), "%s", wpath);
                snprintf(server->theme.wall_outputs[idx].mode, sizeof(server->theme.wall_outputs[idx].mode), "%s", wmode);
                server->wall_out_ipc_override = true;
                struct cruor_output *co;
                wl_list_for_each(co, &server->outputs, link) {
                    if (co->wlr_output && strcmp(co->wlr_output->name, wout) == 0) {
                        if (co->wall_buf) { wlr_buffer_drop(co->wall_buf); co->wall_buf = NULL; }
                        if (strcmp(wmode, "tile") == 0) {
                            co->wall_path[0] = '\0';
                            co->wall_mode[0] = '\0';
                            co->wall_w = 0;
                            co->wall_h = 0;
                            co->wall_scale = 0.0f;
                        } else {
                            co->wall_buf = test_buf;
                            co->wall_w = test_w;
                            co->wall_h = test_h;
                            co->wall_scale = co->wlr_output->scale >= 1.0f ? co->wlr_output->scale : 1.0f;
                            snprintf(co->wall_path, sizeof(co->wall_path), "%s", wpath);
                            snprintf(co->wall_mode, sizeof(co->wall_mode), "%s", wmode);
                            if (have_wsb) {
                                co->wall_mtime = wsb.st_mtim;
                                co->wall_size = wsb.st_size;
                                co->wall_ino = wsb.st_ino;
                            }
                            test_buf = NULL;
                        }
                        apply_wallpaper_to_output(co);
                        break;
                    }
                }
                if (test_buf) wlr_buffer_drop(test_buf);
            } else {
                snprintf(server->theme.wallpaper, sizeof(server->theme.wallpaper), "%s", wpath);
                snprintf(server->theme.wallpaper_mode, sizeof(server->theme.wallpaper_mode), "%s", wmode);
                server->wall_ipc_override = true;
                if (strcmp(wmode, "tile") != 0) {
                    if (server->wallpaper_buf) wlr_buffer_drop(server->wallpaper_buf);
                    server->wallpaper_buf = test_buf;
                    server->wallpaper_w = test_w;
                    server->wallpaper_h = test_h;
                    snprintf(server->wallpaper_path, sizeof(server->wallpaper_path), "%s", wpath);
                    snprintf(server->wallpaper_mode, sizeof(server->wallpaper_mode), "%s", wmode);
                    if (have_wsb) {
                        server->wallpaper_mtime = wsb.st_mtim;
                        server->wallpaper_size = wsb.st_size;
                        server->wallpaper_ino = wsb.st_ino;
                    }
                    test_buf = NULL;
                    struct cruor_output *co;
                    wl_list_for_each(co, &server->outputs, link) {
                        apply_wallpaper_to_output(co);
                    }
                } else {
                    wlr_buffer_drop(test_buf);
                    reload_wallpaper(server);
                }
            }
            send_ipc_line(server, cfd, "OK\n");
        }
    } else if (strcmp(line, "toggle_mode") == 0) {
        if (!out) { send_ipc_line(server, cfd, "ERROR no active output\n"); return; }
        toggle_workspace_mode(out);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strcmp(line, "toggle_float") == 0) {
        toggle_view_floating(server->focused_view, false);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strcmp(line, "maximize") == 0) {
        toggle_view_maximize(server->focused_view);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strcmp(line, "unminimize") == 0 || strncmp(line, "unminimize ", 11) == 0) {
        const char *arg = (strncmp(line, "unminimize ", 11) == 0) ? (line + 11) : "";
        while (*arg == ' ') arg++;
        bool restored = false;
        if (strcmp(arg, "all") == 0) {
            struct cruor_view *v, *to_focus = NULL;
            wl_list_for_each(v, &server->views, link) {
                if (v->mapped && !v->override_redirect && v->minimized) {
                    v->minimized = false;
                    sync_view_layer(v);
                    restored = true;
                    if (out && v->output == out && v->workspace == out->current_ws) {
                        to_focus = v;
                    } else if (!to_focus) {
                        to_focus = v;
                    }
                }
            }
            struct cruor_output *co;
            wl_list_for_each(co, &server->outputs, link) arrange_output_views(co);
            if (to_focus) {
                if (to_focus->output && to_focus->output->current_ws != to_focus->workspace) {
                    switch_workspace_on_output(to_focus->output, to_focus->workspace);
                }
                focus_view(to_focus);
            }
            broadcast_ipc(server);
        } else if (*arg) {
            char *endp = NULL;
            errno = 0;
            long want = strtol(arg, &endp, 10);
            if (endp == arg || *endp != '\0' || errno == ERANGE || want < 0) {
                send_ipc_line(server, cfd, "ERROR invalid unminimize index\n");
                return;
            }
            long idx = 0;
            struct cruor_view *v, *target = NULL;
            wl_list_for_each(v, &server->views, link) {
                if (!v->mapped || v->override_redirect) continue;
                if (idx == want) {
                    target = v;
                    break;
                }
                idx++;
            }
            if (!target) {
                send_ipc_line(server, cfd, "ERROR invalid unminimize index\n");
                return;
            }
            if (!target->minimized) {
                send_ipc_line(server, cfd, "ERROR window is not minimized\n");
                return;
            }
            if (target->output && target->output->current_ws != target->workspace) {
                switch_workspace_on_output(target->output, target->workspace);
            }
            target->minimized = false;
            sync_view_layer(target);
            if (target->output) arrange_output_views(target->output);
            focus_view(target);
            broadcast_ipc(server);
            restored = true;
        } else {
            struct cruor_view *target = NULL;
            struct cruor_view *v;
            wl_list_for_each(v, &server->views, link) {
                if (v->mapped && !v->override_redirect && v->minimized) {
                    if (out && v->output == out && v->workspace == out->current_ws) { target = v; break; }
                    if (!target) target = v;
                }
            }
            if (target) {
                if (target->output && target->output->current_ws != target->workspace) {
                    switch_workspace_on_output(target->output, target->workspace);
                }
                target->minimized = false;
                sync_view_layer(target);
                if (target->output) arrange_output_views(target->output);
                focus_view(target);
                broadcast_ipc(server);
                restored = true;
            }
        }
        send_ipc_line(server, cfd, restored ? "OK\n" : "ERROR no minimized window\n");
    } else if (strncmp(line, "activate ", 9) == 0) {
        const char *arg = line + 9;
        while (*arg == ' ') arg++;
        char *endp = NULL;
        errno = 0;
        long want = strtol(arg, &endp, 10);
        if (endp == arg || *endp != '\0' || errno == ERANGE || want < 0) {
            send_ipc_line(server, cfd, "ERROR invalid activate index\n");
            return;
        }
        long idx = 0;
        struct cruor_view *v, *target = NULL;
        wl_list_for_each(v, &server->views, link) {
            if (!v->mapped || v->override_redirect) continue;
            if (idx == want) {
                target = v;
                break;
            }
            idx++;
        }
        if (!target) {
            send_ipc_line(server, cfd, "ERROR invalid activate index\n");
            return;
        }
        if (target->swallowed_by) target = target->swallowed_by;
        if (target->output && target->output->current_ws != target->workspace) {
            switch_workspace_on_output(target->output, target->workspace);
        }
        if (target->minimized) {
            target->minimized = false;
            sync_view_layer(target);
            if (target->output) arrange_output_views(target->output);
        }
        focus_view(target);
        broadcast_ipc(server);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strcmp(line, "move_output") == 0) {
        move_focused_to_next_output(server);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strncmp(line, "focus ", 6) == 0) {
        const char *arg = line + 6;
        if (strcmp(arg, "next") == 0) focus_next_on_output(out, 1);
        else if (strcmp(arg, "prev") == 0) focus_next_on_output(out, -1);
        else { send_ipc_line(server, cfd, "ERROR invalid focus direction\n"); return; }
        send_ipc_line(server, cfd, "OK\n");
    } else if (strncmp(line, "layout ", 7) == 0) {
        if (!out) { send_ipc_line(server, cfd, "ERROR no active output\n"); return; }
        const char *arg = line + 7;
        if (strcmp(arg, "cycle") == 0) toggle_workspace_mode(out);
        else if (strcmp(arg, "float") == 0) set_workspace_mode(out, WS_MODE_FLOAT);
        else if (strcmp(arg, "tile") == 0) set_workspace_mode(out, WS_MODE_TILE);
        else { send_ipc_line(server, cfd, "ERROR invalid layout\n"); return; }
        send_ipc_line(server, cfd, "OK\n");
    } else if (strncmp(line, "resize ", 7) == 0) {
        int dx = 0, dy = 0;
        if (sscanf(line + 7, "%d %d", &dx, &dy) != 2) {
            send_ipc_line(server, cfd, "ERROR invalid resize args\n");
            return;
        }
        resize_focused_by(server, dx, dy);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strncmp(line, "osd ", 4) == 0) {
        if (!line[4]) { send_ipc_line(server, cfd, "ERROR empty osd payload\n"); return; }
        char buf[256];
        snprintf(buf, sizeof(buf), "OSD %s\n", line + 4);
        broadcast_ipc_raw(server, buf);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strcmp(line, "kb_next") == 0) {
        cycle_kb_layout(server);
        send_ipc_line(server, cfd, "OK\n");
    } else if (strcmp(line, "outputs") == 0) {
        ipc_send_outputs(server, cfd);
    } else if (strcmp(line, "clients") == 0) {
        ipc_send_clients(server, cfd);
    } else if (strcmp(line, "state") == 0) {
        char kb_short[16];
        active_kb_layout_short(server, kb_short, sizeof(kb_short));
        const char *wm_s = ws_mode_name(out ? out->ws_modes[out->current_ws] : WS_MODE_TILE);
        const char *mode_s = wm_s;
        if (server->focused_view && server->focused_view->mapped) {
            mode_s = server->focused_view->fullscreen ? "full"
                : (view_is_floating(server->focused_view) ? "float" : "tile");
        }
        struct strbuf sb = {0};
        sb_append_str(&sb, "{\"output\":");
        sb_append_json_str(&sb, (out && out->wlr_output) ? out->wlr_output->name : "");
        char mid[128];
        snprintf(mid, sizeof(mid), ",\"ws\":%d,\"mode\":\"%s\",\"layout\":\"%s\",\"kb\":",
                 out ? out->current_ws + 1 : 1, mode_s, wm_s);
        sb_append_str(&sb, mid);
        sb_append_json_str(&sb, kb_short);
        sb_append_str(&sb, ",\"theme\":");
        sb_append_json_str(&sb, server->theme.name);
        sb_append_str(&sb, "}\n");
        if (sb.data) send_ipc_line(server, cfd, sb.data);
        free(sb.data);
    } else if (strcmp(line, "quit") == 0) {
        send_ipc_line(server, cfd, "OK\n");
        wl_display_terminate(server->wl_display);
    } else {
        send_ipc_line(server, cfd, "ERROR unknown command\n");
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
    server->ipc_discard[slot] = false;
    free(server->ipc_outbuf[slot]);
    server->ipc_outbuf[slot] = NULL;
    server->ipc_outlen[slot] = 0;
    server->ipc_outoff[slot] = 0;
    server->ipc_outcap[slot] = 0;
}

static void flush_ipc_slot(struct cruor_server *server, int slot) {
    if (slot < 0 || slot >= MAX_IPC_CLIENTS || server->ipc_clients[slot] < 0) return;
    int fd = server->ipc_clients[slot];
    while (server->ipc_outoff[slot] < server->ipc_outlen[slot]) {
        size_t rem = server->ipc_outlen[slot] - server->ipc_outoff[slot];
        ssize_t n = send(fd, server->ipc_outbuf[slot] + server->ipc_outoff[slot], rem, MSG_NOSIGNAL);
        if (n > 0) {
            server->ipc_outoff[slot] += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        drop_ipc_client(server, slot);
        return;
    }
    server->ipc_outoff[slot] = 0;
    server->ipc_outlen[slot] = 0;
    if (server->ipc_client_srcs[slot]) {
        wl_event_source_fd_update(server->ipc_client_srcs[slot], WL_EVENT_READABLE);
    }
}

static int ipc_client_event(int fd, uint32_t mask, void *data) {
    struct cruor_server *server = data;
    int slot = -1;
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] == fd) { slot = i; break; }
    }
    if (slot < 0) return 0;

    if (mask & WL_EVENT_WRITABLE) {
        flush_ipc_slot(server, slot);
        if (server->ipc_clients[slot] < 0) return 0;
    }

    char tmp[512];
    ssize_t n = 0;
    if (mask & WL_EVENT_READABLE) {
        while ((n = read(fd, tmp, sizeof(tmp))) > 0) {
            for (ssize_t i = 0; i < n; i++) {
                char ch = tmp[i];
                if (server->ipc_discard[slot]) {
                    if (ch == '\n') server->ipc_discard[slot] = false;
                    continue;
                }
                if (ch == '\n') {
                    server->ipc_bufs[slot][server->ipc_lens[slot]] = '\0';
                    char *start = server->ipc_bufs[slot];
                    size_t len = server->ipc_lens[slot];
                    while (len > 0 && (start[len - 1] == '\r' || start[len - 1] == ' ')) start[--len] = '\0';
                    if (*start) handle_ipc_cmd(server, fd, start);
                    if (server->ipc_clients[slot] < 0) return 0;
                    server->ipc_lens[slot] = 0;
                    continue;
                }
                if (server->ipc_lens[slot] + 1 >= IPC_BUF_CAP) {
                    server->ipc_lens[slot] = 0;
                    server->ipc_discard[slot] = true;
                    send_ipc_slot(server, slot, "ERROR command too long\n");
                    if (server->ipc_clients[slot] < 0) return 0;
                    continue;
                }
                server->ipc_bufs[slot][server->ipc_lens[slot]++] = ch;
            }
        }
    }

    if ((mask & WL_EVENT_READABLE) && (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK))) {
        drop_ipc_client(server, slot);
    } else if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) {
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
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0 ||
        (cred.uid != geteuid() && cred.uid != 0)) {
        close(cfd);
        return 0;
    }

    fcntl(cfd, F_SETFD, FD_CLOEXEC);
    fcntl(cfd, F_SETFL, O_NONBLOCK);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (server->ipc_clients[i] < 0) {
            server->ipc_clients[i] = cfd;
            server->ipc_lens[i] = 0;
            server->ipc_discard[i] = false;
            server->ipc_client_srcs[i] = wl_event_loop_add_fd(
                server->event_loop, cfd, WL_EVENT_READABLE, ipc_client_event, server);
            char stline[384];
            format_state_line(server, stline, sizeof(stline));
            send_ipc_slot(server, i, stline);
            struct cruor_output *out;
            wl_list_for_each(out, &server->outputs, link) {
                format_outstate_line(out, stline, sizeof(stline));
                if (stline[0]) send_ipc_slot(server, i, stline);
                if (server->ipc_clients[i] < 0) return 0;
                int min_cnt = 0;
                struct cruor_view *mv;
                wl_list_for_each(mv, &server->views, link) {
                    if (mv->mapped && !mv->override_redirect && mv->minimized && mv->output == out) {
                        min_cnt++;
                    }
                }
                char ntok[64];
                sanitize_token(out->wlr_output->name, ntok, sizeof(ntok));
                char mbuf[128];
                snprintf(mbuf, sizeof(mbuf), "MIN %s %d\n", ntok[0] ? ntok : "default", min_cnt);
                send_ipc_slot(server, i, mbuf);
                if (server->ipc_clients[i] < 0) return 0;
                if (!emit_output_tasks_slot(server, i, out, ntok)) return 0;
            }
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
    int plen = snprintf(server->ipc_path, sizeof(server->ipc_path), "%s/cruorwm.sock", runtime);
    if (plen < 0 || (size_t)plen >= sizeof(server->ipc_path)) {
        wlr_log(WLR_ERROR, "IPC socket path too long for %s", runtime);
        server->ipc_path[0] = '\0';
        return;
    }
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

static bool cruor_global_filter(const struct wl_client *client, const struct wl_global *global, void *data) {
    (void)client;
    struct cruor_server *server = data;
    if (server->locked) {
        if ((server->screencopy_mgr && global == server->screencopy_mgr->global) ||
            (server->data_ctl_mgr && global == server->data_ctl_mgr->global) ||
            (server->ext_data_ctl_mgr && global == server->ext_data_ctl_mgr->global) ||
            (server->vptr_mgr && global == server->vptr_mgr->global) ||
            (server->vkb_mgr && global == server->vkb_mgr->global)) {
            return false;
        }
    }
    return true;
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
    server.prev_default_mode = server.config.default_mode;
    server.theme_rev = 1;
    char tb_font_spec[112];
    format_tb_font_spec(server.theme.font, tb_font_spec, sizeof(tb_font_spec));
    server.tb_font = pango_font_description_from_string(tb_font_spec);
    snprintf(server.prev_kb_layout, sizeof(server.prev_kb_layout), "%s", server.config.kb_layout);
    snprintf(server.prev_kb_options, sizeof(server.prev_kb_options), "%s", server.config.kb_options);
    server.master_ratio = server.config.master_ratio;
    server.nmaster = server.config.nmaster;
    struct cruor_rgba raw_bg = cruor_parse_hex(server.theme.bg_hex, 1.0f);
    struct cruor_rgba raw_act = cruor_parse_hex(server.theme.border_active_hex, 1.0f);
    struct cruor_rgba raw_in = cruor_parse_hex(server.theme.border_inactive_hex, 1.0f);
    server.col_bg = (struct cruor_rgba){raw_bg.r * raw_bg.a, raw_bg.g * raw_bg.a, raw_bg.b * raw_bg.a, raw_bg.a};
    server.col_active = (struct cruor_rgba){raw_act.r * raw_act.a, raw_act.g * raw_act.a, raw_act.b * raw_act.a, raw_act.a};
    server.col_inactive = (struct cruor_rgba){raw_in.r * raw_in.a, raw_in.g * raw_in.a, raw_in.b * raw_in.a, raw_in.a};
    server.constraint_destroy.notify = constraint_handle_destroy;

    char cur_sz[16];
    snprintf(cur_sz, sizeof(cur_sz), "%d", server.config.xcursor_size > 0 ? server.config.xcursor_size : 24);
    setenv("XCURSOR_SIZE", cur_sz, 0);
    if (server.config.xcursor_theme[0]) setenv("XCURSOR_THEME", server.config.xcursor_theme, 0);

    server.wl_display = wl_display_create();
    server.event_loop = wl_display_get_event_loop(server.wl_display);
    server.backend = wlr_backend_autocreate(server.event_loop, &server.session);
    if (!server.backend) return 1;

    server.renderer = wlr_renderer_autocreate(server.backend);
    if (!server.renderer) return 1;
    wlr_renderer_init_wl_display(server.renderer, server.wl_display);

    server.allocator = wlr_allocator_autocreate(server.backend, server.renderer);
    if (!server.allocator) return 1;

    server.compositor = wlr_compositor_create(server.wl_display, 6, server.renderer);
    wlr_subcompositor_create(server.wl_display);
    wlr_data_device_manager_create(server.wl_display);
    server.data_ctl_mgr = wlr_data_control_manager_v1_create(server.wl_display);
    server.ext_data_ctl_mgr = wlr_ext_data_control_manager_v1_create(server.wl_display, 1);
    wlr_primary_selection_v1_device_manager_create(server.wl_display);
    server.screencopy_mgr = wlr_screencopy_manager_v1_create(server.wl_display);
    wl_display_set_global_filter(server.wl_display, cruor_global_filter, &server);
    wlr_viewporter_create(server.wl_display);
    wlr_fractional_scale_manager_v1_create(server.wl_display, 1);
    wl_list_init(&server.idle_inhibitors);
    server.idle_inhibit_mgr = wlr_idle_inhibit_v1_create(server.wl_display);
    server.new_idle_inhibitor.notify = handle_new_idle_inhibitor;
    wl_signal_add(&server.idle_inhibit_mgr->events.new_inhibitor, &server.new_idle_inhibitor);
    server.idle_notifier = wlr_idle_notifier_v1_create(server.wl_display);
    server.rel_ptr_mgr = wlr_relative_pointer_manager_v1_create(server.wl_display);
    server.ptr_constraints = wlr_pointer_constraints_v1_create(server.wl_display);
    server.new_ptr_constraint.notify = server_new_ptr_constraint;
    wl_signal_add(&server.ptr_constraints->events.new_constraint, &server.new_ptr_constraint);
    server.tearing_mgr = wlr_tearing_control_manager_v1_create(server.wl_display, 1);

    int drm_fd = wlr_renderer_get_drm_fd(server.renderer);
    if (drm_fd >= 0) {
        wlr_linux_drm_syncobj_manager_v1_create(server.wl_display, 1, drm_fd);
    }

    server.xdg_activation = wlr_xdg_activation_v1_create(server.wl_display);
    server.xdg_activation_req.notify = handle_xdg_activation_req;
    wl_signal_add(&server.xdg_activation->events.request_activate, &server.xdg_activation_req);

    server.cursor_shape_mgr = wlr_cursor_shape_manager_v1_create(server.wl_display, 1);
    server.cursor_shape_req.notify = handle_cursor_shape_req;
    wl_signal_add(&server.cursor_shape_mgr->events.request_set_shape, &server.cursor_shape_req);

    server.foreign_toplevel_mgr = wlr_foreign_toplevel_manager_v1_create(server.wl_display);

    server.ext_ws_mgr = wlr_ext_workspace_manager_v1_create(server.wl_display, 1);
    server.ext_ws_commit.notify = handle_ext_ws_commit;
    wl_signal_add(&server.ext_ws_mgr->events.commit, &server.ext_ws_commit);

    wl_list_init(&server.text_inputs);
    server.ti_mgr = wlr_text_input_manager_v3_create(server.wl_display);
    server.new_ti.notify = handle_new_ti;
    wl_signal_add(&server.ti_mgr->events.new_text_input, &server.new_ti);

    server.im_mgr = wlr_input_method_manager_v2_create(server.wl_display);
    server.new_im.notify = handle_new_im;
    wl_signal_add(&server.im_mgr->events.new_input_method, &server.new_im);

    server.vptr_mgr = wlr_virtual_pointer_manager_v1_create(server.wl_display);
    server.new_vptr.notify = handle_new_vptr;
    wl_signal_add(&server.vptr_mgr->events.new_virtual_pointer, &server.new_vptr);

    server.vkb_mgr = wlr_virtual_keyboard_manager_v1_create(server.wl_display);
    server.new_vkb.notify = handle_new_vkb;
    wl_signal_add(&server.vkb_mgr->events.new_virtual_keyboard, &server.new_vkb);

    server.output_layout = wlr_output_layout_create(server.wl_display);
    wlr_xdg_output_manager_v1_create(server.wl_display, server.output_layout);
    server.output_mgr = wlr_output_manager_v1_create(server.wl_display);
    server.output_mgr_apply.notify = handle_output_mgr_apply;
    wl_signal_add(&server.output_mgr->events.apply, &server.output_mgr_apply);
    server.output_mgr_test.notify = handle_output_mgr_test;
    wl_signal_add(&server.output_mgr->events.test, &server.output_mgr_test);

    server.power_mgr = wlr_output_power_manager_v1_create(server.wl_display);
    server.power_set_mode.notify = handle_power_set_mode;
    wl_signal_add(&server.power_mgr->events.set_mode, &server.power_set_mode);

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
    server.tiled_tree = wlr_scene_tree_create(&server.scene->tree);
    server.float_tree = wlr_scene_tree_create(&server.scene->tree);
    server.layer_top = wlr_scene_tree_create(&server.scene->tree);
    server.fullscreen_tree = wlr_scene_tree_create(&server.scene->tree);
    server.popup_tree = wlr_scene_tree_create(&server.scene->tree);
    server.layer_overlay = wlr_scene_tree_create(&server.scene->tree);
    server.lock_tree = wlr_scene_tree_create(&server.scene->tree);
    wlr_scene_node_set_enabled(&server.lock_tree->node, false);

    reload_wallpaper(&server);

    wl_list_init(&server.lock_surfaces);
    server.lock_mgr = wlr_session_lock_manager_v1_create(server.wl_display);
    server.new_lock.notify = server_new_lock;
    wl_signal_add(&server.lock_mgr->events.new_lock, &server.new_lock);

    wl_list_init(&server.views);
    wl_list_init(&server.mru_views);
    server.xdg_shell = wlr_xdg_shell_create(server.wl_display, 6);
    server.new_xdg_toplevel.notify = server_new_xdg_toplevel;
    wl_signal_add(&server.xdg_shell->events.new_toplevel, &server.new_xdg_toplevel);
    server.new_xdg_popup.notify = server_new_xdg_popup;
    wl_signal_add(&server.xdg_shell->events.new_popup, &server.new_xdg_popup);

    server.xdg_deco = wlr_xdg_decoration_manager_v1_create(server.wl_display);
    server.new_xdg_deco.notify = server_new_xdg_deco;
    wl_signal_add(&server.xdg_deco->events.new_toplevel_decoration, &server.new_xdg_deco);
    struct wlr_xdg_toplevel_icon_manager_v1 *icon_mgr = wlr_xdg_toplevel_icon_manager_v1_create(server.wl_display, 1);
    if (icon_mgr) {
        int icon_sizes[] = {16, 22, 24, 32, 48};
        wlr_xdg_toplevel_icon_manager_v1_set_sizes(icon_mgr, icon_sizes, 5);
        server.xdg_set_icon.notify = handle_xdg_set_icon;
        wl_signal_add(&icon_mgr->events.set_icon, &server.xdg_set_icon);
    }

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
    wl_list_init(&server.pointer_devs);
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
    char pidbuf[32];
    snprintf(pidbuf, sizeof(pidbuf), "%ld", (long)getpid());
    setenv("CRUORWM_PID", pidbuf, 1);
    wlr_log(WLR_INFO, "cruorwm %s listening on WAYLAND_DISPLAY=%s", CRUOR_VERSION, socket);
    if (startup_cmd) spawn_cmd(&server, startup_cmd);
    for (int i = 0; i < server.config.n_exec_once; i++) {
        spawn_cmd(&server, server.config.exec_once[i]);
    }

    wl_display_run(server.wl_display);

    server.shutting_down = true;
    deactivate_constraint(&server);
    clear_lock_state(&server);
    if (server.active_im) {
        wl_list_remove(&server.im_commit.link);
        wl_list_remove(&server.im_destroy.link);
        server.active_im = NULL;
    }

    wl_display_destroy_clients(server.wl_display);
    for (int i = 0; i < MAX_IPC_CLIENTS; i++) drop_ipc_client(&server, i);
    if (server.ipc_listen_src) wl_event_source_remove(server.ipc_listen_src);
    if (server.ipc_fd >= 0) {
        close(server.ipc_fd);
        if (server.ipc_path[0]) unlink(server.ipc_path);
    }
    if (server.sig_hup) wl_event_source_remove(server.sig_hup);
    if (server.sig_term) wl_event_source_remove(server.sig_term);

#ifdef HAVE_XWAYLAND
    if (server.xwayland) {
        wl_list_remove(&server.xwayland_ready.link);
        wl_list_remove(&server.new_xwayland_surface.link);
        wlr_xwayland_destroy(server.xwayland);
        server.xwayland = NULL;
    }
#endif

    wl_list_remove(&server.new_output.link);
    wl_list_remove(&server.new_input.link);
    wl_list_remove(&server.new_xdg_toplevel.link);
    wl_list_remove(&server.new_xdg_popup.link);
    wl_list_remove(&server.new_xdg_deco.link);
    if (server.xdg_set_icon.link.next) wl_list_remove(&server.xdg_set_icon.link);
    wl_list_remove(&server.new_layer_surface.link);
    wl_list_remove(&server.new_lock.link);
    struct cruor_idle_inhibitor *inh, *inh_tmp;
    wl_list_for_each_safe(inh, inh_tmp, &server.idle_inhibitors, link) {
        wl_list_remove(&inh->destroy.link);
        wl_list_remove(&inh->link);
        free(inh);
    }
    wl_list_remove(&server.new_idle_inhibitor.link);
    wl_list_remove(&server.new_ptr_constraint.link);
    wl_list_remove(&server.output_mgr_apply.link);
    wl_list_remove(&server.output_mgr_test.link);
    wl_list_remove(&server.power_set_mode.link);
    wl_list_remove(&server.xdg_activation_req.link);
    wl_list_remove(&server.cursor_shape_req.link);
    wl_list_remove(&server.ext_ws_commit.link);
    wl_list_remove(&server.new_ti.link);
    wl_list_remove(&server.new_im.link);
    wl_list_remove(&server.new_vptr.link);
    wl_list_remove(&server.new_vkb.link);
    wl_list_remove(&server.cursor_motion.link);
    wl_list_remove(&server.cursor_motion_absolute.link);
    wl_list_remove(&server.cursor_button.link);
    wl_list_remove(&server.cursor_axis.link);
    wl_list_remove(&server.cursor_frame.link);
    wl_list_remove(&server.request_cursor.link);
    wl_list_remove(&server.pointer_focus_change.link);
    wl_list_remove(&server.request_set_selection.link);
    wl_list_remove(&server.request_set_primary_selection.link);

    struct cruor_pointer_dev *pd, *pd_tmp;
    wl_list_for_each_safe(pd, pd_tmp, &server.pointer_devs, link) {
        wl_list_remove(&pd->destroy.link);
        wl_list_remove(&pd->link);
        free(pd);
    }

    struct cruor_output *out, *out_tmp;
    wl_list_for_each_safe(out, out_tmp, &server.outputs, link) {
        wl_list_remove(&out->frame.link);
        wl_list_remove(&out->request_state.link);
        wl_list_remove(&out->destroy.link);
        wl_list_remove(&out->link);
        if (server.active_out == out) server.active_out = NULL;
        for (int i = 0; i < NUM_WORKSPACES; i++) {
            if (out->ws_handles[i]) wlr_ext_workspace_handle_v1_destroy(out->ws_handles[i]);
            out->ws_handles[i] = NULL;
            out->ws_trees[i] = NULL;
        }
        if (out->ws_group) wlr_ext_workspace_group_handle_v1_destroy(out->ws_group);
        if (out->wall_buf) { wlr_buffer_drop(out->wall_buf); out->wall_buf = NULL; }
        free(out);
    }
    if (server.wallpaper_buf) {
        wlr_buffer_drop(server.wallpaper_buf);
        server.wallpaper_buf = NULL;
    }
    wlr_scene_node_destroy(&server.scene->tree.node);
    if (server.tb_font) pango_font_description_free(server.tb_font);
    wlr_xcursor_manager_destroy(server.cursor_mgr);
    wlr_cursor_destroy(server.cursor);
    wlr_allocator_destroy(server.allocator);
    wlr_renderer_destroy(server.renderer);
    wlr_backend_destroy(server.backend);
    wl_display_destroy(server.wl_display);
    return 0;
}
