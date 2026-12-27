#define _POSIX_C_SOURCE 200809L

#include "cruorbar_sni.h"
#include "theme.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <cairo/cairo.h>
#include <ctype.h>
#include <dirent.h>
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
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#define NUM_WS 6
#define MAX_HITBOX 48
#define MAX_POP_ITEMS 16
#define BTN_LEFT 272
#define BTN_RIGHT 273

enum popup_kind {
    POPUP_NONE = 0,
    POPUP_CAL,
    POPUP_AUDIO,
};

struct audio_item {
    int id;
    bool is_default;
    bool is_source;
    char label[64];
};

struct pop_hitbox {
    int x0, y0, x1, y1;
    int audio_id;
};

enum hitbox_action {
    ACT_NONE = 0,
    ACT_APPS,
    ACT_WS,
    ACT_KB,
    ACT_GPU,
    ACT_VOL,
    ACT_NET,
    ACT_BT,
    ACT_DND,
    ACT_TRAY,
    ACT_CLOCK,
};

struct hitbox {
    int x0, y0, x1, y1;
    enum hitbox_action act;
    int param;
};

struct shm_slot {
    struct wl_buffer *buf;
    void *data;
    size_t size;
    int width;
    int height;
    bool busy;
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

    struct shm_slot slots[2];
    struct shm_slot pop_slot;
    struct wl_surface *pop_surface;
    struct zwlr_layer_surface_v1 *pop_layer;
    enum popup_kind pop_kind;
    int pop_w, pop_h;
    bool pop_configured;
    bool pointer_on_pop;
    double pop_px, pop_py;
    struct audio_item audio_items[MAX_POP_ITEMS];
    int n_audio_items;
    struct pop_hitbox pop_boxes[MAX_POP_ITEMS];
    int n_pop_boxes;

    PangoFontDescription *font_main;
    PangoFontDescription *font_small;
    struct cruor_sni *sni;

    int width, height;
    int applied_pos;
    int applied_size;
    bool configured;
    bool need_redraw;

    int cur_ws;
    unsigned occ_mask;
    unsigned urgent_mask;
    char mode_tag[16];
    char kb_tag[16];
    char layout_tag[16];
    char title[160];

    char osd_label[48];
    int osd_pct;
    int64_t osd_until_ms;

    unsigned long long prev_cpu_total;
    unsigned long long prev_cpu_idle;
    int cpu_pct;

    bool bat_checked;
    char bat_dir[64];
    int bat_pct;
    bool bat_charging;
    bool has_bat;

    char temp_path[320];
    bool temp_checked;
    int temp_c;

    bool gpu_ondemand;
    bool gpu_active;
    char vol_str[24];
    char net_str[64];
    char net_iface[64];
    unsigned long long prev_rx, prev_tx;
    int64_t prev_net_ms;
    char bt_str[16];
    bool has_bt;
    bool dnd_active;
    char mpris_str[48];
    bool have_wpctl;
    bool have_makoctl;
    bool have_playerctl;
    bool have_iwctl;
    unsigned tick;

    char last_sig[768];

    struct cruor_theme theme;
    struct hitbox boxes[MAX_HITBOX];
    int n_boxes;
    double px, py;

    int ipc_fd;
    int64_t last_ipc_try_ms;
    char ipc_buf[1024];
    size_t ipc_len;
};

static volatile sig_atomic_t g_reload = 0;
static volatile sig_atomic_t g_chld = 0;

static void on_sigusr1(int sig) {
    (void)sig;
    g_reload = 1;
}

static void on_sigchld(int sig) {
    (void)sig;
    g_chld = 1;
}

static int64_t now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static bool cmd_exists(const char *name) {
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    char copy[512];
    snprintf(copy, sizeof(copy), "%s", path);
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        char full[640];
        snprintf(full, sizeof(full), "%s/%s", dir, name);
        if (access(full, X_OK) == 0) return true;
    }
    return false;
}

static bool read_cmd_line(const char *cmd, char *out, size_t cap) {
    out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    bool got = (fgets(out, (int)cap, p) != NULL);
    pclose(p);
    if (!got) return false;
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r' || out[len - 1] == ' ')) {
        out[--len] = '\0';
    }
    return len > 0;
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

static void free_slot(struct shm_slot *slot) {
    if (slot->buf) {
        wl_buffer_destroy(slot->buf);
        slot->buf = NULL;
    }
    if (slot->data && slot->data != MAP_FAILED) {
        munmap(slot->data, slot->size);
    }
    slot->data = NULL;
    slot->size = 0;
    slot->width = 0;
    slot->height = 0;
    slot->busy = false;
}

static void shm_buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    struct shm_slot *slot = data;
    slot->busy = false;
}

static const struct wl_buffer_listener buf_listener = {
    .release = shm_buf_release,
};

static struct shm_slot *acquire_slot(struct bar_state *st, int w, int h) {
    int stride = w * 4;
    size_t size = (size_t)stride * (size_t)h;
    struct shm_slot *slot = NULL;
    for (int i = 0; i < 2; i++) {
        if (!st->slots[i].busy) {
            slot = &st->slots[i];
            break;
        }
    }
    if (!slot) return NULL;
    if (slot->width != w || slot->height != h || !slot->buf || !slot->data) {
        free_slot(slot);
        int fd = create_shm_file(size);
        if (fd < 0) return NULL;
        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            close(fd);
            return NULL;
        }
        struct wl_shm_pool *pool = wl_shm_create_pool(st->shm, fd, (int32_t)size);
        struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        wl_buffer_add_listener(buf, &buf_listener, slot);
        slot->buf = buf;
        slot->data = data;
        slot->size = size;
        slot->width = w;
        slot->height = h;
    }
    return slot;
}

static void ipc_connect(struct bar_state *st, bool force) {
    if (st->ipc_fd >= 0) return;
    int64_t now = now_mono_ms();
    if (!force && st->last_ipc_try_ms > 0 && (now - st->last_ipc_try_ms) < 2000) return;
    st->last_ipc_try_ms = now;

    const char *sock = getenv("CRUORWM_SOCK");
    char fallback[256];
    if (!sock || !*sock) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && *rt) {
            snprintf(fallback, sizeof(fallback), "%s/cruorwm.sock", rt);
        } else {
            snprintf(fallback, sizeof(fallback), "/tmp/cruorwm-%lu/cruorwm.sock", (unsigned long)getuid());
        }
        sock = fallback;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        fcntl(fd, F_SETFL, O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        st->ipc_fd = fd;
    } else {
        close(fd);
    }
}

static void ipc_send(struct bar_state *st, const char *msg) {
    if (st->ipc_fd < 0) ipc_connect(st, true);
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

static void read_mem_str(char *out, size_t cap, bool compact) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) {
        snprintf(out, cap, compact ? "?G" : "?/?M");
        return;
    }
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
    if (compact) {
        double u = (double)used_mb / 1024.0;
        double t = (double)total_mb / 1024.0;
        snprintf(out, cap, "%.1f/%.0fG", u, t);
    } else {
        snprintf(out, cap, "%ld/%ldM", used_mb, total_mb);
    }
}

static void update_cpu_pct(struct bar_state *st) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    unsigned long long u = 0, n = 0, s = 0, id = 0, io = 0, irq = 0, sirq = 0, steal = 0;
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

