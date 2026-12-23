#define _POSIX_C_SOURCE 200809L

#include "theme.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <cairo/cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#define NUM_WS 6
#define MAX_HITBOX 12

enum hitbox_action {
    ACT_NONE = 0,
    ACT_APPS,
    ACT_WS,
};

struct hitbox {
    int x0, y0, x1, y1;
    enum hitbox_action act;
    int param;
};

struct bar_state {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct zwlr_layer_shell_v1 *layer_shell;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;

    int width, height;
    int applied_pos;
    int applied_size;
    bool configured;
    bool need_redraw;

    int cur_ws;
    unsigned occ_mask;
    char title[160];

    unsigned long long prev_cpu_total;
    unsigned long long prev_cpu_idle;
    int cpu_pct;

    struct cruor_theme theme;
    struct hitbox boxes[MAX_HITBOX];
    int n_boxes;
    double px, py;

    int ipc_fd;
    char ipc_buf[512];
    size_t ipc_len;
};

static volatile sig_atomic_t g_reload = 0;

static void on_sigusr1(int sig) {
    (void)sig;
    g_reload = 1;
}

static int create_shm_file(size_t size) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) dir = "/tmp";
    char tmpl[256];
    snprintf(tmpl, sizeof(tmpl), "%s/cruorbar-shm-XXXXXX", dir);
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    unlink(tmpl);
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void ipc_connect(struct bar_state *st) {
    if (st->ipc_fd >= 0) return;
    const char *sock = getenv("CRUORWM_SOCK");
    char fallback[256];
    if (!sock || !*sock) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!rt || !*rt) rt = "/tmp";
        snprintf(fallback, sizeof(fallback), "%s/cruorwm.sock", rt);
        sock = fallback;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        fcntl(fd, F_SETFL, O_NONBLOCK);
        st->ipc_fd = fd;
    } else {
        close(fd);
    }
}

static void ipc_send(struct bar_state *st, const char *msg) {
    if (st->ipc_fd < 0) ipc_connect(st);
    if (st->ipc_fd < 0) return;
    size_t len = strlen(msg);
    if (send(st->ipc_fd, msg, len, MSG_NOSIGNAL) < 0) {
        close(st->ipc_fd);
        st->ipc_fd = -1;
    }
}

static void spawn_bg(const char *cmd) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
        _exit(127);
    }
}

static void read_mem_str(char *out, size_t cap) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) { snprintf(out, cap, "?/?M"); return; }
    long total = 0, avail = 0;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemTotal: %ld kB", &total) == 1) continue;
        if (sscanf(line, "MemAvailable: %ld kB", &avail) == 1) break;
    }
    fclose(f);
    long total_mb = total / 1024;
    long used_mb = (total - avail) / 1024;
    if (used_mb < 0) used_mb = 0;
    snprintf(out, cap, "%ld/%ldM", used_mb, total_mb);
}

static void update_cpu_pct(struct bar_state *st) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    unsigned long long u=0, n=0, s=0, id=0, io=0, irq=0, sirq=0, steal=0;
    int got = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                     &u, &n, &s, &id, &io, &irq, &sirq, &steal);
    fclose(f);
    if (got < 4) return;
    unsigned long long idle_all = id + io;
    unsigned long long total_all = u + n + s + idle_all + irq + sirq + steal;
    if (st->prev_cpu_total > 0 && total_all > st->prev_cpu_total) {
        unsigned long long dt = total_all - st->prev_cpu_total;
        unsigned long long di = (idle_all >= st->prev_cpu_idle) ? (idle_all - st->prev_cpu_idle) : 0;
        int pct = (int)((100ULL * (dt - di) + dt / 2) / dt);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        st->cpu_pct = pct;
    }
    st->prev_cpu_total = total_all;
    st->prev_cpu_idle = idle_all;
}

static bool read_battery_str(char *out, size_t cap) {
    static const char *bats[2] = {
        "/sys/class/power_supply/BAT0/capacity",
        "/sys/class/power_supply/BAT1/capacity",
    };
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(bats[i], "r");
        if (f) {
            int pct = -1;
            if (fscanf(f, "%d", &pct) == 1 && pct >= 0 && pct <= 100) {
                fclose(f);
                snprintf(out, cap, "BAT %d%%", pct);
                return true;
            }
            fclose(f);
        }
    }
    return false;
}

static void set_hex_src(cairo_t *cr, const char *hex, double alpha) {
    struct cruor_rgba c = cruor_parse_hex(hex, 1.0f);
    cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha);
}

