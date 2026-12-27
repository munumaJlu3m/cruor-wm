#define _GNU_SOURCE

#include "theme.h"
#include "config.h"

#include <assert.h>
#include <cairo/cairo.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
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
    LAYOUT_SCROLLING,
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
    struct wlr_scene_tree *ws_trees[NUM_WORKSPACES];
    struct wlr_box usable_area;

    int current_ws;
    int overview_prev_ws;
    bool overview_active;
    enum ws_layout ws_layouts[NUM_WORKSPACES];
    int scroll_offset[NUM_WORKSPACES];
    unsigned urgent_mask;

    struct wlr_ext_workspace_group_handle_v1 *ws_group;
    struct wlr_ext_workspace_handle_v1 *ws_handles[NUM_WORKSPACES];

    struct wlr_buffer *wall_buf;
    int wall_w, wall_h;
    char wall_path[256];
    char wall_mode[16];
    struct timespec wall_mtime;
    off_t wall_size;
    ino_t wall_ino;

    struct wl_listener frame;
    struct wl_listener request_state;
    struct wl_listener destroy;
};

struct cruor_view {
    struct wl_list link;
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
    struct wlr_scene_rect *border[4];
    struct node_tag tag;

    struct wlr_foreign_toplevel_handle_v1 *foreign;
    struct wl_listener ft_activate;
    struct wl_listener ft_fullscreen;
    struct wl_listener ft_close;

    struct cruor_view *swallowed_parent;
    struct cruor_view *swallowed_by;

    int workspace;
    bool mapped;
    bool floating;
    bool fullscreen;
    bool sticky;
    bool scratchpad;
    char scratch_name[32];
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
    struct wl_listener set_app_id;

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
    bool focused;
    struct wl_listener commit;
    struct wl_listener destroy;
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
    struct wlr_scene_tree *tiled_tree;
    struct wlr_scene_tree *float_tree;
    struct wlr_scene_tree *layer_top;
    struct wlr_scene_tree *layer_overlay;
    struct wlr_scene_tree *lock_tree;

    struct wlr_buffer *wallpaper_buf;
    int wallpaper_w, wallpaper_h;
    char wallpaper_path[256];
    char wallpaper_mode[16];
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

    struct wlr_xdg_toplevel_icon_manager_v1 *toplevel_icon_mgr;
    struct wlr_foreign_toplevel_manager_v1 *foreign_toplevel_mgr;

    struct wlr_ext_workspace_manager_v1 *ext_ws_mgr;
    struct wl_listener ext_ws_commit;

    struct wlr_text_input_manager_v3 *ti_mgr;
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
    bool lock_sent;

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
    struct cruor_view *focused_view;
    int active_output_idx;
    char active_scratch[32];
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

static void arrange_output_views(struct cruor_output *out);
static void arrange_all_outputs(struct cruor_server *server);
static void arrange_output(struct cruor_output *output);
static void focus_view(struct cruor_view *view);
static void broadcast_ipc(struct cruor_server *server);
static void send_ipc_line(int fd, const char *line);
static void update_output_manager_config(struct cruor_server *server);
static void sync_ext_workspaces(struct cruor_output *out);
static void deactivate_constraint(struct cruor_server *server);
static void maybe_activate_constraint(struct cruor_server *server);
static void update_ime_focus(struct cruor_server *server, struct wlr_surface *surface);
static void update_idle_inhibitors(struct cruor_server *server);
static struct cruor_view *find_view_by_surface(struct cruor_server *server, struct wlr_surface *surface);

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
    case LAYOUT_SCROLLING: return "scrolling";
    default: return "tile";
    }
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