static void update_battery(struct bar_state *st) {
    if (!st->bat_checked) {
        static const char *bats[3] = {
            "/sys/class/power_supply/BAT0",
            "/sys/class/power_supply/BAT1",
            "/sys/class/power_supply/BAT2",
        };
        st->bat_checked = true;
        st->has_bat = false;
        for (int i = 0; i < 3; i++) {
            char cap_path[96];
            snprintf(cap_path, sizeof(cap_path), "%s/capacity", bats[i]);
            if (access(cap_path, R_OK) == 0) {
                snprintf(st->bat_dir, sizeof(st->bat_dir), "%s", bats[i]);
                st->has_bat = true;
                break;
            }
        }
    }
    if (!st->has_bat) return;
    char p[96];
    snprintf(p, sizeof(p), "%s/capacity", st->bat_dir);
    FILE *f = fopen(p, "r");
    if (f) {
        int pct = -1;
        if (fscanf(f, "%d", &pct) == 1 && pct >= 0 && pct <= 100) st->bat_pct = pct;
        fclose(f);
    }
    st->bat_charging = false;
    snprintf(p, sizeof(p), "%s/status", st->bat_dir);
    f = fopen(p, "r");
    if (f) {
        char sbuf[32] = {0};
        if (fgets(sbuf, sizeof(sbuf), f)) {
            if (strncmp(sbuf, "Charging", 8) == 0 || strncmp(sbuf, "Full", 4) == 0) {
                st->bat_charging = true;
            }
        }
        fclose(f);
    }
}

static void update_temp(struct bar_state *st) {
    if (!st->temp_checked) {
        st->temp_checked = true;
        st->temp_path[0] = '\0';
        DIR *d = opendir("/sys/class/thermal");
        if (d) {
            struct dirent *ent;
            char fallback[320] = {0};
            while ((ent = readdir(d)) != NULL) {
                if (strncmp(ent->d_name, "thermal_zone", 12) != 0) continue;
                char tp[320], ty[64] = {0};
                snprintf(tp, sizeof(tp), "/sys/class/thermal/%s/type", ent->d_name);
                FILE *tf = fopen(tp, "r");
                if (tf) {
                    if (fgets(ty, sizeof(ty), tf)) {
                        char tpath[320];
                        snprintf(tpath, sizeof(tpath), "/sys/class/thermal/%s/temp", ent->d_name);
                        if (access(tpath, R_OK) == 0) {
                            if (strstr(ty, "x86_pkg_temp") || strstr(ty, "cpu_thermal") || strstr(ty, "k10temp")) {
                                snprintf(st->temp_path, sizeof(st->temp_path), "%s", tpath);
                                fclose(tf);
                                break;
                            }
                            if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", tpath);
                        }
                    }
                    fclose(tf);
                }
            }
            closedir(d);
            if (!st->temp_path[0] && fallback[0]) snprintf(st->temp_path, sizeof(st->temp_path), "%s", fallback);
        }
    }
    st->temp_c = 0;
    if (!st->temp_path[0]) return;
    FILE *f = fopen(st->temp_path, "r");
    if (f) {
        long mc = 0;
        if (fscanf(f, "%ld", &mc) == 1 && mc > 0) st->temp_c = (int)(mc / 1000);
        fclose(f);
    }
}

static void update_gpu_status(struct bar_state *st) {
    struct stat sb;
    st->gpu_ondemand = (stat("/etc/modprobe.d/nvidia-blacklist.conf", &sb) == 0);
    st->gpu_active = (stat("/sys/module/nvidia", &sb) == 0);
}

static void update_vol_status(struct bar_state *st) {
    if (!st->have_wpctl) {
        st->vol_str[0] = '\0';
        return;
    }
    char line[96];
    if (!read_cmd_line("LC_ALL=C wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", line, sizeof(line))) {
        st->vol_str[0] = '\0';
        return;
    }
    double vol = 0.0;
    if (sscanf(line, "Volume: %lf", &vol) == 1) {
        int pct = (int)(vol * 100.0 + 0.5);
        if (pct < 0) pct = 0;
        if (pct > 150) pct = 150;
        if (strstr(line, "[MUTED]")) {
            snprintf(st->vol_str, sizeof(st->vol_str), "MUTED");
        } else {
            snprintf(st->vol_str, sizeof(st->vol_str), "VOL %d%%", pct);
        }
    }
}

static void fmt_rate(unsigned long long bps, char *out, size_t cap) {
    if (bps >= 1024ULL * 1024ULL) {
        snprintf(out, cap, "%.1fM", (double)bps / (1024.0 * 1024.0));
    } else if (bps >= 1024ULL) {
        snprintf(out, cap, "%lluK", bps / 1024ULL);
    } else {
        snprintf(out, cap, "%lluB", bps);
    }
}

static unsigned long long read_ull_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    unsigned long long v = 0;
    if (fscanf(f, "%llu", &v) != 1) v = 0;
    fclose(f);
    return v;
}