static void draw_text_box(cairo_t *cr, PangoLayout *layout, const char *txt,
                          double x, double y, double h, const char *hex, int *out_w) {
    pango_layout_set_text(layout, txt, -1);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    set_hex_src(cr, hex, 1.0);
    cairo_move_to(cr, x, y + (h - th) * 0.5);
    pango_cairo_show_layout(cr, layout);
    if (out_w) *out_w = tw;
}

static void draw_text_centered(cairo_t *cr, PangoLayout *layout, const char *txt,
                               double x, double y, double w, double h, const char *hex) {
    pango_layout_set_text(layout, txt, -1);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    set_hex_src(cr, hex, 1.0);
    cairo_move_to(cr, x + (w - tw) * 0.5, y + (h - th) * 0.5);
    pango_cairo_show_layout(cr, layout);
}

static void shm_buf_release(void *data, struct wl_buffer *buf) {
    (void)data;
    wl_buffer_destroy(buf);
}

static const struct wl_buffer_listener buf_listener = {
    .release = shm_buf_release,
};

static int desired_bar_thickness(const struct cruor_theme *t) {
    if (t->bar_size > 0) return t->bar_size;
    return (t->bar_pos >= 2) ? 68 : t->bar_height;
}

static void apply_layer_layout(struct bar_state *st) {
    if (!st->layer_surface) return;
    int thick = desired_bar_thickness(&st->theme);
    int pos = st->theme.bar_pos;
    if (st->applied_pos == pos && st->applied_size == thick) return;

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    uint32_t w = 0, h = (uint32_t)thick;
    if (pos == 1) {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    } else if (pos == 2) {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
        w = (uint32_t)thick;
        h = 0;
    } else if (pos == 3) {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
        w = (uint32_t)thick;
        h = 0;
    }

    zwlr_layer_surface_v1_set_anchor(st->layer_surface, anchor);
    zwlr_layer_surface_v1_set_size(st->layer_surface, w, h);
    zwlr_layer_surface_v1_set_exclusive_zone(st->layer_surface, thick);
    wl_surface_commit(st->surface);
    st->applied_pos = pos;
    st->applied_size = thick;
    st->configured = false;
}

static void render_horizontal(struct bar_state *st, cairo_t *cr, PangoLayout *layout) {
    // 1px border on inner edge (top if bar at bottom, bottom if bar at top)
    set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
    cairo_rectangle(cr, 0, st->theme.bar_pos == 1 ? st->height - 1 : 0, st->width, 1);
    cairo_fill(cr);

    double x = 8.0;
    int tw = 0;

    // Apps pill
    pango_layout_set_text(layout, "APPS", -1);
    pango_layout_get_pixel_size(layout, &tw, NULL);
    int app_w = tw + 16;
    set_hex_src(cr, st->theme.surface_hex, 1.0);
    cairo_rectangle(cr, x, 4, app_w, st->height - 8);
    cairo_fill(cr);
    set_hex_src(cr, st->theme.border_active_hex, 1.0);
    cairo_rectangle(cr, x, 4, app_w, 1);
    cairo_fill(cr);
    draw_text_box(cr, layout, "APPS", x + 8, 0, st->height, st->theme.accent_hex, NULL);
    if (st->n_boxes < MAX_HITBOX) {
        st->boxes[st->n_boxes++] = (struct hitbox){(int)x, 0, (int)(x + app_w), st->height, ACT_APPS, 0};
    }
    x += app_w + 10;

    // Workspaces 1..6
    for (int i = 0; i < NUM_WS; i++) {
        char wlabel[8];
        snprintf(wlabel, sizeof(wlabel), "%d", i + 1);
        int bw = 24;
        bool active = (st->cur_ws == i + 1);
        bool occ = ((st->occ_mask & (1u << i)) != 0);

        if (active) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, x, 4, bw, st->height - 8);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, x, st->height - 3, bw, 2);
            cairo_fill(cr);
        } else if (occ) {
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, x, st->height - 2, bw, 1);
            cairo_fill(cr);
        }
        draw_text_centered(cr, layout, wlabel, x, 0, bw, st->height,
                           active ? st->theme.fg_hex : (occ ? st->theme.accent_hex : st->theme.fg_dim_hex));
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){(int)x, 0, (int)(x + bw), st->height, ACT_WS, i + 1};
        }
        x += bw + 4;
    }

    // Right status segments: clock, RAM (used/total), optional BAT (laptops), optional CPU%
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clock_s[32];
    strftime(clock_s, sizeof(clock_s), "%H:%M", &tm_now);
    char ram_s[48];
    read_mem_str(ram_s, sizeof(ram_s));
    char bat_s[32];
    bool has_bat = read_battery_str(bat_s, sizeof(bat_s));
    char cpu_s[24];
    snprintf(cpu_s, sizeof(cpu_s), "CPU %d%%", st->cpu_pct);

    int rw = 0;
    double rx = st->width - 10;

    pango_layout_set_text(layout, clock_s, -1);
    pango_layout_get_pixel_size(layout, &rw, NULL);
    rx -= rw;
    draw_text_box(cr, layout, clock_s, rx, 0, st->height, st->theme.fg_hex, NULL);

    rx -= 14;
    pango_layout_set_text(layout, ram_s, -1);
    pango_layout_get_pixel_size(layout, &rw, NULL);
    rx -= rw;
    draw_text_box(cr, layout, ram_s, rx, 0, st->height, st->theme.fg_dim_hex, NULL);

    if (st->theme.bar_show_cpu) {
        rx -= 14;
        pango_layout_set_text(layout, cpu_s, -1);
        pango_layout_get_pixel_size(layout, &rw, NULL);
        rx -= rw;
        draw_text_box(cr, layout, cpu_s, rx, 0, st->height, st->theme.fg_dim_hex, NULL);
    }

    if (has_bat) {
        rx -= 14;
        pango_layout_set_text(layout, bat_s, -1);
        pango_layout_get_pixel_size(layout, &rw, NULL);
        rx -= rw;
        draw_text_box(cr, layout, bat_s, rx, 0, st->height, st->theme.accent_hex, NULL);
    }

    // Active window title cleanly truncated
    x += 8;
    if (st->title[0] && x + 40 < rx - 12) {
        cairo_save(cr);
        cairo_rectangle(cr, x, 0, rx - 12 - x, st->height);
        cairo_clip(cr);
        draw_text_box(cr, layout, st->title, x, 0, st->height, st->theme.fg_hex, NULL);
        cairo_restore(cr);
    }
}