static struct wlr_buffer *load_wallpaper_png(const char *path, int *out_w, int *out_h) {
    if (!path || !*path) return NULL;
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

static struct wlr_buffer *render_tiled_wallpaper(const char *path, int out_w, int out_h) {
    if (!path || !*path || out_w <= 0 || out_h <= 0 || out_w > 8192 || out_h > 8192) return NULL;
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
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, out_w, out_h);
    if (!surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        if (surf) cairo_surface_destroy(surf);
        cairo_surface_destroy(raw);
        return NULL;
    }
    cairo_t *cr = cairo_create(surf);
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
    wlr_buffer_init(&cb->base, &cairo_buf_impl, out_w, out_h);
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
    if (wpath && *wpath && full.width > 0 && full.height > 0) {
        if (strcmp(wmode, "tile") == 0) {
            struct stat sb = {0};
            struct timespec mt = {0};
            off_t fsz = 0;
            ino_t ino = 0;
            if (stat(wpath, &sb) == 0) {
                mt = sb.st_mtim;
                fsz = sb.st_size;
                ino = sb.st_ino;
            }
            if (strcmp(out->wall_path, wpath) != 0 || strcmp(out->wall_mode, "tile") != 0 ||
                out->wall_w != full.width || out->wall_h != full.height ||
                !same_stat(&out->wall_mtime, out->wall_size, out->wall_ino, &mt, fsz, ino)) {
                if (out->wall_buf) { wlr_buffer_drop(out->wall_buf); out->wall_buf = NULL; }
                snprintf(out->wall_path, sizeof(out->wall_path), "%s", wpath);
                snprintf(out->wall_mode, sizeof(out->wall_mode), "tile");
                out->wall_mtime = mt;
                out->wall_size = fsz;
                out->wall_ino = ino;
                out->wall_buf = render_tiled_wallpaper(wpath, full.width, full.height);
                out->wall_w = full.width;
                out->wall_h = full.height;
            }
            buf = out->wall_buf;
            bw = full.width;
            bh = full.height;
        } else if (strcmp(wpath, server->wallpaper_path) == 0 && server->wallpaper_buf) {
            buf = server->wallpaper_buf;
            bw = server->wallpaper_w;
            bh = server->wallpaper_h;
        } else {
            struct stat sb = {0};
            struct timespec mt = {0};
            off_t fsz = 0;
            ino_t ino = 0;
            if (stat(wpath, &sb) == 0) {
                mt = sb.st_mtim;
                fsz = sb.st_size;
                ino = sb.st_ino;
            }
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
        if (server->wallpaper_path[0]) {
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

static int output_index(struct cruor_server *server, struct cruor_output *target) {
    int idx = 0;
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        if (out == target) return idx;
        idx++;
    }
    return 0;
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
        wlr_surface_set_preferred_buffer_scale(surf, (int32_t)(out->wlr_output->scale + 0.5f));
    }
}

static bool view_visible_on_output(const struct cruor_view *v, const struct cruor_output *out) {
    if (!v || !out || !v->mapped || v->override_redirect) return false;
    if (v->swallowed_by != NULL) return false;
    if (v->output != out) return false;
    if (v->scratchpad) {
        return v->server->active_scratch[0] != '\0' &&
               strcmp(v->scratch_name, v->server->active_scratch) == 0;
    }
    if (out->overview_active) return true;
    if (v->sticky) return true;
    return v->workspace == out->current_ws;
}

static int count_tiled_on_output(struct cruor_output *out) {
    int n = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->views, link) {
        if (view_visible_on_output(v, out) && !v->floating && !v->fullscreen) {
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
    if (!server->config.swallow_enabled || child->override_redirect || child->scratchpad) return NULL;
    const char *capp = view_app_id(child);
    if (!csv_matches(server->config.swallow_apps, capp)) return NULL;
    pid_t pid = view_pid(child);
    for (int depth = 0; depth < 6 && pid > 1; depth++) {
        pid = parent_pid_of(pid);
        if (pid <= 1) break;
        struct cruor_view *cand;
        wl_list_for_each(cand, &server->views, link) {
            if (cand == child || !cand->mapped || cand->swallowed_by || cand->scratchpad) continue;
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
    child->workspace = parent->workspace;
    child->floating = parent->floating;
    if (parent->floating) {
        child->float_geom = parent->float_geom;
    }
    if (parent->tree) wlr_scene_node_set_enabled(&parent->tree->node, false);
    if (child->floating) {
        wlr_scene_node_reparent(&child->tree->node, child->server->float_tree);
    } else if (child->output) {
        wlr_scene_node_reparent(&child->tree->node, child->output->ws_trees[child->workspace]);
    }
}

static void unswallow_for_child(struct cruor_view *child) {
    struct cruor_view *parent = child->swallowed_parent;
    if (!parent) return;
    child->swallowed_parent = NULL;
    if (parent->swallowed_by == child) {
        parent->swallowed_by = NULL;
        if (parent->tree) wlr_scene_node_set_enabled(&parent->tree->node, true);
        if (parent->output) arrange_output_views(parent->output);
    }
}

static void update_view_borders(struct cruor_view *v) {
    if (!v || !v->tree || v->override_redirect) return;
    struct cruor_output *out = view_output(v);
    bool overview = (out && out->overview_active);
    bool single_tiled = (!overview && !v->floating && out && count_tiled_on_output(out) == 1);
    int bw = (!overview && (v->fullscreen || v->no_border || (v->server->config.smart_borders && single_tiled)))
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
    struct cruor_output *out = view_output(v);
    bool overview = (out && out->overview_active);
    bool single_tiled = (!overview && !v->floating && out && count_tiled_on_output(out) == 1);
    int bw = (!overview && (v->fullscreen || v->override_redirect || v->no_border ||
                            (v->server->config.smart_borders && single_tiled)))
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
                (v->floating || v->fullscreen || overview) ? WLR_EDGE_NONE
                    : (WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT));
            wlr_xdg_toplevel_set_fullscreen(v->xdg, !overview && v->fullscreen);
            if (v->xdg->base->initialized) {
                wlr_xdg_toplevel_set_size(v->xdg, cw, ch);
            }
        }
    } else {
#ifdef HAVE_XWAYLAND
        if (v->xwl) {
            wlr_xwayland_surface_set_fullscreen(v->xwl, !overview && v->fullscreen);
            wlr_xwayland_surface_configure(v->xwl, x + bw, y + bw, (uint16_t)cw, (uint16_t)ch);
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
    if (!v->mapped || v->override_redirect || !v->output) return;
    if (v->output->current_ws != v->workspace) {
        v->output->current_ws = v->workspace;
        sync_ext_workspaces(v->output);
        arrange_output_views(v->output);
    }
    focus_view(v);
}

static void foreign_handle_fullscreen(struct wl_listener *listener, void *data) {
    struct cruor_view *v = wl_container_of(listener, v, ft_fullscreen);
    struct wlr_foreign_toplevel_handle_v1_fullscreen_event *ev = data;
    v->fullscreen = ev->fullscreen;
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    broadcast_ipc(v->server);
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

static void spawn_cmd(struct cruor_server *server, const char *cmd) {
    (void)server;
    if (!cmd || !*cmd) return;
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
        if (xkb_state_mod_name_is_active(st, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0) {
            size_t len = strlen(out);
            if (len + 2 < cap) snprintf(out + len, cap - len, "+C");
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

    reload_wallpaper(server);
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        apply_wallpaper_to_output(out);
    }

    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        update_view_borders(v);
    }
    arrange_all_outputs(server);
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

static void sync_ext_workspaces(struct cruor_output *out) {
    if (!out || !out->server->ext_ws_mgr) return;
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        if (!out->ws_handles[i]) continue;
        wlr_ext_workspace_handle_v1_set_active(out->ws_handles[i], i == out->current_ws);
        wlr_ext_workspace_handle_v1_set_urgent(out->ws_handles[i], (out->urgent_mask & (1u << i)) != 0);
    }
}

static void broadcast_ipc(struct cruor_server *server) {
    struct cruor_output *out = active_output(server);
    int cur_ws = out ? out->current_ws : 0;
    unsigned urg = out ? out->urgent_mask : 0;
    enum ws_layout lay = out ? out->ws_layouts[cur_ws] : LAYOUT_TILE;
    unsigned occ = 0;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->mapped && !v->override_redirect && !v->scratchpad && v->output == out &&
            v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
            occ |= (1u << v->workspace);
        }
    }
    const char *mode = "TILE";
    const char *title = "";
    if (out && out->overview_active) {
        mode = "OVERVIEW";
    } else if (server->resize_mode) {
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
             cur_ws + 1, occ, urg, mode,
             server->theme.name, kb_short, layout_name(lay), sanitized);
    broadcast_ipc_raw(server, buf);
}

static struct cruor_view *mru_candidate(struct cruor_output *out, struct cruor_view *exclude) {
    if (!out) return NULL;
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->views, link) {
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
        if (wl_resource_get_client(ti->ti->resource) == sc && ti->ti->focused_surface != surface) {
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
    if (!out->overview_active && out->ws_layouts[out->current_ws] == LAYOUT_SCROLLING) {
        arrange_output_views(out);
    }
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
    if (view->output) {
        server->active_output_idx = output_index(server, view->output);
        if (view->workspace >= 0 && view->workspace < NUM_WORKSPACES) {
            view->output->urgent_mask &= ~(1u << view->workspace);
            sync_ext_workspaces(view->output);
        }
    }
    update_view_borders(prev);
    update_view_borders(view);
    view_set_activated(view, true);

    if (view->floating || view->override_redirect || view->scratchpad) {
        wlr_scene_node_raise_to_top(&view->tree->node);
    }

    maybe_activate_constraint(server);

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
    update_ime_focus(server, surface);
    broadcast_ipc(server);
}

static void sync_output_visibility(struct cruor_output *out) {
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        wlr_scene_node_set_enabled(&out->ws_trees[i]->node, out->overview_active || i == out->current_ws);
    }
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->views, link) {
        if (!v->mapped || v->override_redirect || v->output != out) continue;
        if (v->swallowed_by != NULL) {
            wlr_scene_node_set_enabled(&v->tree->node, false);
            continue;
        }
        if (v->floating || v->sticky || v->scratchpad) {
            wlr_scene_node_set_enabled(&v->tree->node, view_visible_on_output(v, out));
        } else {
            wlr_scene_node_set_enabled(&v->tree->node, true);
        }
    }
}

static void apply_window_rules(struct cruor_view *v) {
    if (v->rules_applied || v->override_redirect) return;
    v->rules_applied = true;
    struct cruor_output *out = view_output(v);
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
                if (!v->floating && out) wlr_scene_node_reparent(&v->tree->node, out->ws_trees[v->workspace]);
            }
            if (r->set_center && v->floating && out) {
                int w = v->float_geom.width > 120 ? v->float_geom.width : 720;
                int h = v->float_geom.height > 80 ? v->float_geom.height : 480;
                v->float_geom = (struct wlr_box){
                    out->usable_area.x + (out->usable_area.width - w) / 2,
                    out->usable_area.y + (out->usable_area.height - h) / 2,
                    w, h,
                };
            }
            if (v->floating) {
                wlr_scene_node_reparent(&v->tree->node, v->server->float_tree);
                if (out) wlr_scene_node_set_enabled(&v->tree->node, view_visible_on_output(v, out));
            }
        }
    }
}