static void update_net_bt_status(struct bar_state *st) {
    st->net_str[0] = '\0';
    char active_iface[64] = {0};
    char wifi_iface[64] = {0};
    char phys_iface[64] = {0};
    char any_iface[64] = {0};
    DIR *d = opendir("/sys/class/net");
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] == '.' || strcmp(ent->d_name, "lo") == 0) continue;
            if (strncmp(ent->d_name, "wg", 2) == 0 || strncmp(ent->d_name, "tun", 3) == 0 ||
                strncmp(ent->d_name, "tap", 3) == 0 || strncmp(ent->d_name, "veth", 4) == 0 ||
                strncmp(ent->d_name, "docker", 6) == 0 || strncmp(ent->d_name, "br-", 3) == 0) {
                continue;
            }
            char op[320], state[32] = {0};
            snprintf(op, sizeof(op), "/sys/class/net/%s/operstate", ent->d_name);
            FILE *f = fopen(op, "r");
            if (!f) continue;
            bool up = (fgets(state, sizeof(state), f) && strncmp(state, "up", 2) == 0);
            fclose(f);
            if (!up) continue;

            char wdir[320], ddir[320];
            snprintf(wdir, sizeof(wdir), "/sys/class/net/%s/wireless", ent->d_name);
            snprintf(ddir, sizeof(ddir), "/sys/class/net/%s/device", ent->d_name);
            if (access(wdir, F_OK) == 0) {
                if (!wifi_iface[0] || strcmp(ent->d_name, wifi_iface) < 0) {
                    snprintf(wifi_iface, sizeof(wifi_iface), "%.63s", ent->d_name);
                }
            } else if (access(ddir, F_OK) == 0) {
                if (!phys_iface[0] || strcmp(ent->d_name, phys_iface) < 0) {
                    snprintf(phys_iface, sizeof(phys_iface), "%.63s", ent->d_name);
                }
            } else if (!any_iface[0] || strcmp(ent->d_name, any_iface) < 0) {
                snprintf(any_iface, sizeof(any_iface), "%.63s", ent->d_name);
            }
        }
        closedir(d);
    }
    if (wifi_iface[0]) {
        snprintf(active_iface, sizeof(active_iface), "%s", wifi_iface);
        char ssid[48] = {0};
        if (st->have_iwctl) {
            char cmd[384];
            snprintf(cmd, sizeof(cmd),
                     "iwctl station '%s' show 2>/dev/null | sed -n 's/.*Connected network[[:space:]]*//p' | head -n1",
                     wifi_iface);
            read_cmd_line(cmd, ssid, sizeof(ssid));
        }
        if (ssid[0]) snprintf(st->net_str, sizeof(st->net_str), "WIFI %.14s", ssid);
        else snprintf(st->net_str, sizeof(st->net_str), "WIFI");
    } else if (phys_iface[0]) {
        snprintf(active_iface, sizeof(active_iface), "%s", phys_iface);
        snprintf(st->net_str, sizeof(st->net_str), "ETH %.8s", phys_iface);
    } else if (any_iface[0]) {
        snprintf(active_iface, sizeof(active_iface), "%s", any_iface);
        snprintf(st->net_str, sizeof(st->net_str), "ETH %.8s", any_iface);
    }
    if (active_iface[0]) {
        char rxp[160], txp[160];
        snprintf(rxp, sizeof(rxp), "/sys/class/net/%s/statistics/rx_bytes", active_iface);
        snprintf(txp, sizeof(txp), "/sys/class/net/%s/statistics/tx_bytes", active_iface);
        unsigned long long rx = read_ull_file(rxp);
        unsigned long long tx = read_ull_file(txp);
        int64_t now = now_mono_ms();
        if (strcmp(active_iface, st->net_iface) == 0 && st->prev_net_ms > 0 && now > st->prev_net_ms) {
            double dt = (double)(now - st->prev_net_ms) / 1000.0;
            unsigned long long rx_bps = (rx >= st->prev_rx) ? (unsigned long long)((double)(rx - st->prev_rx) / dt) : 0;
            unsigned long long tx_bps = (tx >= st->prev_tx) ? (unsigned long long)((double)(tx - st->prev_tx) / dt) : 0;
            if (rx_bps >= 1024ULL || tx_bps >= 1024ULL) {
                char rs[16], ts[16];
                fmt_rate(rx_bps, rs, sizeof(rs));
                fmt_rate(tx_bps, ts, sizeof(ts));
                size_t len = strlen(st->net_str);
                if (len + 18 < sizeof(st->net_str)) {
                    snprintf(st->net_str + len, sizeof(st->net_str) - len, " v%s ^%s", rs, ts);
                }
            }
        }
        snprintf(st->net_iface, sizeof(st->net_iface), "%s", active_iface);
        st->prev_rx = rx;
        st->prev_tx = tx;
        st->prev_net_ms = now;
    } else {
        st->net_iface[0] = '\0';
        st->prev_net_ms = 0;
    }
    if (!st->net_str[0]) snprintf(st->net_str, sizeof(st->net_str), "OFFLINE");

    st->has_bt = false;
    st->bt_str[0] = '\0';
    DIR *bd = opendir("/sys/class/bluetooth");
    if (bd) {
        struct dirent *ent;
        while ((ent = readdir(bd)) != NULL) {
            if (strncmp(ent->d_name, "hci", 3) == 0) {
                st->has_bt = true;
                break;
            }
        }
        closedir(bd);
    }
    if (st->has_bt) {
        bool blocked = false;
        DIR *rd = opendir("/sys/class/rfkill");
        if (rd) {
            struct dirent *ent;
            while ((ent = readdir(rd)) != NULL) {
                if (strncmp(ent->d_name, "rfkill", 6) != 0) continue;
                char tp[320], ty[32] = {0};
                snprintf(tp, sizeof(tp), "/sys/class/rfkill/%s/type", ent->d_name);
                FILE *f = fopen(tp, "r");
                if (!f) continue;
                bool is_bt = (fgets(ty, sizeof(ty), f) && strncmp(ty, "bluetooth", 9) == 0);
                fclose(f);
                if (!is_bt) continue;
                char sp[320];
                snprintf(sp, sizeof(sp), "/sys/class/rfkill/%s/soft", ent->d_name);
                f = fopen(sp, "r");
                if (f) {
                    int s = 0;
                    if (fscanf(f, "%d", &s) == 1 && s != 0) blocked = true;
                    fclose(f);
                }
                break;
            }
            closedir(rd);
        }
        snprintf(st->bt_str, sizeof(st->bt_str), blocked ? "BT:OFF" : "BT");
    }
}

static void update_dnd_mpris(struct bar_state *st) {
    st->dnd_active = false;
    if (st->have_makoctl) {
        char line[128];
        if (read_cmd_line("makoctl mode 2>/dev/null", line, sizeof(line))) {
            if (strstr(line, "do-not-disturb")) st->dnd_active = true;
        }
    }
    st->mpris_str[0] = '\0';
    if (st->have_playerctl) {
        char status[32];
        if (read_cmd_line("playerctl status 2>/dev/null", status, sizeof(status)) &&
            strcmp(status, "Playing") == 0) {
            char title[64];
            if (read_cmd_line("playerctl metadata --format '{{title}}' 2>/dev/null", title, sizeof(title))) {
                snprintf(st->mpris_str, sizeof(st->mpris_str), "> %.22s", title);
            }
        }
    }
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

static int desired_bar_thickness(const struct cruor_theme *t) {
    if (t->bar_size > 0) return t->bar_size;
    return (t->bar_pos >= 2) ? 68 : t->bar_height;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h);
static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls);

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void apply_layer_layout(struct bar_state *st) {
    int thick = desired_bar_thickness(&st->theme);
    int pos = st->theme.bar_pos;
    if (st->layer_surface && st->applied_pos == pos && st->applied_size == thick) return;

    if (st->layer_surface && st->applied_pos != pos) {
        zwlr_layer_surface_v1_destroy(st->layer_surface);
        wl_surface_destroy(st->surface);
        st->layer_surface = NULL;
        st->surface = NULL;
    }
    if (!st->layer_surface) {
        st->surface = wl_compositor_create_surface(st->compositor);
        st->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
            st->layer_shell, st->surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "cruorbar");
        zwlr_layer_surface_v1_add_listener(st->layer_surface, &layer_listener, st);
    }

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
    st->last_sig[0] = '\0';
}