static void render_vertical(struct bar_state *st, cairo_t *cr, PangoLayout *layout) {
    // 1px border on inner edge
    set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
    cairo_rectangle(cr, st->theme.bar_pos == 2 ? st->width - 1 : 0, 0, 1, st->height);
    cairo_fill(cr);

    double y = 10.0;
    int bh = 26;
    int margin = 6;
    double bw = st->width - margin * 2;
    if (bw < 24) bw = 24;

    // Apps button at top
    set_hex_src(cr, st->theme.surface_hex, 1.0);
    cairo_rectangle(cr, margin, y, bw, bh);
    cairo_fill(cr);
    set_hex_src(cr, st->theme.border_active_hex, 1.0);
    cairo_rectangle(cr, margin, y, bw, 1);
    cairo_fill(cr);
    draw_text_centered(cr, layout, "APPS", margin, y, bw, bh, st->theme.accent_hex);
    if (st->n_boxes < MAX_HITBOX) {
        st->boxes[st->n_boxes++] = (struct hitbox){margin, (int)y, (int)(margin + bw), (int)(y + bh), ACT_APPS, 0};
    }
    y += bh + 12;

    // Workspaces 1..6 stacked vertically
    for (int i = 0; i < NUM_WS; i++) {
        char wlabel[8];
        snprintf(wlabel, sizeof(wlabel), "%d", i + 1);
        int wh = 26;
        bool active = (st->cur_ws == i + 1);
        bool occ = ((st->occ_mask & (1u << i)) != 0);

        if (active) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, margin, y, bw, wh);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, margin, y, 2, wh);
            cairo_fill(cr);
        } else if (occ) {
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, margin, y + 6, 1, wh - 12);
            cairo_fill(cr);
        }
        draw_text_centered(cr, layout, wlabel, margin, y, bw, wh,
                           active ? st->theme.fg_hex : (occ ? st->theme.accent_hex : st->theme.fg_dim_hex));
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){margin, (int)y, (int)(margin + bw), (int)(y + wh), ACT_WS, i + 1};
        }
        y += wh + 4;
    }

    // Bottom metrics stacked neatly
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clock_s[32];
    strftime(clock_s, sizeof(clock_s), "%H:%M", &tm_now);
    char ram_s[48];
    read_mem_str(ram_s, sizeof(ram_s));
    char cpu_s[24];
    snprintf(cpu_s, sizeof(cpu_s), "%d%%", st->cpu_pct);
    char bat_s[32];
    bool has_bat = read_battery_str(bat_s, sizeof(bat_s));

    double by = st->height - 24;
    draw_text_centered(cr, layout, clock_s, 0, by, st->width, 18, st->theme.fg_hex);
    by -= 22;

    // Compact RAM in vertical sidebar: split on '/' if wide enough else trim M
    PangoFontDescription *small_desc = pango_font_description_from_string("DejaVu Sans Mono 8");
    pango_layout_set_font_description(layout, small_desc);
    draw_text_centered(cr, layout, ram_s, 2, by, st->width - 4, 16, st->theme.fg_dim_hex);
    by -= 18;
    if (st->theme.bar_show_cpu) {
        char clabel[24];
        snprintf(clabel, sizeof(clabel), "CPU %d%%", st->cpu_pct);
        draw_text_centered(cr, layout, clabel, 2, by, st->width - 4, 16, st->theme.fg_dim_hex);
        by -= 18;
    }
    if (has_bat) {
        draw_text_centered(cr, layout, bat_s, 2, by, st->width - 4, 16, st->theme.accent_hex);
    }
    pango_font_description_free(small_desc);
}