static void switch_workspace_on_output(struct cruor_output *out, int ws) {
    if (!out || ws < 0 || ws >= NUM_WORKSPACES) return;
    if (out->overview_active) {
        out->overview_active = false;
    } else if (ws == out->current_ws) {
        return;
    }
    struct cruor_server *server = out->server;
    out->current_ws = ws;
    out->urgent_mask &= ~(1u << ws);
    sync_output_visibility(out);
    sync_ext_workspaces(out);

    server->active_output_idx = output_index(server, out);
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
    if (!v || v->override_redirect || v->scratchpad || !v->output || v->workspace == ws) return;

    struct cruor_output *out = v->output;
    v->workspace = ws;
    if (!v->floating && !v->sticky) {
        wlr_scene_node_reparent(&v->tree->node, out->ws_trees[ws]);
    } else {
        sync_output_visibility(out);
    }

    if (!out->overview_active) {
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
    } else {
        arrange_output_views(out);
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
    if (!v->floating && !v->sticky && !v->scratchpad) {
        wlr_scene_node_reparent(&v->tree->node, dst->ws_trees[dst->current_ws]);
    }
    if (v->foreign && dst->wlr_output) wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, dst->wlr_output);
    notify_view_scale(v);

    struct wlr_box db = {0};
    wlr_output_layout_get_box(server->output_layout, dst->wlr_output, &db);
    if (v->floating) {
        v->float_geom.x = dst->usable_area.x + (dst->usable_area.width - v->float_geom.width) / 2;
        v->float_geom.y = dst->usable_area.y + (dst->usable_area.height - v->float_geom.height) / 2;
    }
    wlr_cursor_warp(server->cursor, NULL, db.x + db.width * 0.5, db.y + db.height * 0.5);
    server->active_output_idx = output_index(server, dst);

    arrange_output_views(src);
    arrange_output_views(dst);
    update_idle_inhibitors(server);
    focus_view(v);
}