static void render_horizontal(struct bar_state *st, cairo_t *cr, PangoLayout *layout,
                              const char *clock_s, const char *ram_s) {
    set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
    cairo_rectangle(cr, 0, st->theme.bar_pos == 1 ? st->height - 1 : 0, st->width, 1);
    cairo_fill(cr);

    double x = 10.0;
    int tw = 0;

    draw_text_box(cr, layout, "APPS", x, 0, st->height, st->theme.fg_dim_hex, &tw);
    if (st->n_boxes < MAX_HITBOX) {
        st->boxes[st->n_boxes++] = (struct hitbox){(int)(x - 4), 0, (int)(x + tw + 4), st->height, ACT_APPS, 0};
    }
    x += tw + 14;

    for (int i = 0; i < NUM_WS; i++) {
        char wlabel[8];
        snprintf(wlabel, sizeof(wlabel), "%d", i + 1);
        int bw = 24;
        bool active = (st->cur_ws == i + 1);
        bool occ = ((st->occ_mask & (1u << i)) != 0);
        bool urg = ((st->urgent_mask & (1u << i)) != 0);

        if (active) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, x, 4, bw, st->height - 8);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, x, st->height - 3, bw, 2);
            cairo_fill(cr);
        } else if (urg) {
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, x, st->height - 3, bw, 2);
            cairo_fill(cr);
        } else if (occ) {
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, x, st->height - 2, bw, 1);
            cairo_fill(cr);
        }
        const char *fg = active ? st->theme.fg_hex : ((occ || urg) ? st->theme.accent_hex : st->theme.fg_dim_hex);
        draw_text_centered(cr, layout, wlabel, x, 0, bw, st->height, fg);
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){(int)x, 0, (int)(x + bw), st->height, ACT_WS, i + 1};
        }
        x += bw + 4;
    }

    if (strcmp(st->mode_tag, "RESIZE") == 0 || strcmp(st->mode_tag, "OVERVIEW") == 0) {
        char mt[24];
        snprintf(mt, sizeof(mt), "[%s]", st->mode_tag);
        x += 6;
        draw_text_box(cr, layout, mt, x, 0, st->height, st->theme.accent_hex, &tw);
        x += tw + 8;
    } else if (st->layout_tag[0] && strcmp(st->layout_tag, "tile") != 0) {
        char lt[24];
        snprintf(lt, sizeof(lt), "[%s]", st->layout_tag);
        x += 6;
        draw_text_box(cr, layout, lt, x, 0, st->height, st->theme.fg_dim_hex, &tw);
        x += tw + 6;
    }

    int rw = 0;
    double rx = st->width - 10;
    int sep_w = 0;
    const char *sep = st->theme.bar_sep;
    if (sep[0]) {
        pango_layout_set_text(layout, sep, -1);
        pango_layout_get_pixel_size(layout, &sep_w, NULL);
    }

    char mods_copy[192];
    snprintf(mods_copy, sizeof(mods_copy), "%s", st->theme.bar_modules);
    char *tokens[20];
    int nt = 0;
    char *save = NULL;
    for (char *tok = strtok_r(mods_copy, " \t,", &save); tok && nt < 20; tok = strtok_r(NULL, " \t,", &save)) {
        tokens[nt++] = tok;
    }

    bool first_drawn = true;
    for (int i = nt - 1; i >= 0; i--) {
        const char *m = tokens[i];
        char text[64] = {0};
        const char *color = st->theme.fg_dim_hex;
        enum hitbox_action act = ACT_NONE;

        if (strcmp(m, "tray") == 0) {
            int n = cruor_sni_count(st->sni);
            if (n <= 0) continue;
            if (!first_drawn) {
                rx -= 10;
                if (sep[0]) {
                    rx -= sep_w;
                    draw_text_box(cr, layout, sep, rx, 0, st->height, st->theme.border_inactive_hex, NULL);
                    rx -= 10;
                }
            }
            first_drawn = false;
            for (int ti = n - 1; ti >= 0; ti--) {
                const struct cruor_sni_item *it = cruor_sni_get(st->sni, ti);
                if (!it) continue;
                rx -= CRUOR_SNI_ICON_SZ + 2;
                double iy = (st->height - CRUOR_SNI_ICON_SZ) * 0.5;
                if (it->has_icon) {
                    cairo_surface_t *isurf = cairo_image_surface_create_for_data(
                        (unsigned char *)it->icon_argb, CAIRO_FORMAT_ARGB32,
                        CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ * 4);
                    cairo_set_source_surface(cr, isurf, rx, iy);
                    cairo_paint(cr);
                    cairo_surface_destroy(isurf);
                } else {
                    char ch[2] = { (char)toupper((unsigned char)it->label[0]), '\0' };
                    set_hex_src(cr, st->theme.surface_hex, 1.0);
                    cairo_rectangle(cr, rx, iy, CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ);
                    cairo_fill(cr);
                    draw_text_centered(cr, layout, ch[0] ? ch : "?", rx, iy, CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ, st->theme.accent_hex);
                }
                if (st->n_boxes < MAX_HITBOX) {
                    st->boxes[st->n_boxes++] = (struct hitbox){(int)rx, 0, (int)(rx + CRUOR_SNI_ICON_SZ + 2), st->height, ACT_TRAY, ti};
                }
                rx -= 4;
            }
            continue;
        } else if (strcmp(m, "clock") == 0) {
            snprintf(text, sizeof(text), "%s", clock_s);
            color = st->theme.fg_hex;
            act = ACT_CLOCK;
        } else if (strcmp(m, "ram") == 0) {
            snprintf(text, sizeof(text), "%s", ram_s);
        } else if (strcmp(m, "cpu") == 0) {
            if (!st->theme.bar_show_cpu) continue;
            snprintf(text, sizeof(text), "CPU %d%%", st->cpu_pct);
        } else if (strcmp(m, "temp") == 0) {
            if (st->temp_c <= 0) continue;
            snprintf(text, sizeof(text), "%dC", st->temp_c);
            if (st->temp_c >= 80) color = st->theme.accent_hex;
        } else if (strcmp(m, "bat") == 0) {
            if (!st->has_bat) continue;
            snprintf(text, sizeof(text), "BAT %s%d%%", st->bat_charging ? "+" : "", st->bat_pct);
            color = (st->bat_pct <= 15 && !st->bat_charging) ? "#e05555" : st->theme.accent_hex;
        } else if (strcmp(m, "gpu") == 0) {
            if (!st->gpu_ondemand) continue;
            snprintf(text, sizeof(text), "GPU:%s", st->gpu_active ? "ON" : "OFF");
            color = st->gpu_active ? st->theme.fg_hex : st->theme.fg_dim_hex;
            act = ACT_GPU;
        } else if (strcmp(m, "net") == 0 || strcmp(m, "wifi") == 0) {
            if (!st->net_str[0]) continue;
            snprintf(text, sizeof(text), "%s", st->net_str);
            if (strcmp(st->net_str, "OFFLINE") != 0) color = st->theme.fg_hex;
            act = ACT_NET;
        } else if (strcmp(m, "bt") == 0) {
            if (!st->has_bt || !st->bt_str[0]) continue;
            snprintf(text, sizeof(text), "%s", st->bt_str);
            if (strcmp(st->bt_str, "BT") == 0) color = st->theme.fg_hex;
            act = ACT_BT;
        } else if (strcmp(m, "dnd") == 0) {
            if (!st->dnd_active) continue;
            snprintf(text, sizeof(text), "DND");
            color = st->theme.accent_hex;
            act = ACT_DND;
        } else if (strcmp(m, "mpris") == 0) {
            if (!st->mpris_str[0]) continue;
            snprintf(text, sizeof(text), "%s", st->mpris_str);
            color = st->theme.accent_hex;
        } else if (strcmp(m, "kb") == 0) {
            if (!st->kb_tag[0]) continue;
            if (strstr(st->kb_tag, "+C")) {
                char base[16];
                snprintf(base, sizeof(base), "%s", st->kb_tag);
                char *pl = strstr(base, "+C");
                if (pl) *pl = '\0';
                snprintf(text, sizeof(text), "%s CAPS", base);
                color = st->theme.accent_hex;
            } else {
                snprintf(text, sizeof(text), "%s", st->kb_tag);
            }
            act = ACT_KB;
        } else if (strcmp(m, "vol") == 0) {
            if (!st->vol_str[0]) continue;
            snprintf(text, sizeof(text), "%s", st->vol_str);
            if (strcmp(st->vol_str, "MUTED") == 0) color = st->theme.accent_hex;
            act = ACT_VOL;
        } else {
            continue;
        }

        if (!first_drawn) {
            rx -= 12;
            if (sep[0]) {
                rx -= sep_w;
                draw_text_box(cr, layout, sep, rx, 0, st->height, st->theme.border_inactive_hex, NULL);
                rx -= 12;
            }
        }
        first_drawn = false;

        pango_layout_set_text(layout, text, -1);
        pango_layout_get_pixel_size(layout, &rw, NULL);
        rx -= rw;
        if (act == ACT_GPU && st->gpu_active) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, rx - 4, 4, rw + 8, st->height - 8);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, rx - 4, st->height - 3, rw + 8, 2);
            cairo_fill(cr);
        }
        draw_text_box(cr, layout, text, rx, 0, st->height, color, NULL);
        if (act != ACT_NONE && st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){(int)rx - 2, 0, (int)(rx + rw + 2), st->height, act, 0};
        }
    }

    int64_t now_ms = now_mono_ms();
    if (st->osd_until_ms > now_ms && st->osd_label[0]) {
        double ow = 200.0;
        double ox = (st->width - ow) * 0.5;
        if (ox > x + 16 && ox + ow < rx - 16) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, ox, 4, ow, st->height - 8);
            cairo_fill(cr);
            int pct = st->osd_pct < 0 ? 0 : (st->osd_pct > 100 ? 100 : st->osd_pct);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, ox, st->height - 4, ow * ((double)pct / 100.0), 2);
            cairo_fill(cr);
            char obuf[64];
            snprintf(obuf, sizeof(obuf), "%s %d%%", st->osd_label, pct);
            draw_text_centered(cr, layout, obuf, ox, 0, ow, st->height, st->theme.fg_hex);
            return;
        }
    }

    x += 10;
    double avail_w = rx - 14 - x;
    if (st->title[0] && avail_w > 32) {
        int title_w = 0;
        cairo_save(cr);
        cairo_rectangle(cr, x, 0, avail_w, st->height);
        cairo_clip(cr);
        draw_text_box(cr, layout, st->title, x, 0, st->height, st->theme.fg_hex, &title_w);
        cairo_restore(cr);

        double line_w = (double)title_w;
        if (line_w > avail_w) line_w = avail_w;
        if (line_w > 8) {
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, x, st->height - 3, line_w, 2);
            cairo_fill(cr);
        }
    }
}