static void render_bar(struct bar_state *st) {
    if (!st->configured || st->width <= 0 || st->height <= 0) return;

    update_cpu_pct(st);

    int stride = st->width * 4;
    size_t size = (size_t)stride * (size_t)st->height;
    int fd = create_shm_file(size);
    if (fd < 0) return;

    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return;
    }

    cairo_surface_t *cs = cairo_image_surface_create_for_data(data, CAIRO_FORMAT_ARGB32, st->width, st->height, stride);
    cairo_t *cr = cairo_create(cs);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_from_string("DejaVu Sans Mono 9.5");
    pango_layout_set_font_description(layout, desc);

    set_hex_src(cr, st->theme.bar_bg_hex, 0.96);
    cairo_rectangle(cr, 0, 0, st->width, st->height);
    cairo_fill(cr);

    st->n_boxes = 0;
    if (st->theme.bar_pos >= 2) {
        render_vertical(st, cr, layout);
    } else {
        render_horizontal(st, cr, layout);
    }

    pango_font_description_free(desc);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    munmap(data, size);

    struct wl_shm_pool *pool = wl_shm_create_pool(st->shm, fd, (int32_t)size);
    struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, st->width, st->height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);

    wl_buffer_add_listener(buf, &buf_listener, NULL);
    wl_surface_attach(st->surface, buf, 0, 0);
    wl_surface_damage_buffer(st->surface, 0, 0, st->width, st->height);
    wl_surface_commit(st->surface);
    st->need_redraw = false;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h) {
    struct bar_state *st = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) st->width = (int)w;
    if (h > 0) st->height = (int)h;
    st->configured = true;
    st->need_redraw = true;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data; (void)ls;
    exit(0);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)serial; (void)s;
    struct bar_state *st = data;
    st->px = wl_fixed_to_double(x);
    st->py = wl_fixed_to_double(y);
}
static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)data; (void)p; (void)serial; (void)s;
}
static void pointer_motion(void *data, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)t;
    struct bar_state *st = data;
    st->px = wl_fixed_to_double(x);
    st->py = wl_fixed_to_double(y);
}
static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
                           uint32_t t, uint32_t btn, uint32_t state) {
    (void)p; (void)serial; (void)t; (void)btn;
    struct bar_state *st = data;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    int ix = (int)st->px;
    int iy = (int)st->py;
    for (int i = 0; i < st->n_boxes; i++) {
        const struct hitbox *b = &st->boxes[i];
        if (ix >= b->x0 && ix <= b->x1 && iy >= b->y0 && iy <= b->y1) {
            if (b->act == ACT_APPS) {
                spawn_bg("fuzzel");
            } else if (b->act == ACT_WS) {
                char msg[32];
                snprintf(msg, sizeof(msg), "ws %d\n", b->param);
                ipc_send(st, msg);
            }
            break;
        }
    }
}
static void pointer_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t; (void)a; (void)v;
}
static void pointer_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void pointer_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void pointer_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void pointer_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t d2) { (void)d; (void)p; (void)a; (void)d2; }

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_src,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
};

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    struct bar_state *st = data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !st->pointer) {
        st->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(st->pointer, &pointer_listener, st);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_caps,
    .name = seat_name,
};

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    (void)ver;
    struct bar_state *st = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        st->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        st->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        st->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        st->seat = wl_registry_bind(reg, name, &wl_seat_interface, 5);
        wl_seat_add_listener(st->seat, &seat_listener, st);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