static void arrange_grid_list(struct cruor_view **items, int count, int ux, int uy, int uw, int uh, int gap) {
    if (count <= 0) return;
    int cols = 1;
    while (cols * cols < count) cols++;
    int rows = (count + cols - 1) / cols;
    int cell_w = (uw - gap * (cols - 1)) / cols;
    int cell_h = (uh - gap * (rows - 1)) / rows;
    for (int i = 0; i < count; i++) {
        int r = i / cols;
        int c = i % cols;
        int x = ux + c * (cell_w + gap);
        int y = uy + r * (cell_h + gap);
        int w = (c == cols - 1) ? (ux + uw - x) : cell_w;
        int h = (r == rows - 1) ? (uy + uh - y) : cell_h;
        view_configure_geom(items[i], x, y, w, h);
    }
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

    if (out->overview_active) {
        struct cruor_view *all[64];
        int n_all = 0;
        struct cruor_view *v;
        wl_list_for_each(v, &server->views, link) {
            if (!v->mapped || v->override_redirect || v->scratchpad || v->swallowed_by || v->output != out) continue;
            if (n_all < 64) all[n_all++] = v;
        }
        int gap = server->theme.gap > 0 ? server->theme.gap * 2 : 12;
        int ux = area.x + gap;
        int uy = area.y + gap;
        int uw = area.width - 2 * gap;
        int uh = area.height - 2 * gap;
        if (uw < 64) uw = 64;
        if (uh < 64) uh = 64;
        arrange_grid_list(all, n_all, ux, uy, uw, uh, gap);
        return;
    }

    struct cruor_view *tiled[64];
    int n_tiled = 0;
    int focused_tiled_idx = -1;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!view_visible_on_output(v, out)) continue;
        if (v->fullscreen) {
            view_configure_geom(v, ob.x, ob.y, ow, oh);
            wlr_scene_node_raise_to_top(&v->tree->node);
            continue;
        }
        if (v->floating) {
            view_configure_geom(v, v->float_geom.x, v->float_geom.y, v->float_geom.width, v->float_geom.height);
            continue;
        }
        if (n_tiled < 64) {
            if (v == server->focused_view) focused_tiled_idx = n_tiled;
            tiled[n_tiled++] = v;
        }
    }

    if (n_tiled == 0) return;

    int gap = (server->config.smart_gaps && n_tiled == 1) ? 0 : server->theme.gap;
    int ux = area.x + gap;
    int uy = area.y + gap;
    int uw = area.width - 2 * gap;
    int uh = area.height - 2 * gap;
    if (uw < 64) uw = 64;
    if (uh < 64) uh = 64;

    enum ws_layout lay = out->ws_layouts[out->current_ws];
    if (n_tiled == 1 || lay == LAYOUT_MONOCLE) {
        for (int i = 0; i < n_tiled; i++) {
            view_configure_geom(tiled[i], ux, uy, uw, uh);
            if (tiled[i] == server->focused_view) wlr_scene_node_raise_to_top(&tiled[i]->tree->node);
        }
        return;
    }

    if (lay == LAYOUT_SCROLLING) {
        int col_w = (int)((float)uw * server->master_ratio);
        if (col_w < 320) col_w = 320;
        if (col_w > uw) col_w = uw;
        int total_w = n_tiled * col_w + (n_tiled - 1) * gap;
        int max_off = total_w - uw;
        if (max_off < 0) max_off = 0;
        int off = out->scroll_offset[out->current_ws];
        if (focused_tiled_idx >= 0) {
            int left = focused_tiled_idx * (col_w + gap);
            int right = left + col_w;
            if (left < off) off = left;
            else if (right > off + uw) off = right - uw;
        }
        if (off < 0) off = 0;
        if (off > max_off) off = max_off;
        out->scroll_offset[out->current_ws] = off;
        for (int i = 0; i < n_tiled; i++) {
            struct cruor_view *tv = tiled[i];
            int x = ux + i * (col_w + gap) - off;
            int vis_x0 = x < area.x ? area.x : x;
            int vis_x1 = (x + col_w) > (area.x + area.width) ? (area.x + area.width) : (x + col_w);
            if (vis_x1 <= vis_x0) {
                wlr_scene_node_set_enabled(&tv->tree->node, false);
                continue;
            }
            wlr_scene_node_set_enabled(&tv->tree->node, true);
            view_configure_geom(tv, x, uy, col_w, uh);
            if (vis_x0 > x || vis_x1 < x + col_w) {
                int bw = tv->border[0]->node.enabled ? server->theme.border_width : 0;
                int clip_x = vis_x0 - (x + bw);
                if (clip_x < 0) clip_x = 0;
                int clip_r = vis_x1 - (x + bw);
                int clip_w = clip_r - clip_x;
                if (clip_w < 0) clip_w = 0;
                int clip_h = uh - 2 * bw;
                if (clip_h < 1) clip_h = 1;
                if (tv->content) {
                    struct wlr_box clip = {clip_x, 0, clip_w, clip_h};
                    wlr_scene_subsurface_tree_set_clip(&tv->content->node, &clip);
                }
                if (bw > 0) {
                    wlr_scene_node_set_position(&tv->border[0]->node, vis_x0 - x, 0);
                    wlr_scene_rect_set_size(tv->border[0], vis_x1 - vis_x0, bw);
                    wlr_scene_node_set_position(&tv->border[1]->node, vis_x0 - x, uh - bw);
                    wlr_scene_rect_set_size(tv->border[1], vis_x1 - vis_x0, bw);
                    wlr_scene_node_set_enabled(&tv->border[2]->node, vis_x0 == x);
                    wlr_scene_node_set_enabled(&tv->border[3]->node, vis_x1 == x + col_w);
                }
            }
        }
        return;
    }

    if (lay == LAYOUT_GRID) {
        arrange_grid_list(tiled, n_tiled, ux, uy, uw, uh, gap);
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

static void arrange_all_outputs(struct cruor_server *server) {
    struct cruor_output *out;
    wl_list_for_each(out, &server->outputs, link) {
        arrange_output_views(out);
    }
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
    v->floating = !v->floating;
    struct cruor_output *out = view_output(v);
    if (v->floating) {
        if (preserve_geom) {
            v->float_geom = v->geom;
        } else if (v->float_geom.width < 120 || v->float_geom.height < 80) {
            v->float_geom = (struct wlr_box){v->geom.x + 24, v->geom.y + 24,
                v->geom.width > 200 ? v->geom.width * 3 / 4 : 640,
                v->geom.height > 160 ? v->geom.height * 3 / 4 : 420};
        }
        wlr_scene_node_reparent(&v->tree->node, v->server->float_tree);
        wlr_scene_node_raise_to_top(&v->tree->node);
    } else if (!v->sticky && !v->scratchpad && out) {
        wlr_scene_node_reparent(&v->tree->node, out->ws_trees[v->workspace]);
    }
    if (out) arrange_output_views(out);
    broadcast_ipc(v->server);
}

static void toggle_overview(struct cruor_output *out, bool cancel) {
    if (!out) return;
    struct cruor_server *server = out->server;
    if (!out->overview_active) {
        out->overview_prev_ws = out->current_ws;
        out->overview_active = true;
        arrange_output_views(out);
        broadcast_ipc(server);
        return;
    }
    out->overview_active = false;
    if (cancel) {
        out->current_ws = out->overview_prev_ws;
    } else if (server->focused_view && server->focused_view->output == out && !server->focused_view->scratchpad) {
        out->current_ws = server->focused_view->workspace;
    }
    sync_ext_workspaces(out);
    arrange_output_views(out);
    if (server->focused_view && view_visible_on_output(server->focused_view, out)) {
        focus_view(server->focused_view);
    } else {
        struct cruor_view *m = mru_candidate(out, NULL);
        if (m) focus_view(m);
        else {
            wlr_seat_keyboard_clear_focus(server->seat);
            broadcast_ipc(server);
        }
    }
}

static void toggle_scratchpad(struct cruor_server *server, const char *raw_name) {
    const char *name = (raw_name && *raw_name) ? raw_name : "default";
    struct cruor_output *out = active_output(server);
    if (!out) return;

    struct cruor_view *scratch = NULL;
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->scratchpad && v->mapped && strcmp(v->scratch_name, name) == 0) {
            scratch = v;
            break;
        }
    }
    if (scratch) {
        bool showing_this = (strcmp(server->active_scratch, name) == 0);
        if (showing_this) {
            server->active_scratch[0] = '\0';
        } else {
            snprintf(server->active_scratch, sizeof(server->active_scratch), "%s", name);
            if (scratch->output != out) {
                if (scratch->foreign && scratch->output && scratch->output->wlr_output) {
                    wlr_foreign_toplevel_handle_v1_output_leave(scratch->foreign, scratch->output->wlr_output);
                }
                scratch->output = out;
                if (scratch->foreign && out->wlr_output) {
                    wlr_foreign_toplevel_handle_v1_output_enter(scratch->foreign, out->wlr_output);
                }
                notify_view_scale(scratch);
            }
        }
        sync_output_visibility(out);
        update_idle_inhibitors(server);
        if (!showing_this) {
            arrange_output_views(out);
            wlr_scene_node_raise_to_top(&scratch->tree->node);
            focus_view(scratch);
        } else if (server->focused_view == scratch) {
            server->focused_view = NULL;
            struct cruor_view *fb = mru_candidate(out, scratch);
            if (fb) focus_view(fb);
            else {
                wlr_seat_keyboard_clear_focus(server->seat);
                broadcast_ipc(server);
            }
        }
        return;
    }
    if (server->focused_view && !server->focused_view->override_redirect) {
        struct cruor_view *fv = server->focused_view;
        fv->scratchpad = true;
        snprintf(fv->scratch_name, sizeof(fv->scratch_name), "%s", name);
        fv->floating = true;
        fv->output = out;
        wlr_scene_node_reparent(&fv->tree->node, server->float_tree);
        int w = out->usable_area.width * 3 / 5;
        int h = out->usable_area.height * 3 / 5;
        fv->float_geom = (struct wlr_box){
            out->usable_area.x + (out->usable_area.width - w) / 2,
            out->usable_area.y + (out->usable_area.height - h) / 2,
            w, h,
        };
        server->active_scratch[0] = '\0';
        sync_output_visibility(out);
        update_idle_inhibitors(server);
        server->focused_view = NULL;
        arrange_output_views(out);
        struct cruor_view *fb = mru_candidate(out, fv);
        if (fb) focus_view(fb);
        else {
            wlr_seat_keyboard_clear_focus(server->seat);
            broadcast_ipc(server);
        }
    }
}