static void render_vertical(struct bar_state *st, cairo_t *cr, PangoLayout *layout,
                            const char *clock_s, const char *ram_compact) {
    set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
    cairo_rectangle(cr, st->theme.bar_pos == 2 ? st->width - 1 : 0, 0, 1, st->height);
    cairo_fill(cr);

    double y = 10.0;
    int bh = 26;
    int margin = 6;
    double bw = st->width - margin * 2;
    if (bw < 24) bw = 24;

    draw_text_centered(cr, layout, "APPS", margin, y, bw, bh, st->theme.fg_dim_hex);
    if (st->n_boxes < MAX_HITBOX) {
        st->boxes[st->n_boxes++] = (struct hitbox){margin, (int)y, (int)(margin + bw), (int)(y + bh), ACT_APPS, 0};
    }
    y += bh + 10;

    for (int i = 0; i < NUM_WS; i++) {
        char wlabel[8];
        snprintf(wlabel, sizeof(wlabel), "%d", i + 1);
        int wh = 26;
        bool active = (st->cur_ws == i + 1);
        bool occ = ((st->occ_mask & (1u << i)) != 0);
        bool urg = ((st->urgent_mask & (1u << i)) != 0);

        if (active) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, margin, y, bw, wh);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, margin, y, 2, wh);
            cairo_fill(cr);
        } else if (urg) {
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, margin, y + 4, 2, wh - 8);
            cairo_fill(cr);
        } else if (occ) {
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, margin, y + 6, 1, wh - 12);
            cairo_fill(cr);
        }
        draw_text_centered(cr, layout, wlabel, margin, y, bw, wh,
                           active ? st->theme.fg_hex : ((occ || urg) ? st->theme.accent_hex : st->theme.fg_dim_hex));
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){margin, (int)y, (int)(margin + bw), (int)(y + wh), ACT_WS, i + 1};
        }
        y += wh + 4;
    }

    double by = st->height - 24;
    draw_text_centered(cr, layout, clock_s, 0, by, st->width, 18, st->theme.fg_hex);
    by -= 22;

    if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
    draw_text_centered(cr, layout, ram_compact, 2, by, st->width - 4, 16, st->theme.fg_dim_hex);
    by -= 18;
    if (st->theme.bar_show_cpu) {
        char clabel[24];
        snprintf(clabel, sizeof(clabel), "CPU %d%%", st->cpu_pct);
        draw_text_centered(cr, layout, clabel, 2, by, st->width - 4, 16, st->theme.fg_dim_hex);
        by -= 18;
    }
    if (st->temp_c > 0) {
        char tlabel[16];
        snprintf(tlabel, sizeof(tlabel), "%dC", st->temp_c);
        draw_text_centered(cr, layout, tlabel, 2, by, st->width - 4, 16, st->theme.fg_dim_hex);
        by -= 18;
    }
    if (st->has_bat) {
        char bbuf[24];
        snprintf(bbuf, sizeof(bbuf), "%s%d%%", st->bat_charging ? "+" : "", st->bat_pct);
        draw_text_centered(cr, layout, bbuf, 2, by, st->width - 4, 16,
                           (st->bat_pct <= 15 && !st->bat_charging) ? "#e05555" : st->theme.accent_hex);
        by -= 18;
    }
    if (st->vol_str[0]) {
        draw_text_centered(cr, layout, st->vol_str, 2, by, st->width - 4, 16, st->theme.fg_dim_hex);
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){2, (int)by, st->width - 2, (int)(by + 16), ACT_VOL, 0};
        }
        by -= 18;
    }
    if (st->gpu_ondemand) {
        draw_text_centered(cr, layout, st->gpu_active ? "GPU:ON" : "GPU:OFF", 2, by, st->width - 4, 16,
                           st->gpu_active ? st->theme.accent_hex : st->theme.fg_dim_hex);
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){2, (int)by, st->width - 2, (int)(by + 16), ACT_GPU, 0};
        }
        by -= 18;
    }
    if (st->kb_tag[0]) {
        draw_text_centered(cr, layout, st->kb_tag, 2, by, st->width - 4, 16, st->theme.fg_dim_hex);
        if (st->n_boxes < MAX_HITBOX) {
            st->boxes[st->n_boxes++] = (struct hitbox){2, (int)by, st->width - 2, (int)(by + 16), ACT_KB, 0};
        }
    }
    if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
}

static void render_bar(struct bar_state *st, bool force) {
    if (!st->configured || st->width <= 0 || st->height <= 0) return;

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clock_s[32];
    strftime(clock_s, sizeof(clock_s), "%H:%M", &tm_now);

    char ram_s[48];
    read_mem_str(ram_s, sizeof(ram_s), st->theme.bar_pos >= 2);

    bool osd_active = (st->osd_until_ms > now_mono_ms() && st->osd_label[0]);
    char sig[768];
    snprintf(sig, sizeof(sig),
             "%dx%d|%s|%d|%u|%u|%s|%s|%s|%s|%d|%d|%d|%d|%d|%s|%s|%s|%s|%d|%s|%s|%u|%s|%d",
             st->width, st->height, st->theme.name, st->cur_ws, st->occ_mask, st->urgent_mask,
             st->mode_tag, st->kb_tag, st->layout_tag, st->title,
             st->cpu_pct, st->temp_c, st->bat_pct, (int)st->bat_charging, (int)st->gpu_active,
             st->vol_str, st->net_str, st->bt_str, st->mpris_str, (int)st->dnd_active,
             clock_s, ram_s, cruor_sni_rev(st->sni),
             osd_active ? st->osd_label : "", osd_active ? st->osd_pct : -1);
    if (!force && strcmp(sig, st->last_sig) == 0) {
        st->need_redraw = false;
        return;
    }

    struct shm_slot *slot = acquire_slot(st, st->width, st->height);
    if (!slot) return;

    int stride = st->width * 4;
    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        slot->data, CAIRO_FORMAT_ARGB32, st->width, st->height, stride);
    cairo_t *cr = cairo_create(cs);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    set_hex_src(cr, st->theme.bar_bg_hex, 0.96);
    cairo_rectangle(cr, 0, 0, st->width, st->height);
    cairo_fill(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    if (st->font_main) pango_layout_set_font_description(layout, st->font_main);

    st->n_boxes = 0;
    if (st->theme.bar_pos >= 2) {
        render_vertical(st, cr, layout, clock_s, ram_s);
    } else {
        render_horizontal(st, cr, layout, clock_s, ram_s);
    }

    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    slot->busy = true;
    wl_surface_attach(st->surface, slot->buf, 0, 0);
    wl_surface_damage_buffer(st->surface, 0, 0, st->width, st->height);
    wl_surface_commit(st->surface);
    snprintf(st->last_sig, sizeof(st->last_sig), "%s", sig);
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
    st->last_sig[0] = '\0';
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data; (void)ls;
    exit(0);
}

