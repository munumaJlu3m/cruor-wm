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
    ACT_THEME_NEXT,
    ACT_THEME_MENU,
};

struct hitbox {
    int x0, x1;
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
    bool configured;
    bool need_redraw;

    int cur_ws;
    unsigned occ_mask;
    char mode[16];
    char title[160];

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
    if (!f) { snprintf(out, cap, "RAM ?"); return; }
    long total = 0, avail = 0;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemTotal: %ld kB", &total) == 1) continue;
        if (sscanf(line, "MemAvailable: %ld kB", &avail) == 1) break;
    }
    fclose(f);
    long used_mb = (total - avail) / 1024;
    if (used_mb < 0) used_mb = 0;
    snprintf(out, cap, "RAM %ldM", used_mb);
}

static void set_hex_src(cairo_t *cr, const char *hex, double alpha) {
    struct cruor_rgba c = cruor_parse_hex(hex, 1.0f);
    cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha);
}

static void draw_text(cairo_t *cr, PangoLayout *layout, const char *txt,
                      double x, double y, double h, const char *hex, int *out_w) {
    pango_layout_set_text(layout, txt, -1);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    set_hex_src(cr, hex, 1.0);
    cairo_move_to(cr, x, y + (h - th) * 0.5);
    pango_cairo_show_layout(cr, layout);
    if (out_w) *out_w = tw;
}

static void shm_buf_release(void *data, struct wl_buffer *buf) {
    (void)data;
    wl_buffer_destroy(buf);
}

static const struct wl_buffer_listener buf_listener = {
    .release = shm_buf_release,
};

static void render_bar(struct bar_state *st) {
    if (!st->configured || st->width <= 0 || st->height <= 0) return;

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

    // Background + 1px top border
    set_hex_src(cr, st->theme.bar_bg_hex, 0.96);
    cairo_rectangle(cr, 0, 0, st->width, st->height);
    cairo_fill(cr);

    set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
    cairo_rectangle(cr, 0, 0, st->width, 1);
    cairo_fill(cr);

    st->n_boxes = 0;
    double x = 8.0;
    int tw = 0;

    // Apps launcher pill
    pango_layout_set_text(layout, "APPS", -1);
    pango_layout_get_pixel_size(layout, &tw, NULL);
    int app_w = tw + 16;
    set_hex_src(cr, st->theme.surface_hex, 1.0);
    cairo_rectangle(cr, x, 4, app_w, st->height - 8);
    cairo_fill(cr);
    set_hex_src(cr, st->theme.border_active_hex, 1.0);
    cairo_rectangle(cr, x, 4, app_w, 1);
    cairo_fill(cr);
    draw_text(cr, layout, "APPS", x + 8, 0, st->height, st->theme.accent_hex, NULL);
    if (st->n_boxes < MAX_HITBOX) {
        st->boxes[st->n_boxes++] = (struct hitbox){(int)x, (int)(x + app_w), ACT_APPS, 0};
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
        pango_layout_set_text(layout, wlabel, -1);
        pango_layout_get_pixel_size(layout, &tw, NULL);
        draw_text(cr, layout, wlabel, x + (bw - tw) * 0.5, 0, st->height,
                  active ? st->theme.fg_hex : (occ ? st->theme.accent_hex : st->theme.fg_dim_hex), NULL);
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){(int)x, (int)(x + bw), ACT_WS, i + 1};
        }
        x += bw + 4;
    }

    // Mode pill + active title
    x += 8;
    char mode_str[24];
    snprintf(mode_str, sizeof(mode_str), "[%s]", st->mode[0] ? st->mode : "TILE");
    draw_text(cr, layout, mode_str, x, 0, st->height, st->theme.accent_hex, &tw);
    x += tw + 10;

    // Right status segments first to know available title width
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clock_s[32];
    strftime(clock_s, sizeof(clock_s), "%H:%M", &tm_now);
    char ram_s[32];
    read_mem_str(ram_s, sizeof(ram_s));
    char theme_s[80];
    snprintf(theme_s, sizeof(theme_s), "[%s]", st->theme.name);

    int rw = 0;
    double rx = st->width - 10;
    pango_layout_set_text(layout, clock_s, -1);
    pango_layout_get_pixel_size(layout, &rw, NULL);
    rx -= rw;
    draw_text(cr, layout, clock_s, rx, 0, st->height, st->theme.fg_hex, NULL);

    rx -= 14;
    pango_layout_set_text(layout, ram_s, -1);
    pango_layout_get_pixel_size(layout, &rw, NULL);
    rx -= rw;
    draw_text(cr, layout, ram_s, rx, 0, st->height, st->theme.fg_dim_hex, NULL);

    rx -= 14;
    pango_layout_set_text(layout, theme_s, -1);
    pango_layout_get_pixel_size(layout, &rw, NULL);
    int th_w = rw + 12;
    rx -= th_w;
    set_hex_src(cr, st->theme.surface_hex, 1.0);
    cairo_rectangle(cr, rx, 4, th_w, st->height - 8);
    cairo_fill(cr);
    draw_text(cr, layout, theme_s, rx + 6, 0, st->height, st->theme.accent_hex, NULL);
    if (st->n_boxes < MAX_HITBOX) {
        st->boxes[st->n_boxes++] = (struct hitbox){(int)rx, (int)(rx + th_w), ACT_THEME_NEXT, 0};
    }

    // Center-left title truncated safely before right status
    if (st->title[0] && x + 40 < rx - 12) {
        cairo_save(cr);
        cairo_rectangle(cr, x, 0, rx - 12 - x, st->height);
        cairo_clip(cr);
        draw_text(cr, layout, st->title, x, 0, st->height, st->theme.fg_hex, NULL);
        cairo_restore(cr);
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
    (void)p; (void)serial; (void)t;
    struct bar_state *st = data;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    int ix = (int)st->px;
    for (int i = 0; i < st->n_boxes; i++) {
        if (ix >= st->boxes[i].x0 && ix <= st->boxes[i].x1) {
            switch (st->boxes[i].act) {
            case ACT_APPS:
                spawn_bg("fuzzel");
                break;
            case ACT_WS: {
                char msg[32];
                snprintf(msg, sizeof(msg), "ws %d\n", st->boxes[i].param);
                ipc_send(st, msg);
                break;
            }
            case ACT_THEME_NEXT:
                spawn_bg(btn == 273 ? "cruor-theme menu" : "cruor-theme next");
                break;
            default:
                break;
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
        int ws = 1;
        unsigned occ = 0;
        char mode[16] = {0}, theme[64] = {0}, title[160] = {0};
        if (sscanf(start, "STATE %d %u %15s %63s %159[^\n]", &ws, &occ, mode, theme, title) >= 4) {
            st->cur_ws = ws;
            st->occ_mask = occ;
            snprintf(st->mode, sizeof(st->mode), "%s", mode);
            snprintf(st->title, sizeof(st->title), "%s", title);
            if (strcmp(theme, st->theme.name) != 0) cruor_theme_load(&st->theme);
            st->need_redraw = true;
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
    st.cur_ws = 1;
    snprintf(st.mode, sizeof(st.mode), "TILE");
    cruor_theme_load(&st.theme);
    st.height = st.theme.bar_height;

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
    zwlr_layer_surface_v1_set_size(st.layer_surface, 0, (uint32_t)st.height);
    zwlr_layer_surface_v1_set_anchor(st.layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(st.layer_surface, st.height);
    zwlr_layer_surface_v1_add_listener(st.layer_surface, &layer_listener, &st);
    wl_surface_commit(st.surface);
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