static void scroll_output(struct cruor_output *out, int dir) {
    if (!out || out->ws_layouts[out->current_ws] != LAYOUT_SCROLLING) {
        focus_next_on_output(out, dir);
        return;
    }
    focus_next_on_output(out, dir);
    arrange_output_views(out);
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
    case CRUOR_ACT_TOGGLE_FLOAT:
        toggle_view_floating(server->focused_view, false);
        return true;
    case CRUOR_ACT_FULLSCREEN:
        if (server->focused_view && out) {
            server->focused_view->fullscreen = !server->focused_view->fullscreen;
            arrange_output_views(out);
            broadcast_ipc(server);
        }
        return true;
    case CRUOR_ACT_FOCUS_NEXT:
        focus_next_on_output(out, 1);
        return true;
    case CRUOR_ACT_FOCUS_PREV:
        focus_next_on_output(out, -1);
        return true;
    case CRUOR_ACT_MASTER_PROMOTE:
        if (server->focused_view && !server->focused_view->floating && out) {
            wl_list_remove(&server->focused_view->link);
            wl_list_insert(&server->views, &server->focused_view->link);
            arrange_output_views(out);
        }
        return true;
    case CRUOR_ACT_MASTER_GROW:
        server->master_ratio += 0.05f;
        if (server->master_ratio > 0.85f) server->master_ratio = 0.85f;
        if (out) arrange_output_views(out);
        return true;
    case CRUOR_ACT_MASTER_SHRINK:
        server->master_ratio -= 0.05f;
        if (server->master_ratio < 0.25f) server->master_ratio = 0.25f;
        if (out) arrange_output_views(out);
        return true;
    case CRUOR_ACT_NMASTER_INC:
        if (server->nmaster < 4) server->nmaster++;
        if (out) arrange_output_views(out);
        return true;
    case CRUOR_ACT_NMASTER_DEC:
        if (server->nmaster > 1) server->nmaster--;
        if (out) arrange_output_views(out);
        return true;
    case CRUOR_ACT_LAYOUT_CYCLE:
        if (out) {
            out->ws_layouts[out->current_ws] = (enum ws_layout)((out->ws_layouts[out->current_ws] + 1) % LAYOUT_COUNT);
            arrange_output_views(out);
            broadcast_ipc(server);
        }
        return true;
    case CRUOR_ACT_SCROLL_LEFT:
        scroll_output(out, -1);
        return true;
    case CRUOR_ACT_SCROLL_RIGHT:
        scroll_output(out, 1);
        return true;
    case CRUOR_ACT_OVERVIEW:
        toggle_overview(out, false);
        return true;
    case CRUOR_ACT_SCRATCHPAD:
        toggle_scratchpad(server, b->cmd);
        return true;
    case CRUOR_ACT_STICKY:
        if (server->focused_view && !server->focused_view->override_redirect && out) {
            server->focused_view->sticky = !server->focused_view->sticky;
            if (server->focused_view->sticky) {
                wlr_scene_node_reparent(&server->focused_view->tree->node, server->float_tree);
            } else if (!server->focused_view->floating) {
                wlr_scene_node_reparent(&server->focused_view->tree->node, out->ws_trees[server->focused_view->workspace]);
            }
            broadcast_ipc(server);
        }
        return true;
    case CRUOR_ACT_RESIZE_MODE:
        server->resize_mode = !server->resize_mode;
        broadcast_ipc(server);
        return true;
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
    } else if (dw != 0 && v->output) {
        server->master_ratio += (dw > 0) ? 0.03f : -0.03f;
        if (server->master_ratio < 0.25f) server->master_ratio = 0.25f;
        if (server->master_ratio > 0.85f) server->master_ratio = 0.85f;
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
        struct cruor_output *out = active_output(server);
        if (out && out->overview_active) {
            for (int i = 0; i < nsyms; i++) {
                xkb_keysym_t s = xkb_keysym_to_lower(syms[i]);
                if (s == XKB_KEY_Escape) { toggle_overview(out, true); handled = true; break; }
                else if (s == XKB_KEY_Return || s == XKB_KEY_space) { toggle_overview(out, false); handled = true; break; }
                else if (s == XKB_KEY_j || s == XKB_KEY_l || s == XKB_KEY_Tab) { focus_next_on_output(out, 1); handled = true; break; }
                else if (s == XKB_KEY_k || s == XKB_KEY_h) { focus_next_on_output(out, -1); handled = true; break; }
            }
        }
        if (!handled && server->resize_mode) {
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

static void handle_new_vptr(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_vptr);
    struct wlr_virtual_pointer_v1_new_pointer_event *ev = data;
    struct wlr_input_device *dev = &ev->new_pointer->pointer.base;
    wlr_cursor_attach_input_device(server->cursor, dev);
    if (ev->suggested_output) wlr_cursor_map_input_to_output(server->cursor, dev, ev->suggested_output);
}

static void handle_new_vkb(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_vkb);
    struct wlr_virtual_keyboard_v1 *vkb = data;
    server_new_keyboard(server, &vkb->keyboard.base);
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
    double dx = ev->delta_x;
    double dy = ev->delta_y;
    if (server->active_constraint && !server->locked && server->focused_view) {
        if (server->active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
            process_cursor_motion(server, ev->time_msec);
            return;
        }
        if (server->active_constraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED) {
            struct cruor_view *fv = server->focused_view;
            int bw = fv->fullscreen || fv->no_border ? 0 : server->theme.border_width;
            double sx1 = server->cursor->x - (fv->geom.x + bw);
            double sy1 = server->cursor->y - (fv->geom.y + bw);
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
    wlr_cursor_warp_absolute(server->cursor, &ev->pointer->base, ev->x, ev->y);
    process_cursor_motion(server, ev->time_msec);
}

static void begin_interactive(struct cruor_view *v, enum cursor_mode mode, uint32_t edges) {
    if (!v || v->fullscreen || v->override_redirect || v->server->locked) return;
    struct cruor_server *server = v->server;
    if (v->output && v->output->overview_active) return;
    if (!v->floating) {
        toggle_view_floating(v, true);
    }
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
        if (view->output && view->output->overview_active && ev->button == 272) {
            toggle_overview(view->output, false);
            return;
        }
        struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
        uint32_t mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;
        if (cruor_config_main_mod_active(&server->config, mods)) {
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
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (view_surface(v) == surface) return v;
    }
    return NULL;
}

static void handle_xdg_activation_req(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, xdg_activation_req);
    struct wlr_xdg_activation_v1_request_activate_event *ev = data;
    if (server->locked) return;
    struct cruor_view *v = find_view_by_surface(server, ev->surface);
    if (!v || !v->mapped || v->override_redirect || !v->output) return;
    if (v->workspace != v->output->current_ws && !v->sticky && !v->scratchpad) {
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

static void notify_output_view_scales(struct cruor_output *out) {
    struct cruor_view *v;
    wl_list_for_each(v, &out->server->views, link) {
        if (v->output == out) notify_view_scale(v);
    }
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
        wl_list_for_each(out, &server->outputs, link) {
            arrange_output(out);
            notify_output_view_scales(out);
        }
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
    struct cruor_server *server = out->server;
    struct wlr_scene_output *so = wlr_scene_get_scene_output(server->scene, out->wlr_output);
    if (!so) return;

    bool want_tearing = false;
    if (server->tearing_mgr && !server->locked && !out->overview_active) {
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
            wlr_output_commit_state(out->wlr_output, &state);
        } else {
            wlr_scene_output_commit(so, NULL);
        }
        wlr_output_state_finish(&state);
    } else {
        wlr_scene_output_commit(so, NULL);
    }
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

    struct cruor_output *fallback = wl_list_empty(&server->outputs) ? NULL : active_output(server);
    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (v->output == out) {
            if (v->foreign && out->wlr_output) {
                wlr_foreign_toplevel_handle_v1_output_leave(v->foreign, out->wlr_output);
            }
            v->output = fallback;
            if (fallback) {
                if (!v->floating && !v->sticky && !v->scratchpad) {
                    wlr_scene_node_reparent(&v->tree->node, fallback->ws_trees[v->workspace]);
                    wlr_scene_node_set_enabled(&v->tree->node, v->workspace == fallback->current_ws);
                }
                if (v->foreign && fallback->wlr_output) {
                    wlr_foreign_toplevel_handle_v1_output_enter(v->foreign, fallback->wlr_output);
                }
                notify_view_scale(v);
            } else {
                if (!v->floating && !v->sticky && !v->scratchpad && v->tree) {
                    wlr_scene_node_reparent(&v->tree->node, server->float_tree);
                    wlr_scene_node_set_enabled(&v->tree->node, false);
                }
            }
        }
    }
    for (int i = 0; i < NUM_WORKSPACES; i++) {
        if (out->ws_handles[i]) wlr_ext_workspace_handle_v1_destroy(out->ws_handles[i]);
        if (out->ws_trees[i]) wlr_scene_node_destroy(&out->ws_trees[i]->node);
    }
    if (out->ws_group) wlr_ext_workspace_group_handle_v1_destroy(out->ws_group);
    if (out->wall_buf) wlr_buffer_drop(out->wall_buf);
    if (out->bg_buf) wlr_scene_node_destroy(&out->bg_buf->node);
    if (out->bg_rect) wlr_scene_node_destroy(&out->bg_rect->node);
    free(out);
    if (fallback) arrange_output_views(fallback);
    if (server->output_mgr) update_output_manager_config(server);
    update_idle_inhibitors(server);
    maybe_send_locked(server);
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

    for (int i = 0; i < NUM_WORKSPACES; i++) {
        out->ws_trees[i] = wlr_scene_tree_create(server->tiled_tree);
        wlr_scene_node_set_enabled(&out->ws_trees[i]->node, i == 0);
    }

    if (server->ext_ws_mgr) {
        out->ws_group = wlr_ext_workspace_group_handle_v1_create(
            server->ext_ws_mgr, EXT_WORKSPACE_GROUP_HANDLE_V1_GROUP_CAPABILITIES_CREATE_WORKSPACE);
        wlr_ext_workspace_group_handle_v1_output_enter(out->ws_group, wlr_out);
        for (int i = 0; i < NUM_WORKSPACES; i++) {
            char name[8], id[80];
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
    out->usable_area = (struct wlr_box){0, 0, ow, oh};

    struct cruor_view *v;
    wl_list_for_each(v, &server->views, link) {
        if (!v->output) {
            v->output = out;
            if (!v->floating && !v->sticky && !v->scratchpad && v->workspace >= 0 && v->workspace < NUM_WORKSPACES) {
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
    update_idle_inhibitors(server);
    update_output_manager_config(server);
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

static void lock_surface_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_lock_surface *ls = wl_container_of(listener, ls, destroy);
    wl_list_remove(&ls->commit.link);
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

    ls->commit.notify = lock_surface_commit;
    wl_signal_add(&lock_surf->surface->events.commit, &ls->commit);
    ls->destroy.notify = lock_surface_destroy;
    wl_signal_add(&lock_surf->events.destroy, &ls->destroy);
    wl_list_insert(&server->lock_surfaces, &ls->link);
}

static void clear_lock_state(struct cruor_server *server) {
    server->locked = false;
    server->lock_sent = false;
    wlr_scene_node_set_enabled(&server->lock_tree->node, false);
    if (server->cur_lock) {
        wl_list_remove(&server->lock_new_surface.link);
        wl_list_remove(&server->lock_unlock.link);
        wl_list_remove(&server->lock_destroy.link);
        server->cur_lock = NULL;
    }
    struct cruor_output *out = active_output(server);
    struct cruor_view *fv = mru_candidate(out, NULL);
    if (fv) focus_view(fv);
    else {
        wlr_seat_keyboard_clear_focus(server->seat);
        update_ime_focus(server, NULL);
    }
    update_idle_inhibitors(server);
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
    server->lock_sent = false;
    deactivate_constraint(server);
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
    update_idle_inhibitors(server);
    maybe_send_locked(server);
}

static struct cruor_view *create_view(struct cruor_server *server, struct cruor_output *out) {
    struct cruor_view *v = calloc(1, sizeof(*v));
    v->server = server;
    v->output = out;
    v->workspace = out ? out->current_ws : 0;
    struct wlr_scene_tree *parent = (out && out->ws_trees[v->workspace]) ? out->ws_trees[v->workspace] : server->float_tree;
    v->tree = wlr_scene_tree_create(parent);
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
    struct cruor_output *out = v->output;
    bool was_focused = (v == server->focused_view);
    bool was_mapped = v->mapped;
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
    if (v->tree) wlr_scene_node_destroy(&v->tree->node);
    free(v);
    if (was_mapped || was_focused) {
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
    apply_window_rules(v);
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
        wlr_xdg_toplevel_set_size(v->xdg, 0, 0);
        notify_view_scale(v);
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
    if (v->xdg->base->initialized) {
        wlr_xdg_surface_schedule_configure(v->xdg->base);
    }
}

static void xdg_toplevel_req_fs(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_fullscreen);
    v->fullscreen = v->xdg->requested.fullscreen;
    if (v->output) arrange_output_views(v->output);
}

static void view_handle_set_meta(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_title);
    view_sync_foreign(v);
    if (v == v->server->focused_view) broadcast_ipc(v->server);
}

static void view_handle_set_app_id(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, set_app_id);
    view_sync_foreign(v);
}

static void server_new_xdg_toplevel(struct wl_listener *listener, void *data) {
    struct cruor_server *server = wl_container_of(listener, server, new_xdg_toplevel);
    struct wlr_xdg_toplevel *xdg = data;

    struct cruor_view *v = create_view(server, active_output(server));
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
    v->set_title.notify = view_handle_set_meta;
    wl_signal_add(&xdg->events.set_title, &v->set_title);
    v->set_app_id.notify = view_handle_set_app_id;
    wl_signal_add(&xdg->events.set_app_id, &v->set_app_id);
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
            focus_next_on_output(active_output(l->server), 1);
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
    if (!v->output) v->output = active_output(v->server);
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
    struct cruor_view *swp = find_swallow_parent(v);
    if (swp) swallow_view(swp, v);
    create_foreign_toplevel(v);
    if (v->output) arrange_output_views(v->output);
    update_idle_inhibitors(v->server);
    focus_view(v);
}

static void xwl_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, unmap);
    v->mapped = false;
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
    destroy_foreign_toplevel(v);
    unswallow_for_child(v);
    if (v == v->server->grabbed_view) reset_cursor_mode(v->server);
    if (v == v->server->focused_view) {
        v->server->focused_view = NULL;
        deactivate_constraint(v->server);
        struct cruor_view *fb = mru_candidate(v->output, v);
        if (fb) focus_view(fb);
        else {
            wlr_seat_keyboard_clear_focus(v->server->seat);
            update_ime_focus(v->server, NULL);
        }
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

static void xwl_req_fs(struct wl_listener *listener, void *data) {
    (void)data;
    struct cruor_view *v = wl_container_of(listener, v, request_fullscreen);
    v->fullscreen = v->xwl->fullscreen;
    if (v->output) arrange_output_views(v->output);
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

    struct cruor_view *v = create_view(server, active_output(server));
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
    v->set_title.notify = view_handle_set_meta;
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
        if (pos >= sizeof(buf) - 180) break;
        int w = 0, h = 0;
        wlr_output_effective_resolution(out->wlr_output, &w, &h);
        if (!first && pos < sizeof(buf) - 3) buf[pos++] = ',';
        first = false;
        int written = snprintf(buf + pos, sizeof(buf) - pos,
            "{\"name\":\"%s\",\"width\":%d,\"height\":%d,\"scale\":%.2f,\"ws\":%d,\"layout\":\"%s\"}",
            out->wlr_output->name, w, h, out->wlr_output->scale,
            out->current_ws + 1, layout_name(out->ws_layouts[out->current_ws]));
        if (written < 0) break;
        if ((size_t)written >= sizeof(buf) - pos - 2) {
            pos = sizeof(buf) - 3;
            break;
        }
        pos += (size_t)written;
    }
    if (pos >= sizeof(buf) - 2) pos = sizeof(buf) - 3;
    buf[pos++] = ']';
    buf[pos++] = '\n';
    buf[pos] = '\0';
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
        const char *oname = (v->output && v->output->wlr_output) ? v->output->wlr_output->name : "";
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "{\"output\":\"%s\",\"ws\":%d,\"floating\":%s,\"fullscreen\":%s,\"scratch\":\"%s\",\"title\":\"%s\"}",
            oname, v->workspace + 1, v->floating ? "true" : "false",
            v->fullscreen ? "true" : "false", v->scratchpad ? v->scratch_name : "", tclean);
        if (pos >= sizeof(buf) - 180) break;
    }
    snprintf(buf + pos, sizeof(buf) - pos, "]\n");
    send_ipc_line(cfd, buf);
}

static void handle_ipc_cmd(struct cruor_server *server, int cfd, const char *line) {
    struct cruor_output *out = active_output(server);
    if (strncmp(line, "ws ", 3) == 0) {
        int n = atoi(line + 3);
        if (n >= 1 && n <= NUM_WORKSPACES) switch_workspace_on_output(out, n - 1);
    } else if (strncmp(line, "spawn ", 6) == 0) {
        spawn_cmd(server, line + 6);
    } else if (strcmp(line, "reload") == 0) {
        reload_theme(server);
    } else if (strncmp(line, "wallpaper ", 10) == 0) {
        char argbuf[512];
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
            } else {
                server->theme.wallpaper[0] = '\0';
            }
            reload_wallpaper(server);
        } else {
            char wpath[256] = {0}, wmode[16] = "fill", wout[64] = {0};
            if (*p1 == '"') {
                p1++;
                char *q = strchr(p1, '"');
                if (q) {
                    *q = '\0';
                    snprintf(wpath, sizeof(wpath), "%.255s", p1);
                    p1 = q + 1;
                    while (*p1 == ' ') p1++;
                }
            } else {
                char *sp = strchr(p1, ' ');
                if (sp) {
                    *sp = '\0';
                    snprintf(wpath, sizeof(wpath), "%.255s", p1);
                    p1 = sp + 1;
                    while (*p1 == ' ') p1++;
                } else {
                    snprintf(wpath, sizeof(wpath), "%.255s", p1);
                    p1 = "";
                }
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
            if (wout[0]) {
                int idx = -1;
                for (int i = 0; i < server->theme.n_wall_outputs; i++) {
                    if (strcmp(server->theme.wall_outputs[i].output, wout) == 0) { idx = i; break; }
                }
                if (idx < 0 && server->theme.n_wall_outputs < CRUOR_MAX_WALL_OUT) idx = server->theme.n_wall_outputs++;
                if (idx >= 0) {
                    snprintf(server->theme.wall_outputs[idx].output, sizeof(server->theme.wall_outputs[idx].output), "%s", wout);
                    snprintf(server->theme.wall_outputs[idx].path, sizeof(server->theme.wall_outputs[idx].path), "%s", wpath);
                    snprintf(server->theme.wall_outputs[idx].mode, sizeof(server->theme.wall_outputs[idx].mode), "%s", wmode);
                }
            } else {
                snprintf(server->theme.wallpaper, sizeof(server->theme.wallpaper), "%s", wpath);
                snprintf(server->theme.wallpaper_mode, sizeof(server->theme.wallpaper_mode), "%s", wmode);
            }
            reload_wallpaper(server);
        }
    } else if (strcmp(line, "toggle_float") == 0) {
        toggle_view_floating(server->focused_view, false);
    } else if (strcmp(line, "overview") == 0) {
        toggle_overview(out, false);
    } else if (strcmp(line, "move_output") == 0) {
        move_focused_to_next_output(server);
    } else if (strncmp(line, "scroll ", 7) == 0) {
        scroll_output(out, strcmp(line + 7, "left") == 0 ? -1 : 1);
    } else if (strncmp(line, "scratchpad", 10) == 0) {
        const char *name = (line[10] == ' ') ? line + 11 : "default";
        toggle_scratchpad(server, name);
    } else if (strncmp(line, "focus ", 6) == 0) {
        focus_next_on_output(out, strcmp(line + 6, "prev") == 0 ? -1 : 1);
    } else if (strncmp(line, "layout ", 7) == 0) {
        if (!out) return;
        const char *arg = line + 7;
        if (strcmp(arg, "cycle") == 0) {
            out->ws_layouts[out->current_ws] = (enum ws_layout)((out->ws_layouts[out->current_ws] + 1) % LAYOUT_COUNT);
        } else if (strcmp(arg, "monocle") == 0) out->ws_layouts[out->current_ws] = LAYOUT_MONOCLE;
        else if (strcmp(arg, "grid") == 0) out->ws_layouts[out->current_ws] = LAYOUT_GRID;
        else if (strcmp(arg, "center") == 0) out->ws_layouts[out->current_ws] = LAYOUT_CENTER;
        else if (strcmp(arg, "scrolling") == 0) out->ws_layouts[out->current_ws] = LAYOUT_SCROLLING;
        else out->ws_layouts[out->current_ws] = LAYOUT_TILE;
        arrange_output_views(out);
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
        char buf[320];
        snprintf(buf, sizeof(buf),
            "{\"output\":\"%s\",\"ws\":%d,\"layout\":\"%s\",\"kb\":\"%s\",\"theme\":\"%s\",\"overview\":%s,\"resize_mode\":%s}\n",
            (out && out->wlr_output) ? out->wlr_output->name : "",
            out ? out->current_ws + 1 : 1,
            layout_name(out ? out->ws_layouts[out->current_ws] : LAYOUT_TILE),
            kb_short, server->theme.name,
            (out && out->overview_active) ? "true" : "false",
            server->resize_mode ? "true" : "false");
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
    server.constraint_destroy.notify = constraint_handle_destroy;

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

    server.toplevel_icon_mgr = wlr_xdg_toplevel_icon_manager_v1_create(server.wl_display, 1);
    if (server.toplevel_icon_mgr) {
        int sizes[4] = {16, 24, 32, 48};
        wlr_xdg_toplevel_icon_manager_v1_set_sizes(server.toplevel_icon_mgr, sizes, 4);
    }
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
    server.layer_overlay = wlr_scene_tree_create(&server.scene->tree);
    server.lock_tree = wlr_scene_tree_create(&server.scene->tree);
    wlr_scene_node_set_enabled(&server.lock_tree->node, false);

    reload_wallpaper(&server);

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
    wlr_log(WLR_INFO, "cruorwm 0.6.6 listening on WAYLAND_DISPLAY=%s", socket);
    if (startup_cmd) spawn_cmd(&server, startup_cmd);
    for (int i = 0; i < server.config.n_exec_once; i++) {
        spawn_cmd(&server, server.config.exec_once[i]);
    }

    wl_display_run(server.wl_display);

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
        unlink(server.ipc_path);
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

    struct cruor_output *out, *out_tmp;
    wl_list_for_each_safe(out, out_tmp, &server.outputs, link) {
        if (out->wall_buf) { wlr_buffer_drop(out->wall_buf); out->wall_buf = NULL; }
        out->bg_buf = NULL;
        out->bg_rect = NULL;
        for (int i = 0; i < NUM_WORKSPACES; i++) out->ws_trees[i] = NULL;
    }
    if (server.wallpaper_buf) {
        wlr_buffer_drop(server.wallpaper_buf);
        server.wallpaper_buf = NULL;
    }
    wlr_scene_node_destroy(&server.scene->tree.node);
    wlr_xcursor_manager_destroy(server.cursor_mgr);
    wlr_cursor_destroy(server.cursor);
    wlr_allocator_destroy(server.allocator);
    wlr_renderer_destroy(server.renderer);
    wlr_backend_destroy(server.backend);
    wl_display_destroy(server.wl_display);
    return 0;
}