static void close_popup(struct bar_state *st) {
    if (st->pop_layer) {
        zwlr_layer_surface_v1_destroy(st->pop_layer);
        st->pop_layer = NULL;
    }
    if (st->pop_surface) {
        wl_surface_destroy(st->pop_surface);
        st->pop_surface = NULL;
    }
    free_slot(&st->pop_slot);
    st->pop_kind = POPUP_NONE;
    st->pop_configured = false;
    st->pointer_on_pop = false;
    st->n_pop_boxes = 0;
}

static void fetch_audio_items(struct bar_state *st) {
    st->n_audio_items = 0;
    if (!st->have_wpctl) return;
    FILE *p = popen("LC_ALL=C wpctl status 2>/dev/null", "r");
    if (!p) return;
    bool in_audio = false;
    int sec = 0; /* 1=sinks, 2=sources */
    char raw[256];
    while (fgets(raw, sizeof(raw), p) && st->n_audio_items < MAX_POP_ITEMS) {
        if (strstr(raw, "Audio") && raw[0] == 'A') { in_audio = true; continue; }
        if (in_audio && (strncmp(raw, "Video", 5) == 0 || strncmp(raw, "Settings", 8) == 0)) break;
        if (!in_audio) continue;
        if (strstr(raw, "Sinks:")) { sec = 1; continue; }
        if (strstr(raw, "Sources:")) { sec = 2; continue; }
        if (strstr(raw, "Filters:") || strstr(raw, "Streams:")) { sec = 0; continue; }
        if (sec == 0) continue;
        const char *q = raw;
        while (*q && !isdigit((unsigned char)*q) && *q != '*') q++;
        bool is_def = (*q == '*');
        if (is_def) { q++; while (*q == ' ') q++; }
        int id = 0;
        if (sscanf(q, "%d.", &id) != 1 || id <= 0) continue;
        const char *dot = strchr(q, '.');
        if (!dot) continue;
        dot++;
        while (*dot == ' ') dot++;
        char lbl[64];
        snprintf(lbl, sizeof(lbl), "%s", dot);
        char *br = strstr(lbl, " [vol:");
        if (br) *br = '\0';
        size_t len = strlen(lbl);
        while (len > 0 && (lbl[len - 1] == '\n' || lbl[len - 1] == '\r' || lbl[len - 1] == ' ')) lbl[--len] = '\0';
        struct audio_item *ai = &st->audio_items[st->n_audio_items++];
        ai->id = id;
        ai->is_default = is_def;
        ai->is_source = (sec == 2);
        snprintf(ai->label, sizeof(ai->label), "%s", lbl);
    }
    pclose(p);
}

static void render_popup(struct bar_state *st) {
    if (st->pop_kind == POPUP_NONE || !st->pop_configured || st->pop_w <= 0 || st->pop_h <= 0) return;
    if (st->pop_slot.busy) return;
    int stride = st->pop_w * 4;
    size_t sz = (size_t)stride * (size_t)st->pop_h;
    if (st->pop_slot.width != st->pop_w || st->pop_slot.height != st->pop_h || !st->pop_slot.buf) {
        free_slot(&st->pop_slot);
        int fd = create_shm_file(sz);
        if (fd < 0) return;
        void *data = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) { close(fd); return; }
        struct wl_shm_pool *pool = wl_shm_create_pool(st->shm, fd, (int32_t)sz);
        struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, st->pop_w, st->pop_h, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        wl_buffer_add_listener(buf, &buf_listener, &st->pop_slot);
        st->pop_slot.buf = buf;
        st->pop_slot.data = data;
        st->pop_slot.size = sz;
        st->pop_slot.width = st->pop_w;
        st->pop_slot.height = st->pop_h;
    }

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        st->pop_slot.data, CAIRO_FORMAT_ARGB32, st->pop_w, st->pop_h, stride);
    cairo_t *cr = cairo_create(cs);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    set_hex_src(cr, st->theme.bar_bg_hex, 0.98);
    cairo_rectangle(cr, 0, 0, st->pop_w, st->pop_h);
    cairo_fill(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    set_hex_src(cr, st->theme.border_active_hex, 1.0);
    cairo_set_line_width(cr, 2.0);
    cairo_rectangle(cr, 1, 1, st->pop_w - 2, st->pop_h - 2);
    cairo_stroke(cr);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
    st->n_pop_boxes = 0;

    if (st->pop_kind == POPUP_CAL) {
        time_t now = time(NULL);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        char hdr[48];
        strftime(hdr, sizeof(hdr), "%B %Y", &tm_now);
        draw_text_centered(cr, layout, hdr, 0, 8, st->pop_w, 22, st->theme.accent_hex);

        static const char *wd[7] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
        double cw = (double)(st->pop_w - 16) / 7.0;
        for (int i = 0; i < 7; i++) {
            draw_text_centered(cr, layout, wd[i], 8 + i * cw, 34, cw, 18, st->theme.fg_dim_hex);
        }
        struct tm first = tm_now;
        first.tm_mday = 1;
        mktime(&first);
        int start_col = (first.tm_wday + 6) % 7;
        int dim = 31;
        int m = tm_now.tm_mon + 1;
        int y = tm_now.tm_year + 1900;
        if (m == 4 || m == 6 || m == 9 || m == 11) dim = 30;
        else if (m == 2) dim = ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0)) ? 29 : 28;
        int row = 0, col = start_col;
        for (int d = 1; d <= dim; d++) {
            double dx = 8 + col * cw;
            double dy = 56 + row * 22;
            char ds[8];
            snprintf(ds, sizeof(ds), "%d", d);
            if (d == tm_now.tm_mday) {
                set_hex_src(cr, st->theme.accent_hex, 1.0);
                cairo_rectangle(cr, dx + 2, dy + 1, cw - 4, 20);
                cairo_fill(cr);
                draw_text_centered(cr, layout, ds, dx, dy, cw, 22, st->theme.bg_hex);
            } else {
                draw_text_centered(cr, layout, ds, dx, dy, cw, 22, st->theme.fg_hex);
            }
            col++;
            if (col == 7) { col = 0; row++; }
        }
    } else if (st->pop_kind == POPUP_AUDIO) {
        double y = 10;
        bool wrote_sink = false, wrote_src = false;
        for (int i = 0; i < st->n_audio_items; i++) {
            const struct audio_item *ai = &st->audio_items[i];
            if (!ai->is_source && !wrote_sink) {
                draw_text_box(cr, layout, "OUTPUTS", 12, y, 18, st->theme.fg_dim_hex, NULL);
                y += 22;
                wrote_sink = true;
            }
            if (ai->is_source && !wrote_src) {
                y += 4;
                draw_text_box(cr, layout, "INPUTS", 12, y, 18, st->theme.fg_dim_hex, NULL);
                y += 22;
                wrote_src = true;
            }
            if (ai->is_default) {
                set_hex_src(cr, st->theme.surface_hex, 1.0);
                cairo_rectangle(cr, 8, y, st->pop_w - 16, 22);
                cairo_fill(cr);
            }
            char line[80];
            snprintf(line, sizeof(line), "%s %.32s", ai->is_default ? "*" : " ", ai->label);
            draw_text_box(cr, layout, line, 12, y, 22,
                          ai->is_default ? st->theme.accent_hex : st->theme.fg_hex, NULL);
            if (st->n_pop_boxes < MAX_POP_ITEMS) {
                st->pop_boxes[st->n_pop_boxes++] = (struct pop_hitbox){8, (int)y, st->pop_w - 8, (int)(y + 22), ai->id};
            }
            y += 24;
        }
        if (st->n_audio_items == 0) {
            draw_text_centered(cr, layout, "No PipeWire devices", 0, 0, st->pop_w, st->pop_h, st->theme.fg_dim_hex);
        }
    }

    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    st->pop_slot.busy = true;
    wl_surface_attach(st->pop_surface, st->pop_slot.buf, 0, 0);
    wl_surface_damage_buffer(st->pop_surface, 0, 0, st->pop_w, st->pop_h);
    wl_surface_commit(st->pop_surface);
}