static void process_ipc(struct bar_state *st) {
    char tmp[256];
    ssize_t n = read(st->ipc_fd, tmp, sizeof(tmp));
    if (n <= 0) {
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            close(st->ipc_fd);
            st->ipc_fd = -1;
        }
        return;
    }
    if (st->ipc_len + (size_t)n >= sizeof(st->ipc_buf)) st->ipc_len = 0;
    memcpy(st->ipc_buf + st->ipc_len, tmp, (size_t)n);
    st->ipc_len += (size_t)n;
    st->ipc_buf[st->ipc_len] = '\0';

    char *start = st->ipc_buf;
    char *nl;
    while ((nl = strchr(start, '\n')) != NULL) {
        *nl = '\0';
        if (strcmp(start, "RELOAD") == 0) {
            cruor_theme_load(&st->theme);
            apply_layer_layout(st);
            st->need_redraw = true;
        } else {
            int ws = 1;
            unsigned occ = 0;
            char mode[16] = {0}, theme[64] = {0}, title[160] = {0};
            if (sscanf(start, "STATE %d %u %15s %63s %159[^\n]", &ws, &occ, mode, theme, title) >= 4) {
                st->cur_ws = ws;
                st->occ_mask = occ;
                snprintf(st->title, sizeof(st->title), "%s", title);
                if (strcmp(theme, st->theme.name) != 0) {
                    cruor_theme_load(&st->theme);
                    apply_layer_layout(st);
                }
                st->need_redraw = true;
            }
        }
        start = nl + 1;
    }
    size_t rem = strlen(start);
    memmove(st->ipc_buf, start, rem);
    st->ipc_len = rem;
}

int main(void) {
    struct sigaction sa = {0};
    sa.sa_handler = on_sigusr1;
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGCHLD, SIG_IGN);

    struct bar_state st = {0};
    st.ipc_fd = -1;
    st.applied_pos = -1;
    st.applied_size = -1;
    st.cur_ws = 1;
    cruor_theme_load(&st.theme);
    update_cpu_pct(&st);

    st.display = wl_display_connect(NULL);
    if (!st.display) {
        fprintf(stderr, "cruorbar: failed to connect to Wayland display\n");
        return 1;
    }
    st.registry = wl_display_get_registry(st.display);
    wl_registry_add_listener(st.registry, &reg_listener, &st);
    wl_display_roundtrip(st.display);
    if (!st.compositor || !st.shm || !st.layer_shell) {
        fprintf(stderr, "cruorbar: missing compositor/shm/layer-shell globals\n");
        return 1;
    }

    st.surface = wl_compositor_create_surface(st.compositor);
    st.layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        st.layer_shell, st.surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "cruorbar");
    zwlr_layer_surface_v1_add_listener(st.layer_surface, &layer_listener, &st);
    apply_layer_layout(&st);
    wl_display_roundtrip(st.display);

    ipc_connect(&st);
    if (st.need_redraw) render_bar(&st);
    wl_display_flush(st.display);

    int wl_fd = wl_display_get_fd(st.display);
    time_t last_tick = 0;

    while (1) {
        if (g_reload) {
            g_reload = 0;
            cruor_theme_load(&st.theme);
            apply_layer_layout(&st);
            st.need_redraw = true;
        }
        time_t now = time(NULL);
        if (now - last_tick >= 2) {
            last_tick = now;
            st.need_redraw = true;
        }
        if (st.need_redraw) render_bar(&st);
        wl_display_flush(st.display);

        struct pollfd fds[2];
        fds[0].fd = wl_fd;
        fds[0].events = POLLIN;
        fds[1].fd = st.ipc_fd >= 0 ? st.ipc_fd : -1;
        fds[1].events = POLLIN;

        int rc = poll(fds, st.ipc_fd >= 0 ? 2 : 1, 2000);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_dispatch(st.display) < 0) break;
        } else {
            wl_display_dispatch_pending(st.display);
        }
        if (st.ipc_fd >= 0 && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            process_ipc(&st);
        }
        if (st.ipc_fd < 0) ipc_connect(&st);
    }
    return 0;
}