static void pop_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                          uint32_t serial, uint32_t w, uint32_t h) {
    struct bar_state *st = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) st->pop_w = (int)w;
    if (h > 0) st->pop_h = (int)h;
    st->pop_configured = true;
    render_popup(st);
}
static void pop_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    close_popup((struct bar_state *)data);
}
static const struct zwlr_layer_surface_v1_listener pop_listener = {
    .configure = pop_configure,
    .closed = pop_closed,
};

static void toggle_popup(struct bar_state *st, enum popup_kind kind) {
    if (st->pop_kind == kind) {
        close_popup(st);
        return;
    }
    close_popup(st);
    st->pop_kind = kind;
    int pw = 236, ph = 200;
    if (kind == POPUP_AUDIO) {
        fetch_audio_items(st);
        pw = 290;
        ph = 68 + st->n_audio_items * 24;
        if (ph < 96) ph = 96;
        if (ph > 340) ph = 340;
    }
    st->pop_w = pw;
    st->pop_h = ph;
    st->pop_surface = wl_compositor_create_surface(st->compositor);
    st->pop_layer = zwlr_layer_shell_v1_get_layer_surface(
        st->layer_shell, st->pop_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "cruorbar-popup");
    zwlr_layer_surface_v1_add_listener(st->pop_layer, &pop_listener, st);
    int thick = desired_bar_thickness(&st->theme) + 6;
    uint32_t anchor;
    int mtop = 0, mright = 0, mbot = 0, mleft = 0;
    if (st->theme.bar_pos == 1) {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        mtop = thick;
        mright = 10;
    } else if (st->theme.bar_pos == 2) {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        mleft = thick;
        mbot = 10;
    } else if (st->theme.bar_pos == 3) {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        mright = thick;
        mbot = 10;
    } else {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        mbot = thick;
        mright = 10;
    }
    zwlr_layer_surface_v1_set_anchor(st->pop_layer, anchor);
    zwlr_layer_surface_v1_set_size(st->pop_layer, (uint32_t)pw, (uint32_t)ph);
    zwlr_layer_surface_v1_set_margin(st->pop_layer, mtop, mright, mbot, mleft);
    zwlr_layer_surface_v1_set_exclusive_zone(st->pop_layer, -1);
    wl_surface_commit(st->pop_surface);
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)serial;
    struct bar_state *st = data;
    st->pointer_on_pop = (st->pop_surface && s == st->pop_surface);
    if (st->pointer_on_pop) {
        st->pop_px = wl_fixed_to_double(x);
        st->pop_py = wl_fixed_to_double(y);
    } else {
        st->px = wl_fixed_to_double(x);
        st->py = wl_fixed_to_double(y);
    }
}
static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)p; (void)serial;
    struct bar_state *st = data;
    if (st->pop_surface && s == st->pop_surface) st->pointer_on_pop = false;
}
static void pointer_motion(void *data, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)t;
    struct bar_state *st = data;
    if (st->pointer_on_pop) {
        st->pop_px = wl_fixed_to_double(x);
        st->pop_py = wl_fixed_to_double(y);
    } else {
        st->px = wl_fixed_to_double(x);
        st->py = wl_fixed_to_double(y);
    }
}
static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
                           uint32_t t, uint32_t btn, uint32_t state) {
    (void)p; (void)serial; (void)t;
    struct bar_state *st = data;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (btn != BTN_LEFT && btn != BTN_RIGHT) return;
    if (st->pointer_on_pop && st->pop_kind != POPUP_NONE) {
        if (st->pop_kind == POPUP_AUDIO && btn == BTN_LEFT) {
            int ix = (int)st->pop_px, iy = (int)st->pop_py;
            for (int i = 0; i < st->n_pop_boxes; i++) {
                const struct pop_hitbox *pb = &st->pop_boxes[i];
                if (ix >= pb->x0 && ix <= pb->x1 && iy >= pb->y0 && iy <= pb->y1 && pb->audio_id > 0) {
                    char cmd[64];
                    snprintf(cmd, sizeof(cmd), "wpctl set-default %d", pb->audio_id);
                    spawn_bg(cmd);
                    close_popup(st);
                    st->need_redraw = true;
                    return;
                }
            }
        }
        close_popup(st);
        return;
    }
    int ix = (int)st->px;
    int iy = (int)st->py;
    for (int i = 0; i < st->n_boxes; i++) {
        const struct hitbox *b = &st->boxes[i];
        if (ix >= b->x0 && ix <= b->x1 && iy >= b->y0 && iy <= b->y1) {
            if (b->act == ACT_TRAY) {
                cruor_sni_activate(st->sni, b->param, ix, iy, btn == BTN_RIGHT);
                break;
            }
            if (b->act == ACT_VOL && btn == BTN_RIGHT) {
                spawn_bg("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle");
                st->need_redraw = true;
                break;
            }
            if (btn != BTN_LEFT) break;
            if (b->act == ACT_APPS) {
                spawn_bg("fuzzel");
            } else if (b->act == ACT_WS) {
                char msg[32];
                snprintf(msg, sizeof(msg), "ws %d\n", b->param);
                ipc_send(st, msg);
            } else if (b->act == ACT_KB) {
                ipc_send(st, "kb_next\n");
            } else if (b->act == ACT_GPU) {
                if (st->gpu_active) {
                    spawn_bg("sh -c 'if doas -n /usr/bin/gpu-off >/dev/null 2>&1; then exit 0; fi; exec foot -e doas /usr/bin/gpu-off'");
                } else {
                    spawn_bg("sh -c 'if doas -n /usr/bin/gpu-on >/dev/null 2>&1; then exit 0; fi; exec foot -e doas /usr/bin/gpu-on'");
                }
            } else if (b->act == ACT_VOL) {
                toggle_popup(st, POPUP_AUDIO);
            } else if (b->act == ACT_CLOCK) {
                toggle_popup(st, POPUP_CAL);
            } else if (b->act == ACT_NET || b->act == ACT_BT) {
                spawn_bg("cruor-menu");
            } else if (b->act == ACT_DND) {
                spawn_bg("makoctl mode -t do-not-disturb");
                st->dnd_active = !st->dnd_active;
                st->need_redraw = true;
            }
            break;
        }
    }
}
static void pointer_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)p; (void)t;
    if (a != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    struct bar_state *st = d;
    double dv = wl_fixed_to_double(v);
    if (dv == 0.0) return;

    int ix = (int)st->px;
    int iy = (int)st->py;
    for (int i = 0; i < st->n_boxes; i++) {
        const struct hitbox *b = &st->boxes[i];
        if (ix >= b->x0 && ix <= b->x1 && iy >= b->y0 && iy <= b->y1) {
            if (b->act == ACT_WS) {
                int target = st->cur_ws + (dv > 0 ? 1 : -1);
                if (target < 1) target = NUM_WS;
                if (target > NUM_WS) target = 1;
                char msg[32];
                snprintf(msg, sizeof(msg), "ws %d\n", target);
                ipc_send(st, msg);
                return;
            } else if (b->act == ACT_VOL) {
                spawn_bg(dv < 0 ? "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%+" : "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-");
                return;
            }
        }
    }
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
    char tmp[512];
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
            st->last_sig[0] = '\0';
            st->need_redraw = true;
        } else if (strncmp(start, "OSD ", 4) == 0) {
            char label[48] = {0};
            int pct = 0;
            if (sscanf(start + 4, "%47s %d", label, &pct) == 2) {
                snprintf(st->osd_label, sizeof(st->osd_label), "%s", label);
                st->osd_pct = pct;
                st->osd_until_ms = now_mono_ms() + 1200;
                st->need_redraw = true;
            }
        } else if (strncmp(start, "STATE ", 6) == 0) {
            int ws = 1;
            unsigned occ = 0, urg = 0;
            char mode[16] = {0}, theme[64] = {0}, kb[16] = {0}, layout[16] = {0}, title[160] = {0};
            int got = sscanf(start, "STATE %d %u %u %15s %63s %15s %15s %159[^\n]",
                             &ws, &occ, &urg, mode, theme, kb, layout, title);
            if (got >= 7) {
                st->cur_ws = ws;
                st->occ_mask = occ;
                st->urgent_mask = urg;
                snprintf(st->mode_tag, sizeof(st->mode_tag), "%s", mode);
                snprintf(st->kb_tag, sizeof(st->kb_tag), "%s", kb);
                snprintf(st->layout_tag, sizeof(st->layout_tag), "%s", layout);
                snprintf(st->title, sizeof(st->title), "%s", got >= 8 ? title : "");
                if (strcmp(theme, st->theme.name) != 0) {
                    cruor_theme_load(&st->theme);
                    apply_layer_layout(st);
                    st->last_sig[0] = '\0';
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
    struct sigaction sc = {0};
    sc.sa_handler = on_sigchld;
    sc.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sc, NULL);

    struct bar_state st = {0};
    st.ipc_fd = -1;
    st.applied_pos = -1;
    st.applied_size = -1;
    st.cur_ws = 1;
    st.have_wpctl = cmd_exists("wpctl");
    st.have_makoctl = cmd_exists("makoctl");
    st.have_playerctl = cmd_exists("playerctl");
    st.have_iwctl = cmd_exists("iwctl");
    st.font_main = pango_font_description_from_string("DejaVu Sans Mono 9.5");
    st.font_small = pango_font_description_from_string("DejaVu Sans Mono 8");
    cruor_theme_load(&st.theme);
    update_cpu_pct(&st);
    update_battery(&st);
    update_temp(&st);
    update_gpu_status(&st);
    update_vol_status(&st);
    update_net_bt_status(&st);
    update_dnd_mpris(&st);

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

    apply_layer_layout(&st);
    wl_display_roundtrip(st.display);

    st.sni = cruor_sni_init();

    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (tfd >= 0) {
        struct itimerspec its = {
            .it_value = {.tv_sec = 2, .tv_nsec = 0},
            .it_interval = {.tv_sec = 2, .tv_nsec = 0},
        };
        timerfd_settime(tfd, 0, &its, NULL);
    }

    ipc_connect(&st, true);
    if (st.need_redraw) render_bar(&st, true);
    wl_display_flush(st.display);

    int wl_fd = wl_display_get_fd(st.display);

    while (1) {
        if (g_chld) {
            g_chld = 0;
            int wstatus = 0;
            pid_t cpid;
            while ((cpid = waitpid(-1, &wstatus, WNOHANG)) > 0) {
                if (st.sni) cruor_sni_on_child(st.sni, cpid, wstatus);
            }
        }
        if (g_reload) {
            g_reload = 0;
            cruor_theme_load(&st.theme);
            apply_layer_layout(&st);
            st.last_sig[0] = '\0';
            st.need_redraw = true;
        }
        if (st.osd_until_ms > 0 && now_mono_ms() >= st.osd_until_ms) {
            st.osd_until_ms = 0;
            st.need_redraw = true;
        }
        if (st.need_redraw) render_bar(&st, false);
        wl_display_flush(st.display);

        struct pollfd fds[5];
        int nfds = 0;
        int wl_idx = nfds++;
        fds[wl_idx] = (struct pollfd){.fd = wl_fd, .events = POLLIN};
        int t_idx = -1;
        if (tfd >= 0) {
            t_idx = nfds++;
            fds[t_idx] = (struct pollfd){.fd = tfd, .events = POLLIN};
        }
        int ipc_idx = -1;
        if (st.ipc_fd >= 0) {
            ipc_idx = nfds++;
            fds[ipc_idx] = (struct pollfd){.fd = st.ipc_fd, .events = POLLIN};
        }
        int sni_idx = -1;
        int sni_fd = cruor_sni_fd(st.sni);
        if (sni_fd >= 0) {
            sni_idx = nfds++;
            fds[sni_idx] = (struct pollfd){.fd = sni_fd, .events = POLLIN};
        }
        int menu_idx = -1;
        int menu_fd = cruor_sni_menu_fd(st.sni);
        if (menu_fd >= 0) {
            menu_idx = nfds++;
            fds[menu_idx] = (struct pollfd){.fd = menu_fd, .events = POLLIN | POLLHUP | POLLERR};
        }

        int timeout = (st.osd_until_ms > 0) ? 250 : 2000;
        int rc = poll(fds, (nfds_t)nfds, timeout);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[wl_idx].revents & POLLIN) {
            if (wl_display_dispatch(st.display) < 0) break;
        } else {
            wl_display_dispatch_pending(st.display);
        }
        if (t_idx >= 0 && (fds[t_idx].revents & POLLIN)) {
            uint64_t exp = 0;
            while (read(tfd, &exp, sizeof(exp)) > 0) {}
            st.tick++;
            update_cpu_pct(&st);
            update_battery(&st);
            update_temp(&st);
            update_gpu_status(&st);
            update_vol_status(&st);
            if ((st.tick % 2) == 0) update_dnd_mpris(&st);
            if ((st.tick % 3) == 0) update_net_bt_status(&st);
            st.need_redraw = true;
        }
        if (ipc_idx >= 0 && (fds[ipc_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            process_ipc(&st);
        }
        if (sni_idx >= 0 && (fds[sni_idx].revents & POLLIN)) {
            if (cruor_sni_dispatch(st.sni)) st.need_redraw = true;
        }
        if (menu_idx >= 0 && (fds[menu_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            cruor_sni_menu_dispatch(st.sni);
        }
        if (st.ipc_fd < 0) ipc_connect(&st, false);
    }

    close_popup(&st);
    cruor_sni_destroy(st.sni);
    free_slot(&st.slots[0]);
    free_slot(&st.slots[1]);
    if (st.font_main) pango_font_description_free(st.font_main);
    if (st.font_small) pango_font_description_free(st.font_small);
    if (tfd >= 0) close(tfd);
    return 0;
}
