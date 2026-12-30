#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "cruorbar_sni.h"
#include "theme.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <cairo/cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <locale.h>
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
#define MAX_HITBOX 96
#define MAX_TASKS 24
#define MAX_POP_ITEMS 48
#define MAX_OUTPUTS 16
#define ASYNC_TIMEOUT_MS 1500
#define SCROLL_THRESHOLD 15.0

#define ACT_CAL_PREV 9001
#define ACT_CAL_NEXT 9002
#define ACT_VOL_DOWN 9003
#define ACT_VOL_UP   9004
#define ACT_VOL_MUTE 9005

enum popup_kind {
    POPUP_NONE = 0,
    POPUP_CAL,
    POPUP_AUDIO,
};

enum async_cmd_id {
    CMD_VOL = 0,
    CMD_VOL_ACT,
    CMD_AUDIO_LIST,
    CMD_DND,
    CMD_MPRIS_STATUS,
    CMD_MPRIS_TITLE,
    CMD_WIFI_SSID,
    CMD_COUNT,
};

struct audio_item {
    int id;
    bool is_default;
    bool is_source;
    char label[96];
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
    ACT_VOL,
    ACT_NET,
    ACT_BT,
    ACT_DND,
    ACT_TRAY,
    ACT_CLOCK,
    ACT_MIN,
    ACT_TASK,
};

struct task_item {
    int idx;
    bool focused;
    bool minimized;
    char app[64];
    char title[192];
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

struct async_cmd {
    pid_t pid;
    int fd;
    int64_t start_ms;
    char *buf;
    size_t cap;
    size_t len;
    bool active;
    bool eof;
    bool exited;
    bool rerun;
    int status;
    char vol_queue[8][8][32];
    int vol_q_argc[8];
    int vol_q_head;
    int vol_q_tail;
};

struct bar_output {
    struct bar_state *st;
    uint32_t global_name;
    struct wl_output *wl_output;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct shm_slot slots[2];
    int width, height;
    int out_x, out_y, out_w, out_h;
    int scale;
    char out_name[64];
    bool has_outstate;
    int cur_ws;
    unsigned occ_mask;
    unsigned urgent_mask;
    char mode_tag[16];
    char layout_tag[16];
    char title[160];
    int min_count;
    int win_count;
    struct task_item tasks[MAX_TASKS];
    int n_tasks;
    struct task_item pending_tasks[MAX_TASKS];
    int n_pending_tasks;
    bool in_tasks;
    int applied_pos;
    int applied_size;
    bool configured;
    bool need_redraw;
    char last_sig[2048];
    struct hitbox boxes[MAX_HITBOX];
    int n_boxes;
    double px, py;
};

struct bar_state {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wp_viewporter *viewporter;

    struct bar_output *outputs[MAX_OUTPUTS];
    int n_outputs;
    struct bar_output *pointer_output;

    struct shm_slot pop_slot;
    struct wl_surface *pop_surface;
    struct zwlr_layer_surface_v1 *pop_layer;
    struct shm_slot pop_bg_slot;
    struct wl_surface *pop_bg_surface;
    struct zwlr_layer_surface_v1 *pop_bg_layer;
    struct wp_viewport *pop_bg_viewport;
    int pop_bg_w, pop_bg_h;
    bool pop_bg_configured;
    struct shm_slot tip_slot;
    struct wl_surface *tip_surface;
    struct zwlr_layer_surface_v1 *tip_layer;
    struct bar_output *tip_output;
    int tip_w, tip_h;
    int tip_anchor_x, tip_anchor_y;
    bool tip_configured;
    bool tip_is_task;
    struct bar_output *pop_output;
    enum popup_kind pop_kind;
    int pop_w, pop_h;
    int pop_anchor_x0, pop_anchor_x1, pop_anchor_y0, pop_anchor_y1;
    bool pop_configured;
    bool pop_need_redraw;
    bool pop_has_kb;
    bool pop_loading;
    bool pointer_on_pop;
    double pop_px, pop_py;
    int audio_scroll;
    int cal_month_offset;
    struct audio_item audio_items[MAX_POP_ITEMS];
    int n_audio_items;
    bool audio_is_dummy;
    struct pop_hitbox pop_boxes[MAX_POP_ITEMS];
    int n_pop_boxes;

    double scroll_acc;
    int scroll_dir;
    double pending_scroll_dv;
    int pending_axis_discrete;
    bool pending_has_axis;

    PangoFontDescription *font_main;
    PangoFontDescription *font_small;
    struct cruor_sni *sni;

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

    int bat_pct;
    bool bat_charging;
    bool has_bat;

    char temp_path[320];
    int temp_c;

    char vol_str[24];
    char net_str[64];
    char net_base[32];
    char net_iface[64];
    char wifi_iface[64];
    char wifi_ssid[48];
    unsigned long long prev_rx, prev_tx;
    unsigned long long last_rx_bps, last_tx_bps;
    int64_t prev_net_ms;
    char bt_str[16];
    bool has_bt;
    bool dnd_active;
    char mpris_str[48];
    bool have_wpctl;
    bool have_makoctl;
    bool have_playerctl;
    bool have_iwctl;
    char hover_tooltip[200];
    struct bar_output *hover_output;
    int hover_anchor_x;
    int hover_anchor_y;
    bool audio_ready_seen;
    unsigned audio_retry_ticks;
    unsigned tick;

    struct async_cmd cmds[CMD_COUNT];
    char cmd_buf_vol[256];
    char cmd_buf_vol_act[128];
    char cmd_buf_audio[32768];
    char cmd_buf_dnd[256];
    char cmd_buf_mpris_s[128];
    char cmd_buf_mpris_t[256];
    char cmd_buf_wifi[4096];

    struct cruor_theme theme;

    int ipc_fd;
    int64_t last_ipc_try_ms;
    char ipc_buf[1024];
    size_t ipc_len;
    bool ipc_discard;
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

static void set_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0) fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

static void close_extra_fds(void) {
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 256) max_fd = 256;
    if (max_fd > 4096) max_fd = 4096;
    for (int fd = 3; fd < (int)max_fd; fd++) {
        close(fd);
    }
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

static void spawn_argv(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        close_extra_fds();
        execvp(argv[0], argv);
        _exit(127);
    }
}

static void mark_all_dirty(struct bar_state *st, bool clear_sig) {
    for (int i = 0; i < st->n_outputs; i++) {
        if (clear_sig) st->outputs[i]->last_sig[0] = '\0';
        st->outputs[i]->need_redraw = true;
    }
}

static void trim_right(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

static void utf8_copy_chars(char *dst, size_t cap, const char *src, size_t max_chars) {
    if (!cap) return;
    dst[0] = '\0';
    if (!src) return;
    size_t di = 0, si = 0, chars = 0;
    while (src[si] && chars < max_chars) {
        unsigned char c = (unsigned char)src[si];
        size_t n = 1;
        if ((c & 0x80) == 0) n = 1;
        else if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        for (size_t k = 1; k < n; k++) {
            if ((src[si + k] & 0xC0) != 0x80) { n = k; break; }
        }
        if (di + n >= cap) break;
        memcpy(dst + di, src + si, n);
        di += n;
        si += n;
        chars++;
    }
    dst[di] = '\0';
}

static void async_cmd_cancel(struct async_cmd *c) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    if (c->pid > 0) {
        kill(c->pid, SIGKILL);
        c->pid = -1;
    }
    c->active = false;
    c->eof = false;
    c->exited = false;
    c->rerun = false;
    c->vol_q_head = 0;
    c->vol_q_tail = 0;
    c->status = 0;
    c->len = 0;
}

static void async_cmd_start(struct bar_state *st, enum async_cmd_id id, char *const argv[]) {
    struct async_cmd *c = &st->cmds[id];
    if (c->active) {
        if (id == CMD_VOL_ACT) {
            int next = (c->vol_q_tail + 1) & 7;
            if (next != c->vol_q_head) {
                int ai = 0;
                while (ai < 7 && argv[ai]) {
                    snprintf(c->vol_queue[c->vol_q_tail][ai], sizeof(c->vol_queue[0][0]), "%s", argv[ai]);
                    ai++;
                }
                c->vol_q_argc[c->vol_q_tail] = ai;
                c->vol_q_tail = next;
            }
        } else if (id == CMD_VOL || id == CMD_AUDIO_LIST) {
            c->rerun = true;
        }
        return;
    }

    int pfd[2];
    if (pipe2(pfd, O_NONBLOCK | O_CLOEXEC) < 0) return;

    pid_t p = fork();
    if (p < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2 && dn != pfd[1]) close(dn);
        }
        dup2(pfd[1], STDOUT_FILENO);
        if (pfd[1] != STDOUT_FILENO) close(pfd[1]);
        close(pfd[0]);
        close_extra_fds();
        setenv("LC_ALL", "C", 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    c->pid = p;
    c->fd = pfd[0];
    c->start_ms = now_mono_ms();
    c->len = 0;
    if (c->cap > 0) c->buf[0] = '\0';
    c->active = true;
    c->eof = false;
    c->exited = false;
    c->status = 0;
}

static void render_popup(struct bar_state *st);

static void trigger_vol_status(struct bar_state *st);

static bool is_dummy_audio_label(const char *lbl) {
    return strstr(lbl, "Dummy Output") != NULL ||
           strstr(lbl, "Холостой выход") != NULL ||
           strstr(lbl, "Null Output") != NULL ||
           strstr(lbl, "auto_null") != NULL;
}

static bool is_ru_locale(void) {
    const char *loc = setlocale(LC_TIME, NULL);
    if (!loc || !*loc) loc = getenv("LC_ALL");
    if (!loc || !*loc) loc = getenv("LANG");
    return loc && strncmp(loc, "ru", 2) == 0;
}

static void capitalize_utf8_first(char *s) {
    if (!s || !*s) return;
    gunichar ch = g_utf8_get_char(s);
    gunichar up = g_unichar_toupper(ch);
    if (up == ch) return;
    const char *next = g_utf8_next_char(s);
    char up_buf[8];
    int ulen = g_unichar_to_utf8(up, up_buf);
    size_t tail_len = strlen(next);
    if ((size_t)ulen + tail_len < 63) {
        memmove(s + ulen, next, tail_len + 1);
        memcpy(s, up_buf, (size_t)ulen);
    }
}

static void parse_audio_list(struct bar_state *st, const char *data) {
    st->n_audio_items = 0;
    st->audio_is_dummy = false;
    bool saw_real_sink = false;
    bool saw_dummy_sink = false;
    bool in_audio = false;
    int sec = 0;
    const char *p = data;
    while (*p && st->n_audio_items < MAX_POP_ITEMS) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        char raw[256];
        if (llen >= sizeof(raw)) llen = sizeof(raw) - 1;
        memcpy(raw, p, llen);
        raw[llen] = '\0';
        p = nl ? nl + 1 : p + llen;

        const char *t = raw;
        while (*t == ' ' || *t == '\t') t++;
        if (strncmp(t, "Audio", 5) == 0 && (t[5] == '\0' || t[5] == '\n' || t[5] == '\r' || t[5] == ' ')) {
            in_audio = true;
            continue;
        }
        if (in_audio && (strncmp(t, "Video", 5) == 0 || strncmp(t, "Settings", 8) == 0)) break;
        if (!in_audio) continue;

        if (strstr(raw, "Sinks:")) { sec = 1; continue; }
        if (strstr(raw, "Sources:")) { sec = 2; continue; }
        if (strstr(raw, "Filters:") || strstr(raw, "Streams:")) { sec = 0; continue; }
        if (sec == 0) continue;

        const unsigned char *q = (const unsigned char *)raw;
        while (*q && !isdigit(*q) && *q != '*') q++;
        if (!*q) continue;
        bool is_def = (*q == '*');
        if (is_def) {
            q++;
            while (*q == ' ' || *q == '\t') q++;
        }
        int id = 0;
        if (sscanf((const char *)q, "%d.", &id) != 1 || id <= 0) continue;
        const char *dot = strchr((const char *)q, '.');
        if (!dot) continue;
        dot++;
        while (*dot == ' ' || *dot == '\t') dot++;
        char lbl[128];
        snprintf(lbl, sizeof(lbl), "%s", dot);
        char *br = strstr(lbl, " [vol:");
        if (br) *br = '\0';
        trim_right(lbl);
        if (!lbl[0]) continue;
        struct audio_item *ai = &st->audio_items[st->n_audio_items++];
        ai->id = id;
        ai->is_default = is_def;
        ai->is_source = (sec == 2);
        size_t lbllen = strlen(lbl);
        size_t cap = sizeof(ai->label) - 1;
        if (lbllen > cap) {
            lbllen = cap;
            while (lbllen > 0 && ((unsigned char)lbl[lbllen] & 0xC0) == 0x80) lbllen--;
        }
        memcpy(ai->label, lbl, lbllen);
        ai->label[lbllen] = '\0';
        if (sec == 1) {
            if (is_dummy_audio_label(lbl)) saw_dummy_sink = true;
            else saw_real_sink = true;
        }
    }
    st->audio_is_dummy = (saw_dummy_sink && !saw_real_sink);
    if (st->audio_scroll >= st->n_audio_items) st->audio_scroll = 0;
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

static void rebuild_net_str(struct bar_state *st, unsigned long long rx_bps, unsigned long long tx_bps) {
    if (!st->net_base[0]) {
        snprintf(st->net_str, sizeof(st->net_str), "OFFLINE");
        return;
    }
    if (strncmp(st->net_base, "WIFI", 4) == 0 && st->wifi_ssid[0]) {
        char ssid_short[48];
        utf8_copy_chars(ssid_short, sizeof(ssid_short), st->wifi_ssid, 14);
        snprintf(st->net_str, sizeof(st->net_str), "WIFI %s", ssid_short);
    } else {
        snprintf(st->net_str, sizeof(st->net_str), "%s", st->net_base);
    }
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

static void async_cmd_finish(struct bar_state *st, enum async_cmd_id id, bool ok) {
    struct async_cmd *c = &st->cmds[id];
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->active = false;
    c->buf[c->len] = '\0';

    if (!ok) {
        if (id == CMD_AUDIO_LIST && st->pop_kind == POPUP_AUDIO) {
            st->pop_loading = false;
            int nh = 64;
            if (st->pop_layer && st->pop_surface && st->pop_h != nh) {
                st->pop_h = nh;
                zwlr_layer_surface_v1_set_size(st->pop_layer, (uint32_t)st->pop_w, (uint32_t)st->pop_h);
                wl_surface_commit(st->pop_surface);
            }
            render_popup(st);
        }
        return;
    }

    char *nl;
    switch (id) {
    case CMD_VOL: {
        bool want_rerun = c->rerun;
        c->rerun = false;
        nl = strchr(c->buf, '\n');
        if (nl) *nl = '\0';
        double vol = 0.0;
        if (st->audio_is_dummy) {
            if (st->audio_ready_seen || st->tick >= 5) {
                snprintf(st->vol_str, sizeof(st->vol_str), "NO AUDIO");
            } else {
                st->vol_str[0] = '\0';
            }
        } else if (sscanf(c->buf, "Volume: %lf", &vol) == 1) {
            st->audio_ready_seen = true;
            int pct = (int)(vol * 100.0 + 0.5);
            if (pct < 0) pct = 0;
            if (pct > 150) pct = 150;
            if (strstr(c->buf, "[MUTED]")) {
                snprintf(st->vol_str, sizeof(st->vol_str), "MUTED");
            } else {
                snprintf(st->vol_str, sizeof(st->vol_str), "VOL %d%%", pct);
            }
        } else {
            st->vol_str[0] = '\0';
        }
        mark_all_dirty(st, false);
        if (st->pop_kind == POPUP_AUDIO) render_popup(st);
        if (want_rerun) trigger_vol_status(st);
        break;
    }
    case CMD_VOL_ACT:
        if (c->vol_q_head != c->vol_q_tail) {
            int idx = c->vol_q_head;
            c->vol_q_head = (c->vol_q_head + 1) & 7;
            char *next_argv[8] = {0};
            for (int ai = 0; ai < c->vol_q_argc[idx] && ai < 7; ai++) {
                next_argv[ai] = c->vol_queue[idx][ai];
            }
            async_cmd_start(st, CMD_VOL_ACT, next_argv);
        } else {
            trigger_vol_status(st);
            if (st->have_wpctl) {
                char *argv[] = {"wpctl", "status", NULL};
                async_cmd_start(st, CMD_AUDIO_LIST, argv);
            }
        }
        break;
    case CMD_AUDIO_LIST: {
        bool want_rerun = c->rerun;
        c->rerun = false;
        parse_audio_list(st, c->buf);
        st->pop_loading = false;
        if (st->audio_is_dummy) {
            if (st->audio_ready_seen || st->tick >= 5) {
                snprintf(st->vol_str, sizeof(st->vol_str), "NO AUDIO");
            }
            mark_all_dirty(st, false);
        } else {
            if (st->n_audio_items > 0) st->audio_ready_seen = true;
            if (!st->vol_str[0] || strcmp(st->vol_str, "NO AUDIO") == 0) {
                trigger_vol_status(st);
            }
        }
        if (st->pop_kind == POPUP_AUDIO) {
            int nh = 146;
            if (st->n_audio_items > 0) {
                bool has_sink = false, has_src = false;
                for (int i = 0; i < st->n_audio_items; i++) {
                    if (st->audio_items[i].is_source) has_src = true;
                    else has_sink = true;
                }
                nh = 10 + (has_sink ? 22 : 0) + (has_src ? 22 : 0) + ((has_sink && has_src) ? 4 : 0) + st->n_audio_items * 24 + 8 + 34;
                if (nh < 146) nh = 146;
                if (nh > 356) nh = 356;
            }
            if (st->pop_layer && st->pop_surface && st->pop_h != nh) {
                st->pop_h = nh;
                if (st->theme.bar_pos >= 2) {
                    int thick = (st->theme.bar_size > 0 ? st->theme.bar_size : 68) + 6;
                    int out_h = (st->pop_output && st->pop_output->height > 0) ? st->pop_output->height : 1080;
                    int want_b = out_h - st->pop_anchor_y1;
                    if (want_b < 8) want_b = 8;
                    if (want_b > out_h - nh - 8) want_b = (out_h > nh + 16) ? (out_h - nh - 8) : 8;
                    zwlr_layer_surface_v1_set_margin(
                        st->pop_layer, 0,
                        st->theme.bar_pos == 3 ? thick : 0,
                        want_b,
                        st->theme.bar_pos == 2 ? thick : 0);
                }
                zwlr_layer_surface_v1_set_size(st->pop_layer, (uint32_t)st->pop_w, (uint32_t)st->pop_h);
                wl_surface_commit(st->pop_surface);
            } else {
                render_popup(st);
            }
        }
        if (want_rerun && st->have_wpctl) {
            char *argv[] = {"wpctl", "status", NULL};
            async_cmd_start(st, CMD_AUDIO_LIST, argv);
        }
        break;
    }
    case CMD_DND:
        st->dnd_active = (strstr(c->buf, "do-not-disturb") != NULL);
        mark_all_dirty(st, false);
        break;
    case CMD_MPRIS_STATUS:
        nl = strchr(c->buf, '\n');
        if (nl) *nl = '\0';
        trim_right(c->buf);
        if (strcmp(c->buf, "Playing") == 0 && st->have_playerctl) {
            char *argv[] = {"playerctl", "metadata", "--format", "{{title}}", NULL};
            async_cmd_start(st, CMD_MPRIS_TITLE, argv);
        } else if (st->mpris_str[0]) {
            st->mpris_str[0] = '\0';
            mark_all_dirty(st, false);
        }
        break;
    case CMD_MPRIS_TITLE:
        nl = strchr(c->buf, '\n');
        if (nl) *nl = '\0';
        trim_right(c->buf);
        if (c->buf[0]) {
            char ts[44];
            utf8_copy_chars(ts, sizeof(ts), c->buf, 22);
            snprintf(st->mpris_str, sizeof(st->mpris_str), "> %s", ts);
        } else {
            st->mpris_str[0] = '\0';
        }
        mark_all_dirty(st, false);
        break;
    case CMD_WIFI_SSID: {
        st->wifi_ssid[0] = '\0';
        char *line = c->buf;
        while (line && *line) {
            char *end = strchr(line, '\n');
            if (end) *end = '\0';
            char *cn = strstr(line, "Connected network");
            if (cn) {
                cn += strlen("Connected network");
                while (*cn == ' ' || *cn == '\t') cn++;
                trim_right(cn);
                if (*cn) utf8_copy_chars(st->wifi_ssid, sizeof(st->wifi_ssid), cn, 32);
                break;
            }
            line = end ? end + 1 : NULL;
        }
        rebuild_net_str(st, st->last_rx_bps, st->last_tx_bps);
        mark_all_dirty(st, false);
        break;
    }
    default:
        break;
    }
}

static void async_cmd_maybe_finish(struct bar_state *st, enum async_cmd_id id) {
    struct async_cmd *c = &st->cmds[id];
    if (!c->active || !c->eof || !c->exited) return;
    bool ok = (WIFEXITED(c->status) && WEXITSTATUS(c->status) == 0);
    async_cmd_finish(st, id, ok);
}

static void async_cmd_drain(struct bar_state *st, enum async_cmd_id id) {
    struct async_cmd *c = &st->cmds[id];
    if (!c->active || c->fd < 0) return;
    while (1) {
        size_t avail = c->cap - 1 - c->len;
        char sink[256];
        ssize_t n = avail > 0 ? read(c->fd, c->buf + c->len, avail) : read(c->fd, sink, sizeof(sink));
        if (n > 0) {
            if (avail > 0) c->len += (size_t)n;
            continue;
        }
        if (n == 0) {
            close(c->fd);
            c->fd = -1;
            c->eof = true;
            async_cmd_maybe_finish(st, id);
            return;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        if (errno == EINTR) continue;
        close(c->fd);
        c->fd = -1;
        c->eof = true;
        if (c->pid > 0) {
            kill(c->pid, SIGTERM);
            c->pid = -1;
            c->exited = true;
        }
        async_cmd_finish(st, id, false);
        return;
    }
}

static void async_cmds_check_timeout(struct bar_state *st) {
    int64_t now = now_mono_ms();
    for (int i = 0; i < CMD_COUNT; i++) {
        struct async_cmd *c = &st->cmds[i];
        if (!c->active) continue;
        if (now - c->start_ms >= ASYNC_TIMEOUT_MS) {
            async_cmd_cancel(c);
            if (i == CMD_AUDIO_LIST && st->pop_kind == POPUP_AUDIO) {
                st->pop_loading = false;
                render_popup(st);
            }
        }
    }
}

static int create_shm_file(size_t size) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) dir = "/tmp";
    char tmpl[256];
    snprintf(tmpl, sizeof(tmpl), "%s/cruorbar-shm-XXXXXX", dir);
    int fd = mkostemp(tmpl, O_CLOEXEC);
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

static struct shm_slot *acquire_slot(struct bar_state *st, struct shm_slot slots[2], int w, int h) {
    int stride = w * 4;
    size_t size = (size_t)stride * (size_t)h;
    struct shm_slot *slot = NULL;
    for (int i = 0; i < 2; i++) {
        if (!slots[i].busy) {
            slot = &slots[i];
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
        if (!pool) {
            munmap(data, size);
            close(fd);
            return NULL;
        }
        struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        if (!buf) {
            munmap(data, size);
            return NULL;
        }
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
    struct sockaddr_un addr = {0};
    size_t slen = strlen(sock);
    if (slen == 0 || slen >= sizeof(addr.sun_path)) return;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock, slen + 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        st->ipc_fd = fd;
        st->ipc_len = 0;
        st->ipc_discard = false;
    } else {
        close(fd);
    }
}

static void ipc_send(struct bar_state *st, const char *msg) {
    if (st->ipc_fd < 0) ipc_connect(st, true);
    if (st->ipc_fd < 0) return;
    size_t len = strlen(msg);
    if (send(st->ipc_fd, msg, len, MSG_NOSIGNAL) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        close(st->ipc_fd);
        st->ipc_fd = -1;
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
        snprintf(out, cap, "%.1f/%.0fG", (double)used_mb / 1024.0, (double)total_mb / 1024.0);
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

static unsigned long long read_ull_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    unsigned long long v = 0;
    if (fscanf(f, "%llu", &v) != 1) v = 0;
    fclose(f);
    return v;
}

static void update_battery(struct bar_state *st) {
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) {
        st->has_bat = false;
        return;
    }
    unsigned long long sum_now = 0, sum_full = 0;
    int cap_sum = 0, cap_cnt = 0;
    bool any_charging = false, any_found = false, all_full = true;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "BAT", 3) != 0) continue;
        char p[320];
        unsigned long long en = 0, ef = 0;
        snprintf(p, sizeof(p), "/sys/class/power_supply/%s/energy_now", ent->d_name);
        en = read_ull_file(p);
        snprintf(p, sizeof(p), "/sys/class/power_supply/%s/energy_full", ent->d_name);
        ef = read_ull_file(p);
        if (ef == 0) {
            snprintf(p, sizeof(p), "/sys/class/power_supply/%s/charge_now", ent->d_name);
            en = read_ull_file(p);
            snprintf(p, sizeof(p), "/sys/class/power_supply/%s/charge_full", ent->d_name);
            ef = read_ull_file(p);
        }
        bool got_this = false;
        if (ef > 0) {
            sum_now += en;
            sum_full += ef;
            got_this = true;
        }
        snprintf(p, sizeof(p), "/sys/class/power_supply/%s/capacity", ent->d_name);
        FILE *f = fopen(p, "r");
        if (f) {
            int pct = -1;
            if (fscanf(f, "%d", &pct) == 1 && pct >= 0 && pct <= 100) {
                cap_sum += pct;
                cap_cnt++;
                got_this = true;
            }
            fclose(f);
        }
        if (!got_this) continue;
        any_found = true;
        snprintf(p, sizeof(p), "/sys/class/power_supply/%s/status", ent->d_name);
        f = fopen(p, "r");
        if (f) {
            char sbuf[32] = {0};
            if (fgets(sbuf, sizeof(sbuf), f)) {
                if (strncmp(sbuf, "Charging", 8) == 0) {
                    any_charging = true;
                    all_full = false;
                } else if (strncmp(sbuf, "Full", 4) != 0) {
                    all_full = false;
                }
            }
            fclose(f);
        } else {
            all_full = false;
        }
    }
    closedir(d);

    st->has_bat = any_found;
    if (!any_found) return;
    int pct = 0;
    if (sum_full > 0) {
        pct = (int)((100ULL * sum_now + sum_full / 2) / sum_full);
    } else if (cap_cnt > 0) {
        pct = cap_sum / cap_cnt;
    }
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    st->bat_pct = pct;
    st->bat_charging = any_charging || all_full;
}

static bool probe_hwmon_temp(char *out, size_t cap) {
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return false;
    char fallback[320] = {0};
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "hwmon", 5) != 0) continue;
        char np[320], name[64] = {0};
        snprintf(np, sizeof(np), "/sys/class/hwmon/%s/name", ent->d_name);
        FILE *nf = fopen(np, "r");
        if (!nf) continue;
        bool ok = (fgets(name, sizeof(name), nf) != NULL);
        fclose(nf);
        if (!ok) continue;
        trim_right(name);
        bool preferred = (strcmp(name, "k10temp") == 0 || strcmp(name, "coretemp") == 0 ||
                          strcmp(name, "zenpower") == 0 || strcmp(name, "cpu_thermal") == 0);
        bool alt = (strcmp(name, "acpitz") == 0);
        if (!preferred && !alt) continue;
        for (int i = 1; i <= 8; i++) {
            char tp[320], lp[320], lbl[64] = {0};
            snprintf(tp, sizeof(tp), "/sys/class/hwmon/%s/temp%d_input", ent->d_name, i);
            if (access(tp, R_OK) != 0) continue;
            snprintf(lp, sizeof(lp), "/sys/class/hwmon/%s/temp%d_label", ent->d_name, i);
            FILE *lf = fopen(lp, "r");
            if (lf) {
                if (fgets(lbl, sizeof(lbl), lf)) trim_right(lbl);
                fclose(lf);
            }
            if (preferred && (lbl[0] == '\0' || strcmp(lbl, "Tctl") == 0 ||
                              strcmp(lbl, "Tdie") == 0 || strstr(lbl, "Package id") != NULL)) {
                snprintf(out, cap, "%s", tp);
                closedir(d);
                return true;
            }
            if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", tp);
        }
    }
    closedir(d);
    if (fallback[0]) {
        snprintf(out, cap, "%s", fallback);
        return true;
    }
    return false;
}

static void probe_temp_path(struct bar_state *st) {
    st->temp_path[0] = '\0';
    if (probe_hwmon_temp(st->temp_path, sizeof(st->temp_path))) return;
    DIR *d = opendir("/sys/class/thermal");
    if (!d) return;
    struct dirent *ent;
    char fallback[320] = {0};
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "thermal_zone", 12) != 0) continue;
        char tp[320], ty[64] = {0};
        snprintf(tp, sizeof(tp), "/sys/class/thermal/%s/type", ent->d_name);
        FILE *tf = fopen(tp, "r");
        if (!tf) continue;
        if (fgets(ty, sizeof(ty), tf)) {
            char tpath[320];
            snprintf(tpath, sizeof(tpath), "/sys/class/thermal/%s/temp", ent->d_name);
            if (access(tpath, R_OK) == 0) {
                if (strstr(ty, "x86_pkg_temp") || strstr(ty, "cpu_thermal") || strstr(ty, "k10temp")) {
                    snprintf(st->temp_path, sizeof(st->temp_path), "%s", tpath);
                    fclose(tf);
                    closedir(d);
                    return;
                }
                if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", tpath);
            }
        }
        fclose(tf);
    }
    closedir(d);
    if (fallback[0]) snprintf(st->temp_path, sizeof(st->temp_path), "%s", fallback);
}

static void update_temp(struct bar_state *st) {
    if (!st->temp_path[0]) probe_temp_path(st);
    st->temp_c = 0;
    if (!st->temp_path[0]) return;
    FILE *f = fopen(st->temp_path, "r");
    if (!f) {
        probe_temp_path(st);
        if (!st->temp_path[0]) return;
        f = fopen(st->temp_path, "r");
        if (!f) return;
    }
    long mc = 0;
    if (fscanf(f, "%ld", &mc) == 1 && mc > 0) st->temp_c = (int)(mc / 1000);
    fclose(f);
}

static void trigger_audio_list(struct bar_state *st) {
    if (!st->have_wpctl) return;
    char *argv[] = {"wpctl", "status", NULL};
    async_cmd_start(st, CMD_AUDIO_LIST, argv);
}

static void trigger_vol_status(struct bar_state *st) {
    if (!st->have_wpctl) {
        st->vol_str[0] = '\0';
        return;
    }
    char *argv[] = {"wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@", NULL};
    async_cmd_start(st, CMD_VOL, argv);
}

static void update_net_bt_status(struct bar_state *st) {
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

    st->net_base[0] = '\0';
    if (wifi_iface[0]) {
        snprintf(active_iface, sizeof(active_iface), "%s", wifi_iface);
        snprintf(st->net_base, sizeof(st->net_base), "WIFI");
        bool iface_changed = (strcmp(wifi_iface, st->wifi_iface) != 0);
        if (iface_changed) {
            snprintf(st->wifi_iface, sizeof(st->wifi_iface), "%s", wifi_iface);
            st->wifi_ssid[0] = '\0';
        }
        if (st->have_iwctl && (iface_changed || !st->wifi_ssid[0] || (st->tick % 15) == 0)) {
            char *argv[] = {"iwctl", "station", st->wifi_iface, "show", NULL};
            async_cmd_start(st, CMD_WIFI_SSID, argv);
        }
    } else if (phys_iface[0]) {
        st->wifi_iface[0] = '\0';
        st->wifi_ssid[0] = '\0';
        snprintf(active_iface, sizeof(active_iface), "%s", phys_iface);
        snprintf(st->net_base, sizeof(st->net_base), "ETH %.15s", phys_iface);
    } else if (any_iface[0]) {
        st->wifi_iface[0] = '\0';
        st->wifi_ssid[0] = '\0';
        snprintf(active_iface, sizeof(active_iface), "%s", any_iface);
        snprintf(st->net_base, sizeof(st->net_base), "ETH %.15s", any_iface);
    } else {
        st->wifi_iface[0] = '\0';
        st->wifi_ssid[0] = '\0';
    }

    unsigned long long rx_bps = 0, tx_bps = 0;
    if (active_iface[0]) {
        char rxp[160], txp[160];
        snprintf(rxp, sizeof(rxp), "/sys/class/net/%s/statistics/rx_bytes", active_iface);
        snprintf(txp, sizeof(txp), "/sys/class/net/%s/statistics/tx_bytes", active_iface);
        unsigned long long rx = read_ull_file(rxp);
        unsigned long long tx = read_ull_file(txp);
        int64_t now = now_mono_ms();
        if (strcmp(active_iface, st->net_iface) == 0 && st->prev_net_ms > 0 && now > st->prev_net_ms) {
            double dt = (double)(now - st->prev_net_ms) / 1000.0;
            rx_bps = (rx >= st->prev_rx) ? (unsigned long long)((double)(rx - st->prev_rx) / dt) : 0;
            tx_bps = (tx >= st->prev_tx) ? (unsigned long long)((double)(tx - st->prev_tx) / dt) : 0;
        }
        snprintf(st->net_iface, sizeof(st->net_iface), "%s", active_iface);
        st->prev_rx = rx;
        st->prev_tx = tx;
        st->prev_net_ms = now;
    } else {
        st->net_iface[0] = '\0';
        st->prev_net_ms = 0;
    }
    st->last_rx_bps = rx_bps;
    st->last_tx_bps = tx_bps;
    rebuild_net_str(st, rx_bps, tx_bps);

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
                snprintf(sp, sizeof(sp), "/sys/class/rfkill/%s/hard", ent->d_name);
                f = fopen(sp, "r");
                if (f) {
                    int h = 0;
                    if (fscanf(f, "%d", &h) == 1 && h != 0) blocked = true;
                    fclose(f);
                }
            }
            closedir(rd);
        }
        snprintf(st->bt_str, sizeof(st->bt_str), blocked ? "BT:OFF" : "BT");
    }
}

static void trigger_dnd_mpris(struct bar_state *st) {
    if (st->have_makoctl) {
        char *argv[] = {"makoctl", "mode", NULL};
        async_cmd_start(st, CMD_DND, argv);
    }
    if (st->have_playerctl) {
        char *argv[] = {"playerctl", "status", NULL};
        async_cmd_start(st, CMD_MPRIS_STATUS, argv);
    }
}

static void utf8_first_glyph(const char *src, char out[8]) {
    out[0] = '\0';
    if (!src || !*src) {
        out[0] = '?';
        out[1] = '\0';
        return;
    }
    unsigned char c0 = (unsigned char)src[0];
    if (c0 < 0x80) {
        out[0] = (char)toupper(c0);
        out[1] = '\0';
        return;
    }
    int n = 1;
    if ((c0 & 0xE0) == 0xC0) n = 2;
    else if ((c0 & 0xF0) == 0xE0) n = 3;
    else if ((c0 & 0xF8) == 0xF0) n = 4;
    int i = 0;
    for (; i < n && src[i] != '\0'; i++) out[i] = src[i];
    out[i] = '\0';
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

static void close_popup(struct bar_state *st);
static void destroy_bar_output(struct bar_output *bo);

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h) {
    struct bar_output *bo = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) bo->width = (int)w;
    if (h > 0) bo->height = (int)h;
    bo->configured = true;
    bo->need_redraw = true;
    bo->last_sig[0] = '\0';
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    struct bar_output *bo = data;
    destroy_bar_output(bo);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void apply_layer_layout_out(struct bar_output *bo) {
    struct bar_state *st = bo->st;
    int thick = desired_bar_thickness(&st->theme);
    int pos = st->theme.bar_pos;
    if (bo->layer_surface && bo->applied_pos == pos && bo->applied_size == thick) return;

    if (bo->layer_surface && bo->applied_pos != pos) {
        zwlr_layer_surface_v1_destroy(bo->layer_surface);
        wl_surface_destroy(bo->surface);
        bo->layer_surface = NULL;
        bo->surface = NULL;
    }
    if (!bo->layer_surface) {
        bo->surface = wl_compositor_create_surface(st->compositor);
        bo->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
            st->layer_shell, bo->surface, bo->wl_output,
            ZWLR_LAYER_SHELL_V1_LAYER_TOP, "cruorbar");
        zwlr_layer_surface_v1_add_listener(bo->layer_surface, &layer_listener, bo);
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

    zwlr_layer_surface_v1_set_anchor(bo->layer_surface, anchor);
    zwlr_layer_surface_v1_set_size(bo->layer_surface, w, h);
    zwlr_layer_surface_v1_set_exclusive_zone(bo->layer_surface, thick);
    wl_surface_commit(bo->surface);
    bo->applied_pos = pos;
    bo->applied_size = thick;
    bo->configured = false;
    bo->last_sig[0] = '\0';
}

static void apply_layer_layout_all(struct bar_state *st) {
    for (int i = 0; i < st->n_outputs; i++) {
        apply_layer_layout_out(st->outputs[i]);
    }
}

static void hide_tooltip(struct bar_state *st);
static void show_tooltip(struct bar_state *st, struct bar_output *bo, const char *text, int ax, int ay, bool is_task);

static void destroy_bar_output(struct bar_output *bo) {
    if (!bo) return;
    struct bar_state *st = bo->st;
    if (st->pop_output == bo) close_popup(st);
    if (st->tip_output == bo) hide_tooltip(st);
    if (st->pointer_output == bo) st->pointer_output = NULL;
    if (st->hover_output == bo) {
        st->hover_output = NULL;
        st->hover_tooltip[0] = '\0';
    }
    if (bo->layer_surface) zwlr_layer_surface_v1_destroy(bo->layer_surface);
    if (bo->surface) wl_surface_destroy(bo->surface);
    free_slot(&bo->slots[0]);
    free_slot(&bo->slots[1]);
    if (bo->wl_output) wl_output_destroy(bo->wl_output);
    for (int i = 0; i < st->n_outputs; i++) {
        if (st->outputs[i] == bo) {
            for (int j = i; j < st->n_outputs - 1; j++) {
                st->outputs[j] = st->outputs[j + 1];
            }
            st->n_outputs--;
            break;
        }
    }
    free(bo);
}

static int split_bar_modules(const struct cruor_theme *t, char buf[192], char *tokens[20]) {
    snprintf(buf, 192, "%s", t->bar_modules);
    int nt = 0;
    char *save = NULL;
    for (char *tok = strtok_r(buf, " \t,", &save); tok && nt < 20; tok = strtok_r(NULL, " \t,", &save)) {
        tokens[nt++] = tok;
    }
    return nt;
}

static bool bar_has_module(const struct cruor_theme *t, const char *name) {
    char buf[192];
    char *tokens[20];
    int nt = split_bar_modules(t, buf, tokens);
    for (int i = 0; i < nt; i++) {
        if (strcmp(tokens[i], name) == 0) return true;
        if (strcmp(name, "net") == 0 && strcmp(tokens[i], "wifi") == 0) return true;
    }
    return false;
}

static bool format_module_text(struct bar_output *bo, const char *m, const char *clock_s, const char *ram_s,
                               char text[64], const char **color, enum hitbox_action *act) {
    struct bar_state *st = bo->st;
    text[0] = '\0';
    *color = st->theme.fg_dim_hex;
    *act = ACT_NONE;

    if (strcmp(m, "clock") == 0) {
        snprintf(text, 64, "%s", clock_s);
        *color = st->theme.fg_hex;
        *act = ACT_CLOCK;
    } else if (strcmp(m, "ram") == 0) {
        snprintf(text, 64, "%s", ram_s);
    } else if (strcmp(m, "cpu") == 0) {
        if (!st->theme.bar_show_cpu) return false;
        snprintf(text, 64, "CPU %d%%", st->cpu_pct);
    } else if (strcmp(m, "temp") == 0) {
        if (st->temp_c <= 0) return false;
        snprintf(text, 64, "%dC", st->temp_c);
        if (st->temp_c >= 80) *color = st->theme.accent_hex;
    } else if (strcmp(m, "bat") == 0) {
        if (!st->has_bat) return false;
        snprintf(text, 64, "BAT %s%d%%", st->bat_charging ? "+" : "", st->bat_pct);
        *color = (st->bat_pct <= 15 && !st->bat_charging) ? (st->theme.urgent_hex[0] ? st->theme.urgent_hex : "#e05555") : st->theme.accent_hex;
    } else if (strcmp(m, "net") == 0 || strcmp(m, "wifi") == 0) {
        if (!st->net_str[0]) return false;
        if (is_ru_locale() && strcmp(st->net_str, "OFFLINE") == 0) snprintf(text, 64, "НЕТ СЕТИ");
        else if (is_ru_locale() && strncmp(st->net_str, "ETH", 3) == 0) snprintf(text, 64, "СЕТЬ%s", st->net_str + 3);
        else snprintf(text, 64, "%s", st->net_str);
        if (strcmp(st->net_str, "OFFLINE") != 0) *color = st->theme.fg_hex;
        *act = ACT_NET;
    } else if (strcmp(m, "bt") == 0) {
        if (!st->has_bt || !st->bt_str[0]) return false;
        snprintf(text, 64, "%s", st->bt_str);
        if (strcmp(st->bt_str, "BT") == 0) *color = st->theme.fg_hex;
        *act = ACT_BT;
    } else if (strcmp(m, "dnd") == 0) {
        if (!st->dnd_active) return false;
        snprintf(text, 64, "%s", is_ru_locale() ? "НЕ БЕСП" : "DND ON");
        *color = st->theme.accent_hex;
        *act = ACT_DND;
    } else if (strcmp(m, "mpris") == 0) {
        if (!st->mpris_str[0]) return false;
        snprintf(text, 64, "%s", st->mpris_str);
        *color = st->theme.accent_hex;
    } else if (strcmp(m, "kb") == 0) {
        if (!st->kb_tag[0]) return false;
        if (strstr(st->kb_tag, "+C")) {
            char base[16];
            snprintf(base, sizeof(base), "%s", st->kb_tag);
            char *pl = strstr(base, "+C");
            if (pl) *pl = '\0';
            snprintf(text, 64, "%s CAPS", base);
            *color = st->theme.accent_hex;
        } else {
            snprintf(text, 64, "%s", st->kb_tag);
        }
        *act = ACT_KB;
    } else if (strcmp(m, "vol") == 0) {
        if (!st->vol_str[0]) return false;
        if (is_ru_locale()) {
            if (strcmp(st->vol_str, "MUTED") == 0) snprintf(text, 64, "ТИХО");
            else if (strcmp(st->vol_str, "NO AUDIO") == 0) snprintf(text, 64, "БЕЗ ЗВ");
            else if (strncmp(st->vol_str, "VOL ", 4) == 0) snprintf(text, 64, "ГР. %s", st->vol_str + 4);
            else snprintf(text, 64, "%s", st->vol_str);
        } else {
            snprintf(text, 64, "%s", st->vol_str);
        }
        if (strcmp(st->vol_str, "MUTED") == 0) *color = st->theme.accent_hex;
        *act = ACT_VOL;
    } else {
        return false;
    }
    return text[0] != '\0';
}

static void short_app_label(const char *app, const char *title, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    const char *src = (app && app[0]) ? app : ((title && title[0]) ? title : "");
    while (*src == ' ' || *src == '\t') src++;
    if (!*src) return;
    char tmp[192];
    snprintf(tmp, sizeof(tmp), "%s", src);
    size_t len = strlen(tmp);
    while (len > 0 && (tmp[len - 1] == ' ' || tmp[len - 1] == '\t')) tmp[--len] = '\0';
    const char *p = tmp;
    const char *slash = strrchr(p, '/');
    if (slash && slash[1]) p = slash + 1;
    size_t plen = strlen(p);
    if (plen > 8 && strcmp(p + plen - 8, ".desktop") == 0) {
        tmp[strlen(tmp) - 8] = '\0';
    }
    if (app && app[0]) {
        int dots = 0;
        for (const char *c = p; *c; c++) {
            if (*c == '.') dots++;
        }
        bool rdns = (dots >= 2) ||
                    strncmp(p, "org.", 4) == 0 ||
                    strncmp(p, "com.", 4) == 0 ||
                    strncmp(p, "net.", 4) == 0 ||
                    strncmp(p, "io.", 3) == 0 ||
                    strncmp(p, "dev.", 4) == 0;
        if (rdns) {
            const char *ld = strrchr(p, '.');
            if (ld && ld[1]) p = ld + 1;
        }
    } else {
        const char *dash = strstr(p, " — ");
        if (!dash) dash = strstr(p, " - ");
        if (dash && (size_t)(dash - p) >= 2 && (size_t)(dash - p) < cap) {
            size_t n = (size_t)(dash - p);
            memcpy(out, p, n);
            out[n] = '\0';
            return;
        }
    }
    snprintf(out, cap, "%s", p);
}

static void render_horizontal(struct bar_output *bo, cairo_t *cr, PangoLayout *layout,
                              const char *clock_s, const char *ram_s) {
    struct bar_state *st = bo->st;
    bool is_top = (st->theme.bar_pos == 1);
    set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
    cairo_rectangle(cr, 0, is_top ? bo->height - 1 : 0, bo->width, 1);
    cairo_fill(cr);

    double x = 10.0;
    int tw = 0;

    draw_text_box(cr, layout, is_ru_locale() ? "МЕНЮ" : "APPS", x, 0, bo->height, st->theme.fg_dim_hex, &tw);
    if (bo->n_boxes < MAX_HITBOX) {
        bo->boxes[bo->n_boxes++] = (struct hitbox){(int)(x - 4), 0, (int)(x + tw + 4), bo->height, ACT_APPS, 0};
    }
    x += tw + 14;

    int cur_ws = bo->has_outstate ? bo->cur_ws : st->cur_ws;
    unsigned occ_mask = bo->has_outstate ? bo->occ_mask : st->occ_mask;
    unsigned urg_mask = bo->has_outstate ? bo->urgent_mask : st->urgent_mask;
    const char *title = bo->has_outstate ? bo->title : st->title;
    int ws_bar_y = is_top ? 1 : (bo->height - 3);
    int ws_occ_y = is_top ? 1 : (bo->height - 2);

    for (int i = 0; i < NUM_WS; i++) {
        bool active = (cur_ws == i + 1);
        bool occ = ((occ_mask & (1u << i)) != 0);
        bool urg = ((urg_mask & (1u << i)) != 0);
        if (!st->theme.bar_show_empty_workspaces && !active && !occ && !urg) continue;
        char wlabel[16];
        snprintf(wlabel, sizeof(wlabel), "%d", i + 1);
        int bw = 24;

        if (active) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, x, 4, bw, bo->height - 8);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, x, ws_bar_y, bw, 2);
            cairo_fill(cr);
        } else if (urg) {
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, x, ws_bar_y, bw, 2);
            cairo_fill(cr);
        } else if (occ) {
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, x, ws_occ_y, bw, 1);
            cairo_fill(cr);
        }
        const char *fg = active ? st->theme.fg_hex : ((occ || urg) ? st->theme.accent_hex : st->theme.fg_dim_hex);
        draw_text_centered(cr, layout, wlabel, x, 0, bw, bo->height, fg);
        if (bo->n_boxes < MAX_HITBOX) {
            bo->boxes[bo->n_boxes++] = (struct hitbox){(int)x, 0, (int)(x + bw), bo->height, ACT_WS, i + 1};
        }
        x += bw + 4;
    }

    if (bo->min_count > 0) {
        char mb[16];
        snprintf(mb, sizeof(mb), "+%d", bo->min_count);
        int mw = 0;
        x += 4;
        pango_layout_set_text(layout, mb, -1);
        pango_layout_get_pixel_size(layout, &mw, NULL);
        set_hex_src(cr, st->theme.surface_hex, 1.0);
        cairo_rectangle(cr, x, 5, mw + 10, bo->height - 10);
        cairo_fill(cr);
        draw_text_centered(cr, layout, mb, x, 0, mw + 10, bo->height, st->theme.accent_hex);
        if (bo->n_boxes < MAX_HITBOX) {
            bo->boxes[bo->n_boxes++] = (struct hitbox){(int)x, 0, (int)(x + mw + 10), bo->height, ACT_MIN, 0};
        }
        x += mw + 14;
    }
    double left_limit = x + 10.0;

    int rw = 0;
    double rx = bo->width - 10;
    int sep_w = 0;
    const char *sep = st->theme.bar_sep;
    if (sep[0]) {
        pango_layout_set_text(layout, sep, -1);
        pango_layout_get_pixel_size(layout, &sep_w, NULL);
    }

    char mods_copy[192];
    char *tokens[20];
    int nt = split_bar_modules(&st->theme, mods_copy, tokens);

    bool first_drawn = true;
    for (int i = nt - 1; i >= 0; i--) {
        const char *m = tokens[i];
        if (strcmp(m, "tray") == 0) {
            int n = cruor_sni_count(st->sni);
            if (n <= 0) continue;
            double sep_need = (!first_drawn) ? (sep[0] ? (24.0 + sep_w) : 12.0) : 0.0;
            if (rx - sep_need - (CRUOR_SNI_ICON_SZ + 6) < left_limit) break;
            if (!first_drawn) {
                rx -= 12;
                if (sep[0]) {
                    rx -= sep_w;
                    draw_text_box(cr, layout, sep, rx, 0, bo->height, st->theme.border_inactive_hex, NULL);
                    rx -= 12;
                }
            }
            first_drawn = false;
            for (int ti = n - 1; ti >= 0; ti--) {
                if (rx - (CRUOR_SNI_ICON_SZ + 2) < left_limit) break;
                const struct cruor_sni_item *it = cruor_sni_get(st->sni, ti);
                if (!it) continue;
                rx -= CRUOR_SNI_ICON_SZ + 2;
                double iy = (bo->height - CRUOR_SNI_ICON_SZ) * 0.5;
                if (it->has_icon) {
                    cairo_surface_t *isurf = cairo_image_surface_create_for_data(
                        (unsigned char *)it->icon_argb, CAIRO_FORMAT_ARGB32,
                        CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX * 4);
                    cairo_save(cr);
                    cairo_translate(cr, rx, iy);
                    cairo_scale(cr, (double)CRUOR_SNI_ICON_SZ / (double)CRUOR_SNI_ICON_PX,
                                (double)CRUOR_SNI_ICON_SZ / (double)CRUOR_SNI_ICON_PX);
                    cairo_set_source_surface(cr, isurf, 0, 0);
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                    cairo_paint(cr);
                    cairo_restore(cr);
                    cairo_surface_destroy(isurf);
                } else {
                    char ch[8];
                    utf8_first_glyph(it->label, ch);
                    set_hex_src(cr, st->theme.surface_hex, 1.0);
                    cairo_rectangle(cr, rx, iy, CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ);
                    cairo_fill(cr);
                    draw_text_centered(cr, layout, ch, rx, iy, CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ, st->theme.accent_hex);
                }
                if (bo->n_boxes < MAX_HITBOX) {
                    bo->boxes[bo->n_boxes++] = (struct hitbox){(int)rx, 0, (int)(rx + CRUOR_SNI_ICON_SZ + 2), bo->height, ACT_TRAY, ti};
                }
                rx -= 4;
            }
            continue;
        }

        char text[64];
        const char *color;
        enum hitbox_action act;
        if (!format_module_text(bo, m, clock_s, ram_s, text, &color, &act)) continue;

        pango_layout_set_text(layout, text, -1);
        pango_layout_get_pixel_size(layout, &rw, NULL);
        double sep_need = (!first_drawn) ? (sep[0] ? (24.0 + sep_w) : 12.0) : 0.0;
        if (rx - sep_need - rw < left_limit) break;

        if (!first_drawn) {
            rx -= 12;
            if (sep[0]) {
                rx -= sep_w;
                draw_text_box(cr, layout, sep, rx, 0, bo->height, st->theme.border_inactive_hex, NULL);
                rx -= 12;
            }
        }
        bool was_first = first_drawn;
        first_drawn = false;

        rx -= rw;
        draw_text_box(cr, layout, text, rx, 0, bo->height, color, NULL);
        if (act != ACT_NONE && bo->n_boxes < MAX_HITBOX) {
            int hx1 = was_first ? bo->width : (int)(rx + rw + 4);
            bo->boxes[bo->n_boxes++] = (struct hitbox){(int)rx - 4, 0, hx1, bo->height, act, 0};
        }
    }

    int64_t now_ms = now_mono_ms();
    if (st->osd_until_ms > now_ms && st->osd_label[0]) {
        double max_gap = rx - x - 16.0;
        int pct = st->osd_pct < 0 ? 0 : (st->osd_pct > 100 ? 100 : st->osd_pct);
        if (max_gap >= 84.0) {
            double ow = (max_gap >= 200.0) ? 200.0 : max_gap;
            double ox = x + 8.0 + (max_gap - ow) * 0.5;
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, ox, 3, ow, bo->height - 6);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, ox, bo->height - 6, ow * ((double)pct / 100.0), 3);
            cairo_fill(cr);
            char obuf[64];
            if (ow >= 120.0) snprintf(obuf, sizeof(obuf), "%s %d%%", st->osd_label, pct);
            else snprintf(obuf, sizeof(obuf), "%d%%", pct);
            draw_text_centered(cr, layout, obuf, ox, 0, ow, bo->height - 3, st->theme.fg_hex);
            return;
        }
        int clk_w = 0;
        double right_edge = (double)bo->width;
        if (strstr(st->theme.bar_modules, "clock") != NULL && clock_s[0]) {
            pango_layout_set_text(layout, clock_s, -1);
            pango_layout_get_pixel_size(layout, &clk_w, NULL);
            if (clk_w > 0 && bo->width - x - clk_w - 28 >= 54) {
                right_edge = (double)bo->width - clk_w - 20.0;
            }
        }
        double avail_osd = right_edge - x - 12.0;
        if (avail_osd >= 54.0) {
            int keep_n = 0;
            for (int bi = 0; bi < bo->n_boxes; bi++) {
                if (bo->boxes[bi].x1 <= (int)x || bo->boxes[bi].x0 >= (int)right_edge) {
                    bo->boxes[keep_n++] = bo->boxes[bi];
                }
            }
            bo->n_boxes = keep_n;
            set_hex_src(cr, st->theme.bar_bg_hex, 1.0);
            cairo_rectangle(cr, x, 0, bo->width - x, bo->height);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, x, is_top ? bo->height - 1 : 0, bo->width - x, 1);
            cairo_fill(cr);
            if (right_edge < (double)bo->width && clock_s[0]) {
                double clk_x = (double)bo->width - clk_w - 10.0;
                draw_text_box(cr, layout, clock_s, clk_x, 0, bo->height, st->theme.fg_hex, NULL);
                if (bo->n_boxes < MAX_HITBOX) {
                    bo->boxes[bo->n_boxes++] = (struct hitbox){(int)clk_x - 4, 0, bo->width, bo->height, ACT_CLOCK, 0};
                }
            }
            double ow = (avail_osd >= 180.0) ? 180.0 : avail_osd;
            double ox = x + (right_edge - x - ow) * 0.5;
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, ox, 3, ow, bo->height - 6);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, ox, bo->height - 6, ow * ((double)pct / 100.0), 3);
            cairo_fill(cr);
            char obuf[64];
            if (ow >= 116.0) snprintf(obuf, sizeof(obuf), "%s %d%%", st->osd_label, pct);
            else snprintf(obuf, sizeof(obuf), "%d%%", pct);
            draw_text_centered(cr, layout, obuf, ox, 0, ow, bo->height - 3, st->theme.fg_hex);
            return;
        }
    }

    x += 10;
    double avail_w = rx - 14 - x;
    if (bo->n_tasks > 0 && avail_w > 32) {
        double gap = 4.0;
        double min_w = 48.0;
        int show_n = bo->n_tasks;
        int max_fit = (int)((avail_w + gap) / (min_w + gap));
        if (max_fit < 1) max_fit = 1;
        if (show_n > max_fit) show_n = max_fit;
        double btn_w = (avail_w - gap * (show_n - 1)) / (double)show_n;
        if (btn_w > 168.0) btn_w = 168.0;
        if (btn_w < 28.0) btn_w = 28.0;
        int start_i = 0;
        if (show_n < bo->n_tasks) {
            for (int ti = 0; ti < bo->n_tasks; ti++) {
                if (bo->tasks[ti].focused) {
                    if (ti >= show_n) start_i = ti - show_n + 1;
                    break;
                }
            }
        }
        double bx = x;
        for (int k = 0; k < show_n; k++) {
            const struct task_item *tk = &bo->tasks[start_i + k];
            double by0 = 3.0;
            double bh0 = bo->height - 6.0;
            if (tk->focused) {
                set_hex_src(cr, st->theme.surface_hex, 1.0);
                cairo_rectangle(cr, bx, by0, btn_w, bh0);
                cairo_fill(cr);
                set_hex_src(cr, st->theme.accent_hex, 1.0);
                cairo_rectangle(cr, bx, ws_bar_y, btn_w, 2);
                cairo_fill(cr);
            } else if (tk->minimized) {
                set_hex_src(cr, st->theme.surface_hex, 0.28);
                cairo_rectangle(cr, bx, by0, btn_w, bh0);
                cairo_fill(cr);
                set_hex_src(cr, st->theme.border_inactive_hex, 0.55);
                cairo_set_line_width(cr, 1.0);
                cairo_rectangle(cr, bx + 0.5, by0 + 0.5, btn_w - 1.0, bh0 - 1.0);
                cairo_stroke(cr);
            } else {
                set_hex_src(cr, st->theme.surface_hex, 0.45);
                cairo_rectangle(cr, bx, by0, btn_w, bh0);
                cairo_fill(cr);
                set_hex_src(cr, st->theme.border_inactive_hex, 0.85);
                cairo_rectangle(cr, bx, ws_occ_y, btn_w, 1);
                cairo_fill(cr);
            }
            char short_lbl[64];
            short_app_label(tk->app, tk->title, short_lbl, sizeof(short_lbl));
            double pad_x = (btn_w >= 64.0) ? 8.0 : 4.0;
            double text_w = btn_w - pad_x * 2.0;
            if (text_w > 6.0 && short_lbl[0]) {
                pango_layout_set_width(layout, (int)(text_w * PANGO_SCALE));
                pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                const char *fg_hex = tk->focused ? st->theme.fg_hex :
                                     (tk->minimized ? st->theme.fg_dim_hex : st->theme.fg_hex);
                double alpha = tk->minimized ? 0.58 : (tk->focused ? 1.0 : 0.86);
                cairo_save(cr);
                pango_layout_set_text(layout, short_lbl, -1);
                int lw = 0, lh = 0;
                pango_layout_get_pixel_size(layout, &lw, &lh);
                double tx = bx + pad_x;
                double ty = (bo->height - lh) * 0.5;
                set_hex_src(cr, fg_hex, alpha);
                cairo_move_to(cr, tx, ty);
                pango_cairo_show_layout(cr, layout);
                cairo_restore(cr);
                pango_layout_set_width(layout, -1);
                pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
            }
            if (bo->n_boxes < MAX_HITBOX) {
                bo->boxes[bo->n_boxes++] = (struct hitbox){(int)bx, 0, (int)(bx + btn_w), bo->height, ACT_TASK, tk->idx};
            }
            bx += btn_w + gap;
        }
    } else if (title[0] && avail_w > 32) {
        int title_w = 0;
        pango_layout_set_width(layout, (int)(avail_w * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        draw_text_box(cr, layout, title, x, 0, bo->height, st->theme.fg_hex, &title_w);
        pango_layout_set_width(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);

        double line_w = (double)title_w;
        if (line_w > avail_w) line_w = avail_w;
        if (line_w > 8) {
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, x, ws_bar_y, line_w, 2);
            cairo_fill(cr);
        }
    }
}

static void render_vertical(struct bar_output *bo, cairo_t *cr, PangoLayout *layout,
                            const char *clock_s, const char *ram_compact) {
    struct bar_state *st = bo->st;
    bool is_right = (st->theme.bar_pos == 3);
    set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
    cairo_rectangle(cr, is_right ? 0 : bo->width - 1, 0, 1, bo->height);
    cairo_fill(cr);

    double y = 10.0;
    int bh = 26;
    int pad = 8;
    double inner_w = bo->width - pad * 2;
    if (inner_w < 24) inner_w = 24;

    if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
    draw_text_centered(cr, layout, is_ru_locale() ? "МЕНЮ" : "APPS", 0, y, bo->width, bh, st->theme.fg_dim_hex);
    if (bo->n_boxes < MAX_HITBOX) {
        bo->boxes[bo->n_boxes++] = (struct hitbox){0, (int)y, bo->width, (int)(y + bh), ACT_APPS, 0};
    }
    y += bh + 6;
    set_hex_src(cr, st->theme.border_inactive_hex, 0.7);
    cairo_rectangle(cr, pad + 2, y, inner_w - 4, 1);
    cairo_fill(cr);
    y += 10;

    int cur_ws = bo->has_outstate ? bo->cur_ws : st->cur_ws;
    unsigned occ_mask = bo->has_outstate ? bo->occ_mask : st->occ_mask;
    unsigned urg_mask = bo->has_outstate ? bo->urgent_mask : st->urgent_mask;
    double edge_x = is_right ? (bo->width - 2) : 0;
    double occ_x = is_right ? (bo->width - 2) : 0;

    if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
    for (int i = 0; i < NUM_WS; i++) {
        bool active = (cur_ws == i + 1);
        bool occ = ((occ_mask & (1u << i)) != 0);
        bool urg = ((urg_mask & (1u << i)) != 0);
        if (!st->theme.bar_show_empty_workspaces && !active && !occ && !urg) continue;
        char wlabel[16];
        snprintf(wlabel, sizeof(wlabel), "%d", i + 1);
        int wh = 28;

        if (active) {
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, is_right ? 1 : 0, y, bo->width - 1, wh);
            cairo_fill(cr);
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, edge_x, y, 2, wh);
            cairo_fill(cr);
        } else if (urg) {
            set_hex_src(cr, st->theme.accent_hex, 1.0);
            cairo_rectangle(cr, edge_x, y + 6, 2, wh - 12);
            cairo_fill(cr);
        } else if (occ) {
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, occ_x, y + 8, 2, wh - 16);
            cairo_fill(cr);
        }
        draw_text_centered(cr, layout, wlabel, 0, y, bo->width, wh,
                           active ? st->theme.fg_hex : ((occ || urg) ? st->theme.accent_hex : st->theme.fg_dim_hex));
        if (bo->n_boxes < MAX_HITBOX) {
            bo->boxes[bo->n_boxes++] = (struct hitbox){0, (int)y, bo->width, (int)(y + wh), ACT_WS, i + 1};
        }
        y += wh + 4;
    }

    if (bo->min_count > 0) {
        char mb[16];
        snprintf(mb, sizeof(mb), "+%d", bo->min_count);
        y += 4;
        set_hex_src(cr, st->theme.surface_hex, 1.0);
        cairo_rectangle(cr, pad, y, inner_w, 22);
        cairo_fill(cr);
        if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
        draw_text_centered(cr, layout, mb, pad, y, inner_w, 22, st->theme.accent_hex);
        if (bo->n_boxes < MAX_HITBOX) {
            bo->boxes[bo->n_boxes++] = (struct hitbox){pad, (int)y, (int)(pad + inner_w), (int)(y + 22), ACT_MIN, 0};
        }
        y += 26;
    }

    if (bo->n_tasks > 0) {
        y += 4;
        if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
        int max_vt = bo->n_tasks < 6 ? bo->n_tasks : 6;
        for (int ti = 0; ti < max_vt && y + 24 < bo->height - 150; ti++) {
            const struct task_item *tk = &bo->tasks[ti];
            double rh = 22.0;
            if (tk->focused) {
                set_hex_src(cr, st->theme.surface_hex, 1.0);
                cairo_rectangle(cr, 4, y, bo->width - 8, rh);
                cairo_fill(cr);
                set_hex_src(cr, st->theme.accent_hex, 1.0);
                cairo_rectangle(cr, edge_x, y, 2, rh);
                cairo_fill(cr);
            } else if (tk->minimized) {
                set_hex_src(cr, st->theme.surface_hex, 0.25);
                cairo_rectangle(cr, 4, y, bo->width - 8, rh);
                cairo_fill(cr);
            } else {
                set_hex_src(cr, st->theme.surface_hex, 0.45);
                cairo_rectangle(cr, 4, y, bo->width - 8, rh);
                cairo_fill(cr);
            }
            char short_lbl[64];
            short_app_label(tk->app, tk->title, short_lbl, sizeof(short_lbl));
            pango_layout_set_width(layout, (int)((bo->width - 14) * PANGO_SCALE));
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            draw_text_centered(cr, layout, short_lbl, 6, y, bo->width - 12, rh,
                               tk->minimized ? st->theme.fg_dim_hex : st->theme.fg_hex);
            pango_layout_set_width(layout, -1);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
            if (bo->n_boxes < MAX_HITBOX) {
                bo->boxes[bo->n_boxes++] = (struct hitbox){4, (int)y, bo->width - 4, (int)(y + rh), ACT_TASK, tk->idx};
            }
            y += rh + 3;
        }
    } else {
        const char *v_title = bo->has_outstate ? bo->title : st->title;
        if (v_title[0]) {
            y += 6;
            if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
            set_hex_src(cr, st->theme.surface_hex, 0.7);
            cairo_rectangle(cr, 4, y, bo->width - 8, 22);
            cairo_fill(cr);
            pango_layout_set_width(layout, (int)((bo->width - 12) * PANGO_SCALE));
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            draw_text_centered(cr, layout, v_title, 6, y, bo->width - 12, 22, st->theme.fg_hex);
            pango_layout_set_width(layout, -1);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
            y += 26;
        }
    }

    double top_limit = y + 10.0;
    double by = bo->height - 10.0;

    char mods_copy[192];
    char *tokens[20];
    int nt = split_bar_modules(&st->theme, mods_copy, tokens);
    bool first_drawn = true;
    bool prev_was_clock = false;

    for (int i = nt - 1; i >= 0; i--) {
        const char *m = tokens[i];
        if (strcmp(m, "tray") == 0) {
            int n = cruor_sni_count(st->sni);
            if (n <= 0) continue;
            int cell = CRUOR_SNI_ICON_SZ + 6;
            int cols = (bo->width - 10) / cell;
            if (cols < 1) cols = 1;
            int rows = (n + cols - 1) / cols;
            double block_h = rows * cell;
            if (by - block_h - 10 < top_limit) break;
            if (!first_drawn) {
                set_hex_src(cr, st->theme.border_inactive_hex, 0.7);
                cairo_rectangle(cr, pad + 2, by - 5, inner_w - 4, 1);
                cairo_fill(cr);
                by -= 10;
            }
            first_drawn = false;
            prev_was_clock = false;
            by -= block_h;
            double row_w = cols * cell;
            double x0 = (bo->width - row_w) * 0.5 + 3.0;
            for (int ti = 0; ti < n; ti++) {
                const struct cruor_sni_item *it = cruor_sni_get(st->sni, ti);
                if (!it) continue;
                int r = ti / cols;
                int c = ti % cols;
                double ix = x0 + c * cell;
                double iy = by + r * cell + 3.0;
                if (it->has_icon) {
                    cairo_surface_t *isurf = cairo_image_surface_create_for_data(
                        (unsigned char *)it->icon_argb, CAIRO_FORMAT_ARGB32,
                        CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX * 4);
                    cairo_save(cr);
                    cairo_translate(cr, ix, iy);
                    cairo_scale(cr, (double)CRUOR_SNI_ICON_SZ / (double)CRUOR_SNI_ICON_PX,
                                (double)CRUOR_SNI_ICON_SZ / (double)CRUOR_SNI_ICON_PX);
                    cairo_set_source_surface(cr, isurf, 0, 0);
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                    cairo_paint(cr);
                    cairo_restore(cr);
                    cairo_surface_destroy(isurf);
                } else {
                    char ch[8];
                    utf8_first_glyph(it->label, ch);
                    set_hex_src(cr, st->theme.surface_hex, 1.0);
                    cairo_rectangle(cr, ix, iy, CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ);
                    cairo_fill(cr);
                    if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
                    draw_text_centered(cr, layout, ch, ix, iy, CRUOR_SNI_ICON_SZ, CRUOR_SNI_ICON_SZ, st->theme.accent_hex);
                }
                if (bo->n_boxes < MAX_HITBOX) {
                    bo->boxes[bo->n_boxes++] = (struct hitbox){(int)ix, (int)iy, (int)(ix + CRUOR_SNI_ICON_SZ), (int)(iy + CRUOR_SNI_ICON_SZ), ACT_TRAY, ti};
                }
            }
            by -= 4;
            continue;
        }

        char text[64];
        const char *color;
        enum hitbox_action act;
        if (!format_module_text(bo, m, clock_s, ram_compact, text, &color, &act)) continue;

        bool is_clock = (strcmp(m, "clock") == 0);
        int row_h = is_clock ? 24 : 18;
        bool need_div = (prev_was_clock || (!first_drawn && is_clock));
        if (by - row_h - (need_div ? 10 : 0) < top_limit) break;

        if (need_div) {
            set_hex_src(cr, st->theme.border_inactive_hex, 0.7);
            cairo_rectangle(cr, pad + 2, by - 5, inner_w - 4, 1);
            cairo_fill(cr);
            by -= 10;
        }
        first_drawn = false;
        prev_was_clock = is_clock;
        by -= row_h;

        if (is_clock) {
            if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
        } else {
            if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
        }

        if (strcmp(m, "net") == 0 || strcmp(m, "wifi") == 0) {
            bool ru = is_ru_locale();
            if (strncmp(st->net_str, "WIFI", 4) == 0) snprintf(text, sizeof(text), "WIFI");
            else if (strncmp(st->net_str, "ETH", 3) == 0) snprintf(text, sizeof(text), "%s", ru ? "СЕТЬ" : "ETH");
            else snprintf(text, sizeof(text), "%s", ru ? "НЕТ" : "OFF");
        } else if (strcmp(m, "cpu") == 0) {
            snprintf(text, sizeof(text), "CPU %d%%", st->cpu_pct);
        } else if (strcmp(m, "bat") == 0) {
            snprintf(text, sizeof(text), "%s%d%%", st->bat_charging ? "+" : "", st->bat_pct);
        } else if (strcmp(m, "vol") == 0) {
            bool ru = is_ru_locale();
            if (strcmp(st->vol_str, "NO AUDIO") == 0) snprintf(text, sizeof(text), "%s", ru ? "БЕЗ ЗВ" : "NO SND");
            else if (strncmp(st->vol_str, "VOL ", 4) == 0) snprintf(text, sizeof(text), "%s", st->vol_str + 4);
            else if (strcmp(st->vol_str, "MUTED") == 0) snprintf(text, sizeof(text), "%s", ru ? "ТИХО" : "MUTE");
        }

        pango_layout_set_width(layout, (int)((bo->width - 10) * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        cairo_save(cr);
        cairo_rectangle(cr, 4, by, bo->width - 8, row_h);
        cairo_clip(cr);
        draw_text_centered(cr, layout, text, 4, by, bo->width - 8, row_h, color);
        cairo_restore(cr);
        pango_layout_set_width(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);

        if (act != ACT_NONE && bo->n_boxes < MAX_HITBOX) {
            bo->boxes[bo->n_boxes++] = (struct hitbox){4, (int)by, bo->width - 4, (int)(by + row_h), act, 0};
        }
        by -= 2;
    }

    int64_t now_ms = now_mono_ms();
    if (st->osd_until_ms > now_ms && st->osd_label[0] && by - 56 >= top_limit) {
        by -= 54;
        set_hex_src(cr, st->theme.surface_hex, 1.0);
        cairo_rectangle(cr, 4, by, bo->width - 8, 44);
        cairo_fill(cr);
        int pct = st->osd_pct < 0 ? 0 : (st->osd_pct > 100 ? 100 : st->osd_pct);
        set_hex_src(cr, st->theme.accent_hex, 1.0);
        cairo_rectangle(cr, 6, by + 36, (bo->width - 12) * ((double)pct / 100.0), 4);
        cairo_fill(cr);
        if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
        pango_layout_set_width(layout, (bo->width - 10) * PANGO_SCALE);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        draw_text_centered(cr, layout, st->osd_label, 5, by + 3, bo->width - 10, 14, st->theme.fg_dim_hex);
        pango_layout_set_width(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
        char obuf[32];
        snprintf(obuf, sizeof(obuf), "%d%%", pct);
        draw_text_centered(cr, layout, obuf, 5, by + 18, bo->width - 10, 14, st->theme.fg_hex);
    }

    if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
}

static void render_bar_output(struct bar_output *bo, bool force) {
    struct bar_state *st = bo->st;
    if (!bo->configured || bo->width <= 0 || bo->height <= 0 || !bo->surface) return;

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clock_s[32];
    strftime(clock_s, sizeof(clock_s), "%H:%M", &tm_now);

    char ram_s[48];
    read_mem_str(ram_s, sizeof(ram_s), st->theme.bar_pos >= 2);

    int sc = bo->scale > 0 ? bo->scale : 1;
    int cur_ws = bo->has_outstate ? bo->cur_ws : st->cur_ws;
    unsigned occ_mask = bo->has_outstate ? bo->occ_mask : st->occ_mask;
    unsigned urg_mask = bo->has_outstate ? bo->urgent_mask : st->urgent_mask;
    const char *mode_tag = bo->has_outstate ? bo->mode_tag : st->mode_tag;
    const char *layout_tag = bo->has_outstate ? bo->layout_tag : st->layout_tag;
    const char *title = bo->has_outstate ? bo->title : st->title;

    bool osd_active = (st->osd_until_ms > now_mono_ms() && st->osd_label[0]);
    unsigned task_hash = 2166136261u;
    for (int ti = 0; ti < bo->n_tasks; ti++) {
        const struct task_item *tk = &bo->tasks[ti];
        task_hash ^= (unsigned)tk->idx; task_hash *= 16777619u;
        task_hash ^= (unsigned)(tk->focused ? 2 : 0) | (unsigned)(tk->minimized ? 1 : 0); task_hash *= 16777619u;
        for (const char *p = tk->app; *p; p++) { task_hash ^= (unsigned char)*p; task_hash *= 16777619u; }
        for (const char *p = tk->title; *p; p++) { task_hash ^= (unsigned char)*p; task_hash *= 16777619u; }
    }
    char sig[2048];
    snprintf(sig, sizeof(sig),
             "%dx%d@%d|%s|%s|%s|%d|%d|%u|%u|%d|%d|%u|%s|%s|%s|%s|%d|%d|%d|%d|%d|%s|%s|%s|%s|%d|%s|%s|%u|%s|%d",
             bo->width, bo->height, sc, st->theme.name, st->theme.bar_modules, st->theme.bar_sep,
             (int)st->theme.bar_show_empty_workspaces, cur_ws, occ_mask, urg_mask, bo->min_count, bo->n_tasks,
             task_hash, mode_tag, st->kb_tag, layout_tag, title,
             st->cpu_pct, st->temp_c, (int)st->has_bat, st->bat_pct, (int)st->bat_charging,
             st->vol_str, st->net_str, st->bt_str, st->mpris_str, (int)st->dnd_active,
             clock_s, ram_s, cruor_sni_rev(st->sni),
             osd_active ? st->osd_label : "", osd_active ? st->osd_pct : -1);
    if (!force && strcmp(sig, bo->last_sig) == 0) {
        bo->need_redraw = false;
        return;
    }

    int pw = bo->width * sc;
    int ph = bo->height * sc;
    struct shm_slot *slot = acquire_slot(st, bo->slots, pw, ph);
    if (!slot) return;

    int stride = pw * 4;
    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        slot->data, CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, (double)sc, (double)sc);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    set_hex_src(cr, st->theme.bar_bg_hex, 0.96);
    cairo_rectangle(cr, 0, 0, bo->width, bo->height);
    cairo_fill(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    if (st->font_main) pango_layout_set_font_description(layout, st->font_main);

    bo->n_boxes = 0;
    if (st->theme.bar_pos >= 2) {
        render_vertical(bo, cr, layout, clock_s, ram_s);
    } else {
        render_horizontal(bo, cr, layout, clock_s, ram_s);
    }

    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    slot->busy = true;
    wl_surface_set_buffer_scale(bo->surface, sc);
    wl_surface_attach(bo->surface, slot->buf, 0, 0);
    wl_surface_damage_buffer(bo->surface, 0, 0, pw, ph);
    wl_surface_commit(bo->surface);
    snprintf(bo->last_sig, sizeof(bo->last_sig), "%s", sig);
    bo->need_redraw = false;
}

static void render_tooltip(struct bar_state *st) {
    if (!st->tip_surface || !st->tip_layer || !st->tip_configured || !st->hover_tooltip[0]) return;
    if (st->tip_slot.busy) return;
    struct bar_output *bo = st->tip_output;
    int sc = (bo && bo->scale > 0) ? bo->scale : 1;
    int pw = st->tip_w * sc;
    int ph = st->tip_h * sc;
    if (pw <= 0 || ph <= 0) return;
    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    if (st->tip_slot.width != pw || st->tip_slot.height != ph || !st->tip_slot.buf) {
        free_slot(&st->tip_slot);
        int fd = create_shm_file(sz);
        if (fd < 0) return;
        void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mem == MAP_FAILED) { close(fd); return; }
        struct wl_shm_pool *pool = wl_shm_create_pool(st->shm, fd, (int32_t)sz);
        if (!pool) { munmap(mem, sz); close(fd); return; }
        struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        if (!buf) { munmap(mem, sz); return; }
        wl_buffer_add_listener(buf, &buf_listener, &st->tip_slot);
        st->tip_slot.buf = buf;
        st->tip_slot.data = mem;
        st->tip_slot.size = sz;
        st->tip_slot.width = pw;
        st->tip_slot.height = ph;
    }
    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        st->tip_slot.data, CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, (double)sc, (double)sc);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    set_hex_src(cr, st->theme.bar_bg_hex, 0.97);
    cairo_rectangle(cr, 0, 0, st->tip_w, st->tip_h);
    cairo_fill(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    set_hex_src(cr, st->theme.border_active_hex, 1.0);
    cairo_set_line_width(cr, 1.0);
    cairo_rectangle(cr, 0.5, 0.5, st->tip_w - 1.0, st->tip_h - 1.0);
    cairo_stroke(cr);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
    else if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
    int tw = st->tip_w - 16;
    if (tw < 16) tw = 16;
    pango_layout_set_width(layout, tw * PANGO_SCALE);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    draw_text_box(cr, layout, st->hover_tooltip, 8, 0, st->tip_h, st->theme.fg_hex, NULL);
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    st->tip_slot.busy = true;
    wl_surface_set_buffer_scale(st->tip_surface, sc);
    wl_surface_attach(st->tip_surface, st->tip_slot.buf, 0, 0);
    wl_surface_damage_buffer(st->tip_surface, 0, 0, pw, ph);
    wl_surface_commit(st->tip_surface);
}

static void tip_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                          uint32_t serial, uint32_t w, uint32_t h) {
    struct bar_state *st = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) st->tip_w = (int)w;
    if (h > 0) st->tip_h = (int)h;
    st->tip_configured = true;
    render_tooltip(st);
}

static void tip_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    hide_tooltip((struct bar_state *)data);
}

static const struct zwlr_layer_surface_v1_listener tip_listener = {
    .configure = tip_configure,
    .closed = tip_closed,
};

static void hide_tooltip(struct bar_state *st) {
    if (st->tip_layer) {
        zwlr_layer_surface_v1_destroy(st->tip_layer);
        st->tip_layer = NULL;
    }
    if (st->tip_surface) {
        wl_surface_destroy(st->tip_surface);
        st->tip_surface = NULL;
    }
    free_slot(&st->tip_slot);
    st->tip_output = NULL;
    st->tip_w = 0;
    st->tip_h = 0;
    st->tip_configured = false;
    st->tip_is_task = false;
    st->hover_tooltip[0] = '\0';
    st->hover_output = NULL;
}

static void measure_tooltip_size(struct bar_state *st, struct bar_output *bo,
                                 const char *text, int *out_w, int *out_h) {
    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    cairo_t *cr = cairo_create(tmp);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
    else if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
    pango_layout_set_text(layout, text, -1);
    int lw = 0, lh = 0;
    pango_layout_get_pixel_size(layout, &lw, &lh);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
    int max_w = (bo && bo->width > 120) ? (bo->width - 16) : 560;
    if (max_w > 560) max_w = 560;
    if (st->theme.bar_pos >= 2) max_w = 420;
    int w = lw + 18;
    if (w < 44) w = 44;
    if (w > max_w) w = max_w;
    int h = lh + 10;
    if (h < 22) h = 22;
    *out_w = w;
    *out_h = h;
}

static void show_tooltip(struct bar_state *st, struct bar_output *bo,
                         const char *text, int ax, int ay, bool is_task) {
    if (!text || !text[0] || !bo || !st->compositor || !st->layer_shell) {
        hide_tooltip(st);
        return;
    }
    if (st->tip_output == bo && strcmp(st->hover_tooltip, text) == 0 &&
        st->tip_anchor_x == ax && st->tip_anchor_y == ay && st->tip_layer) {
        st->tip_is_task = is_task;
        return;
    }
    if (st->tip_output != bo) {
        hide_tooltip(st);
    }
    snprintf(st->hover_tooltip, sizeof(st->hover_tooltip), "%s", text);
    st->hover_output = bo;
    st->hover_anchor_x = ax;
    st->hover_anchor_y = ay;
    st->tip_output = bo;
    st->tip_anchor_x = ax;
    st->tip_anchor_y = ay;
    st->tip_is_task = is_task;

    int old_tw = st->tip_w, old_th = st->tip_h;
    int tw = 120, th = 24;
    measure_tooltip_size(st, bo, st->hover_tooltip, &tw, &th);
    st->tip_w = tw;
    st->tip_h = th;

    uint32_t anchor = 0;
    int mtop = 0, mright = 0, mbot = 0, mleft = 0;
    if (st->theme.bar_pos == 1 || st->theme.bar_pos == 0) {
        int out_w = bo->width > 0 ? bo->width : 1920;
        int want_l = ax;
        if (want_l < 4) want_l = 4;
        if (want_l > out_w - tw - 4) want_l = (out_w > tw + 8) ? (out_w - tw - 4) : 4;
        anchor = (st->theme.bar_pos == 1 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        if (st->theme.bar_pos == 1) mtop = bo->height + 4;
        else mbot = bo->height + 4;
        mleft = want_l;
    } else {
        int out_h = bo->height > 0 ? bo->height : 1080;
        int want_t = ay;
        if (want_t < 4) want_t = 4;
        if (want_t > out_h - th - 4) want_t = (out_h > th + 8) ? (out_h - th - 4) : 4;
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 (st->theme.bar_pos == 2 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT : ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        if (st->theme.bar_pos == 2) mleft = bo->width + 4;
        else mright = bo->width + 4;
        mtop = want_t;
    }

    if (!st->tip_surface || !st->tip_layer) {
        st->tip_configured = false;
        st->tip_surface = wl_compositor_create_surface(st->compositor);
        struct wl_region *empty = wl_compositor_create_region(st->compositor);
        wl_surface_set_input_region(st->tip_surface, empty);
        wl_region_destroy(empty);
        st->tip_layer = zwlr_layer_shell_v1_get_layer_surface(
            st->layer_shell, st->tip_surface, bo->wl_output,
            ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "cruorbar-tooltip");
        zwlr_layer_surface_v1_add_listener(st->tip_layer, &tip_listener, st);
        zwlr_layer_surface_v1_set_exclusive_zone(st->tip_layer, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            st->tip_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    }
    zwlr_layer_surface_v1_set_anchor(st->tip_layer, anchor);
    zwlr_layer_surface_v1_set_size(st->tip_layer, (uint32_t)tw, (uint32_t)th);
    zwlr_layer_surface_v1_set_margin(st->tip_layer, mtop, mright, mbot, mleft);
    if (st->tip_surface && st->tip_layer && st->tip_configured && tw == old_tw && th == old_th) {
        render_tooltip(st);
        return;
    }
    wl_surface_commit(st->tip_surface);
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
    if (st->pop_bg_viewport) {
        wp_viewport_destroy(st->pop_bg_viewport);
        st->pop_bg_viewport = NULL;
    }
    if (st->pop_bg_layer) {
        zwlr_layer_surface_v1_destroy(st->pop_bg_layer);
        st->pop_bg_layer = NULL;
    }
    if (st->pop_bg_surface) {
        wl_surface_destroy(st->pop_bg_surface);
        st->pop_bg_surface = NULL;
    }
    free_slot(&st->pop_bg_slot);
    st->pop_bg_w = 0;
    st->pop_bg_h = 0;
    st->pop_bg_configured = false;
    st->pop_output = NULL;
    st->pop_kind = POPUP_NONE;
    st->pop_configured = false;
    st->pop_need_redraw = false;
    st->pop_has_kb = false;
    st->pop_loading = false;
    st->pointer_on_pop = false;
    st->n_pop_boxes = 0;
    st->audio_scroll = 0;
}

static void render_popup(struct bar_state *st) {
    if (st->pop_kind == POPUP_NONE || !st->pop_configured || st->pop_w <= 0 || st->pop_h <= 0 || !st->pop_surface) return;
    if (st->pop_slot.busy) {
        st->pop_need_redraw = true;
        return;
    }
    st->pop_need_redraw = false;
    int sc = (st->pop_output && st->pop_output->scale > 0) ? st->pop_output->scale : 1;
    int pw = st->pop_w * sc;
    int ph = st->pop_h * sc;
    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    if (st->pop_slot.width != pw || st->pop_slot.height != ph || !st->pop_slot.buf) {
        free_slot(&st->pop_slot);
        int fd = create_shm_file(sz);
        if (fd < 0) return;
        void *data = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) { close(fd); return; }
        struct wl_shm_pool *pool = wl_shm_create_pool(st->shm, fd, (int32_t)sz);
        if (!pool) { munmap(data, sz); close(fd); return; }
        struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        if (!buf) { munmap(data, sz); return; }
        wl_buffer_add_listener(buf, &buf_listener, &st->pop_slot);
        st->pop_slot.buf = buf;
        st->pop_slot.data = data;
        st->pop_slot.size = sz;
        st->pop_slot.width = pw;
        st->pop_slot.height = ph;
    }

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        st->pop_slot.data, CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, (double)sc, (double)sc);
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
        struct tm tm_today;
        localtime_r(&now, &tm_today);
        struct tm tm_view = tm_today;
        tm_view.tm_mday = 1;
        tm_view.tm_hour = 12;
        tm_view.tm_mon += st->cal_month_offset;
        tm_view.tm_isdst = -1;
        mktime(&tm_view);

        char hdr[64];
        strftime(hdr, sizeof(hdr), is_ru_locale() ? "%OB %Y" : "%B %Y", &tm_view);
        capitalize_utf8_first(hdr);
        draw_text_centered(cr, layout, "<", 8, 8, 22, 22, st->theme.fg_hex);
        draw_text_centered(cr, layout, ">", st->pop_w - 30, 8, 22, 22, st->theme.fg_hex);
        if (st->n_pop_boxes < MAX_POP_ITEMS) {
            st->pop_boxes[st->n_pop_boxes++] = (struct pop_hitbox){8, 8, 30, 30, -ACT_CAL_PREV};
        }
        if (st->n_pop_boxes < MAX_POP_ITEMS) {
            st->pop_boxes[st->n_pop_boxes++] = (struct pop_hitbox){st->pop_w - 30, 8, st->pop_w - 8, 30, -ACT_CAL_NEXT};
        }
        draw_text_centered(cr, layout, hdr, 32, 8, st->pop_w - 64, 22, st->theme.accent_hex);

        double cw = (double)(st->pop_w - 16) / 7.0;
        for (int i = 0; i < 7; i++) {
            struct tm wt = {0};
            wt.tm_mday = 4 + i;
            wt.tm_mon = 0;
            wt.tm_year = 121;
            wt.tm_hour = 12;
            wt.tm_isdst = -1;
            mktime(&wt);
            char wraw[32], wd[16];
            strftime(wraw, sizeof(wraw), "%a", &wt);
            utf8_copy_chars(wd, sizeof(wd), wraw, 2);
            capitalize_utf8_first(wd);
            draw_text_centered(cr, layout, wd, 8 + i * cw, 34, cw, 18, st->theme.fg_dim_hex);
        }
        int start_col = (tm_view.tm_wday + 6) % 7;
        int dim = 31;
        int m = tm_view.tm_mon + 1;
        int y = tm_view.tm_year + 1900;
        if (m == 4 || m == 6 || m == 9 || m == 11) dim = 30;
        else if (m == 2) dim = ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0)) ? 29 : 28;
        bool is_cur_month = (tm_view.tm_year == tm_today.tm_year && tm_view.tm_mon == tm_today.tm_mon);
        struct cruor_rgba acc_c = cruor_parse_hex(st->theme.accent_hex, 1.0f);
        double lum = 0.299 * acc_c.r + 0.587 * acc_c.g + 0.114 * acc_c.b;
        const char *today_fg = (lum > 0.62) ? "#0b090a" : "#ffffff";
        int row = 0, col = start_col;
        for (int d = 1; d <= dim; d++) {
            double dx = 8 + col * cw;
            double dy = 56 + row * 22;
            char ds[16];
            snprintf(ds, sizeof(ds), "%d", d);
            if (is_cur_month && d == tm_today.tm_mday) {
                set_hex_src(cr, st->theme.accent_hex, 1.0);
                cairo_rectangle(cr, dx + 2, dy + 1, cw - 4, 20);
                cairo_fill(cr);
                draw_text_centered(cr, layout, ds, dx, dy, cw, 22, today_fg);
            } else {
                draw_text_centered(cr, layout, ds, dx, dy, cw, 22, st->theme.fg_hex);
            }
            col++;
            if (col == 7) { col = 0; row++; }
        }
    } else if (st->pop_kind == POPUP_AUDIO) {
        bool ru = is_ru_locale();
        const char *hdr_out = ru ? "ВЫВОДЫ" : "OUTPUTS";
        const char *hdr_in = ru ? "ВХОДЫ" : "INPUTS";
        if (st->pop_loading && st->n_audio_items == 0) {
            draw_text_centered(cr, layout, ru ? "Загрузка..." : "Loading audio...", 0, 0, st->pop_w, st->pop_h, st->theme.fg_dim_hex);
        } else if (st->n_audio_items == 0) {
            draw_text_centered(cr, layout, ru ? "Нет устройств PipeWire" : "No PipeWire devices", 0, 0, st->pop_w, st->pop_h, st->theme.fg_dim_hex);
        } else {
            double y = 10;
            bool wrote_sink = false, wrote_src = false;
            int start = st->audio_scroll;
            if (start < 0) start = 0;
            if (start >= st->n_audio_items) start = st->n_audio_items - 1;
            int drawn_items = 0;
            int est_drawn = 0;
            {
                double ty = 10;
                bool ws = false, wr = false;
                for (int i = start; i < st->n_audio_items; i++) {
                    if (!st->audio_items[i].is_source && !ws) { if (ty + 22 > st->pop_h - 34) break; ty += 22; ws = true; }
                    if (st->audio_items[i].is_source && !wr) { if (ty + 26 > st->pop_h - 34) break; if (ws) ty += 4; ty += 22; wr = true; }
                    if (ty + 22 > st->pop_h - 34) break;
                    est_drawn++;
                    ty += 24;
                }
            }
            bool need_scroll = (start > 0 || (start + est_drawn) < st->n_audio_items);
            int sc_reserve = 0;
            char scbuf[32] = {0};
            if (need_scroll) {
                if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
                snprintf(scbuf, sizeof(scbuf), "%d-%d/%d", start + 1, start + est_drawn, st->n_audio_items);
                pango_layout_set_text(layout, scbuf, -1);
                pango_layout_get_pixel_size(layout, &sc_reserve, NULL);
                sc_reserve += 16;
                if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
            }
            for (int i = start; i < st->n_audio_items; i++) {
                const struct audio_item *ai = &st->audio_items[i];
                if (!ai->is_source && !wrote_sink) {
                    if (y + 22 > st->pop_h - 34) break;
                    pango_layout_set_width(layout, (st->pop_w - 24 - (y < 20 ? sc_reserve : 0)) * PANGO_SCALE);
                    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                    draw_text_box(cr, layout, hdr_out, 12, y, 18, st->theme.fg_dim_hex, NULL);
                    pango_layout_set_width(layout, -1);
                    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
                    y += 22;
                    wrote_sink = true;
                }
                if (ai->is_source && !wrote_src) {
                    if (y + 26 > st->pop_h - 34) break;
                    if (wrote_sink) y += 4;
                    pango_layout_set_width(layout, (st->pop_w - 24 - (y < 20 ? sc_reserve : 0)) * PANGO_SCALE);
                    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                    draw_text_box(cr, layout, hdr_in, 12, y, 18, st->theme.fg_dim_hex, NULL);
                    pango_layout_set_width(layout, -1);
                    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
                    y += 22;
                    wrote_src = true;
                }
                if (y + 22 > st->pop_h - 34) break;
                if (ai->is_default) {
                    set_hex_src(cr, st->theme.surface_hex, 1.0);
                    cairo_rectangle(cr, 8, y, st->pop_w - 16, 22);
                    cairo_fill(cr);
                    set_hex_src(cr, st->theme.accent_hex, 1.0);
                    cairo_rectangle(cr, 8, y, 3, 22);
                    cairo_fill(cr);
                }
                char line[128];
                snprintf(line, sizeof(line), "%s %s", ai->is_default ? "*" : " ", ai->label);
                pango_layout_set_width(layout, (st->pop_w - 30) * PANGO_SCALE);
                pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                draw_text_box(cr, layout, line, 14, y, 22, st->theme.fg_hex, NULL);
                pango_layout_set_width(layout, -1);
                pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
                if (st->n_pop_boxes < MAX_POP_ITEMS - 3) {
                    st->pop_boxes[st->n_pop_boxes++] = (struct pop_hitbox){8, (int)y, st->pop_w - 8, (int)(y + 22), ai->id};
                }
                drawn_items++;
                y += 24;
            }
            if (need_scroll) {
                if (st->font_small) pango_layout_set_font_description(layout, st->font_small);
                snprintf(scbuf, sizeof(scbuf), "%d-%d/%d", start + 1, start + drawn_items, st->n_audio_items);
                int sw = 0;
                pango_layout_set_text(layout, scbuf, -1);
                pango_layout_get_pixel_size(layout, &sw, NULL);
                draw_text_box(cr, layout, scbuf, st->pop_w - 12 - sw, 10, 18, st->theme.fg_dim_hex, NULL);
                if (st->font_main) pango_layout_set_font_description(layout, st->font_main);
            }
            int bar_y = st->pop_h - 30;
            set_hex_src(cr, st->theme.border_inactive_hex, 1.0);
            cairo_rectangle(cr, 8, bar_y - 4, st->pop_w - 16, 1);
            cairo_fill(cr);
            int bw = 28;
            int mw = ru ? 44 : 38;
            set_hex_src(cr, st->theme.surface_hex, 1.0);
            cairo_rectangle(cr, 8, bar_y, bw, 22);
            cairo_rectangle(cr, 40, bar_y, bw, 22);
            cairo_rectangle(cr, 72, bar_y, mw, 22);
            cairo_fill(cr);
            draw_text_centered(cr, layout, "-", 8, bar_y, bw, 22, st->theme.fg_hex);
            draw_text_centered(cr, layout, "+", 40, bar_y, bw, 22, st->theme.fg_hex);
            draw_text_centered(cr, layout, ru ? "ТИХО" : "MUTE", 72, bar_y, mw, 22, st->theme.accent_hex);
            const char *vdisp = st->vol_str[0] ? st->vol_str : "NO AUDIO";
            char vloc[32];
            if (ru) {
                if (strcmp(vdisp, "NO AUDIO") == 0) snprintf(vloc, sizeof(vloc), "НЕТ ЗВУКА");
                else if (strcmp(vdisp, "MUTED") == 0) snprintf(vloc, sizeof(vloc), "ТИХО");
                else if (strncmp(vdisp, "VOL ", 4) == 0) snprintf(vloc, sizeof(vloc), "ГР. %s", vdisp + 4);
                else snprintf(vloc, sizeof(vloc), "%s", vdisp);
                vdisp = vloc;
            }
            draw_text_box(cr, layout, vdisp, 72 + mw + 10, bar_y, 22, st->theme.fg_dim_hex, NULL);
            if (st->n_pop_boxes < MAX_POP_ITEMS) st->pop_boxes[st->n_pop_boxes++] = (struct pop_hitbox){8, bar_y, 8 + bw, bar_y + 22, -ACT_VOL_DOWN};
            if (st->n_pop_boxes < MAX_POP_ITEMS) st->pop_boxes[st->n_pop_boxes++] = (struct pop_hitbox){40, bar_y, 40 + bw, bar_y + 22, -ACT_VOL_UP};
            if (st->n_pop_boxes < MAX_POP_ITEMS) st->pop_boxes[st->n_pop_boxes++] = (struct pop_hitbox){72, bar_y, 72 + mw, bar_y + 22, -ACT_VOL_MUTE};
        }
    }

    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    st->pop_slot.busy = true;
    wl_surface_set_buffer_scale(st->pop_surface, sc);
    wl_surface_attach(st->pop_surface, st->pop_slot.buf, 0, 0);
    wl_surface_damage_buffer(st->pop_surface, 0, 0, pw, ph);
    wl_surface_commit(st->pop_surface);
}

static void pop_bg_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                             uint32_t serial, uint32_t w, uint32_t h) {
    struct bar_state *st = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (!st->pop_bg_surface || w == 0 || h == 0) return;
    st->pop_bg_w = (int)w;
    st->pop_bg_h = (int)h;
    st->pop_bg_configured = true;
    int bw = st->viewporter ? 1 : st->pop_bg_w;
    int bh = st->viewporter ? 1 : st->pop_bg_h;
    if (!st->viewporter && (uint64_t)w * (uint64_t)h > 8192ULL * 4320ULL) return;
    int stride = bw * 4;
    size_t sz = (size_t)stride * (size_t)bh;
    if (st->pop_bg_slot.width == bw && st->pop_bg_slot.height == bh && st->pop_bg_slot.buf && st->pop_bg_slot.busy) {
        return;
    }
    if (st->pop_bg_slot.width != bw || st->pop_bg_slot.height != bh || !st->pop_bg_slot.buf) {
        if (st->pop_bg_slot.busy) return;
        free_slot(&st->pop_bg_slot);
        int fd = create_shm_file(sz);
        if (fd < 0) return;
        void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mem == MAP_FAILED) { close(fd); return; }
        memset(mem, 0, sz);
        struct wl_shm_pool *pool = wl_shm_create_pool(st->shm, fd, (int32_t)sz);
        if (!pool) { munmap(mem, sz); close(fd); return; }
        struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, bw, bh, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        if (!buf) { munmap(mem, sz); return; }
        st->pop_bg_slot.buf = buf;
        st->pop_bg_slot.data = mem;
        st->pop_bg_slot.size = sz;
        st->pop_bg_slot.width = bw;
        st->pop_bg_slot.height = bh;
        st->pop_bg_slot.busy = false;
        wl_buffer_add_listener(buf, &buf_listener, &st->pop_bg_slot);
    }
    if (st->viewporter) {
        if (!st->pop_bg_viewport) {
            st->pop_bg_viewport = wp_viewporter_get_viewport(st->viewporter, st->pop_bg_surface);
        }
        if (st->pop_bg_viewport) {
            wp_viewport_set_source(st->pop_bg_viewport, wl_fixed_from_int(0), wl_fixed_from_int(0),
                                   wl_fixed_from_int(1), wl_fixed_from_int(1));
            wp_viewport_set_destination(st->pop_bg_viewport, st->pop_bg_w, st->pop_bg_h);
        }
    } else {
        wl_surface_set_buffer_scale(st->pop_bg_surface, 1);
    }
    st->pop_bg_slot.busy = true;
    wl_surface_attach(st->pop_bg_surface, st->pop_bg_slot.buf, 0, 0);
    wl_surface_damage_buffer(st->pop_bg_surface, 0, 0, bw, bh);
    wl_surface_commit(st->pop_bg_surface);
}
static void pop_bg_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    close_popup((struct bar_state *)data);
}
static const struct zwlr_layer_surface_v1_listener pop_bg_listener = {
    .configure = pop_bg_configure,
    .closed = pop_bg_closed,
};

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

static void toggle_popup(struct bar_state *st, struct bar_output *bo, enum popup_kind kind,
                         int ax0, int ax1, int ay0, int ay1) {
    if (st->pop_kind == kind && st->pop_output == bo) {
        close_popup(st);
        return;
    }
    close_popup(st);
    st->pop_kind = kind;
    st->pop_output = bo;
    st->pop_anchor_x0 = ax0;
    st->pop_anchor_x1 = ax1;
    st->pop_anchor_y0 = ay0;
    st->pop_anchor_y1 = ay1;

    int pw = 236, ph = 200;
    if (kind == POPUP_AUDIO) {
        int out_w = (bo && bo->width > 0) ? bo->width : 1920;
        pw = 420;
        if (st->theme.bar_pos < 2 && out_w > 24 && pw > out_w - 16) pw = out_w - 16;
        if (st->n_audio_items > 0) {
            bool has_sink = false, has_src = false;
            for (int i = 0; i < st->n_audio_items; i++) {
                if (st->audio_items[i].is_source) has_src = true;
                else has_sink = true;
            }
            ph = 10 + (has_sink ? 22 : 0) + (has_src ? 22 : 0) + ((has_sink && has_src) ? 4 : 0) + st->n_audio_items * 24 + 8 + 34;
            if (ph < 146) ph = 146;
            if (ph > 356) ph = 356;
        } else {
            ph = 146;
        }
        st->pop_loading = st->have_wpctl;
        if (st->have_wpctl) trigger_audio_list(st);
    }
    st->pop_w = pw;
    st->pop_h = ph;
    if (bo && (st->viewporter || (uint64_t)(bo->out_w > 0 ? bo->out_w : 1920) * (uint64_t)(bo->out_h > 0 ? bo->out_h : 1080) <= 8192ULL * 4320ULL)) {
        st->pop_bg_surface = wl_compositor_create_surface(st->compositor);
        st->pop_bg_layer = zwlr_layer_shell_v1_get_layer_surface(
            st->layer_shell, st->pop_bg_surface, bo->wl_output,
            ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "cruorbar-backdrop");
        zwlr_layer_surface_v1_add_listener(st->pop_bg_layer, &pop_bg_listener, st);
        zwlr_layer_surface_v1_set_anchor(st->pop_bg_layer,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_size(st->pop_bg_layer, 0, 0);
        zwlr_layer_surface_v1_set_exclusive_zone(st->pop_bg_layer, -1);
        int bg_thick = (bo->height > 0 && (st->theme.bar_pos == 0 || st->theme.bar_pos == 1)) ? bo->height :
                       ((bo->width > 0 && (st->theme.bar_pos == 2 || st->theme.bar_pos == 3)) ? bo->width :
                        desired_bar_thickness(&st->theme));
        int bm_top = (st->theme.bar_pos == 1) ? bg_thick : 0;
        int bm_bot = (st->theme.bar_pos == 0) ? bg_thick : 0;
        int bm_left = (st->theme.bar_pos == 2) ? bg_thick : 0;
        int bm_right = (st->theme.bar_pos == 3) ? bg_thick : 0;
        zwlr_layer_surface_v1_set_margin(st->pop_bg_layer, bm_top, bm_right, bm_bot, bm_left);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            st->pop_bg_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        wl_surface_commit(st->pop_bg_surface);
    }
    st->pop_surface = wl_compositor_create_surface(st->compositor);
    st->pop_layer = zwlr_layer_shell_v1_get_layer_surface(
        st->layer_shell, st->pop_surface, bo ? bo->wl_output : NULL,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "cruorbar-popup");
    zwlr_layer_surface_v1_add_listener(st->pop_layer, &pop_listener, st);

    int thick = desired_bar_thickness(&st->theme) + 6;
    uint32_t anchor;
    int mtop = 0, mright = 0, mbot = 0, mleft = 0;
    if (st->theme.bar_pos == 1 || st->theme.bar_pos == 0) {
        int out_w = bo && bo->width > 0 ? bo->width : 1920;
        int want_r = out_w - ax1;
        if (want_r < 8) want_r = 8;
        if (want_r > out_w - pw - 8) want_r = (out_w > pw + 16) ? (out_w - pw - 8) : 8;
        anchor = (st->theme.bar_pos == 1 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        if (st->theme.bar_pos == 1) mtop = thick;
        else mbot = thick;
        mright = want_r;
    } else {
        int out_h = bo && bo->height > 0 ? bo->height : 1080;
        int want_b = out_h - ay1;
        if (want_b < 8) want_b = 8;
        if (want_b > out_h - ph - 8) want_b = (out_h > ph + 16) ? (out_h - ph - 8) : 8;
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                 (st->theme.bar_pos == 2 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT : ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        if (st->theme.bar_pos == 2) mleft = thick;
        else mright = thick;
        mbot = want_b;
    }

    zwlr_layer_surface_v1_set_anchor(st->pop_layer, anchor);
    zwlr_layer_surface_v1_set_size(st->pop_layer, (uint32_t)pw, (uint32_t)ph);
    zwlr_layer_surface_v1_set_margin(st->pop_layer, mtop, mright, mbot, mleft);
    zwlr_layer_surface_v1_set_exclusive_zone(st->pop_layer, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        st->pop_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    wl_surface_commit(st->pop_surface);
}

static struct bar_output *find_output_by_surface(struct bar_state *st, struct wl_surface *s) {
    if (!s) return NULL;
    for (int i = 0; i < st->n_outputs; i++) {
        if (st->outputs[i]->surface == s) return st->outputs[i];
    }
    return NULL;
}

static void update_hover_tooltip(struct bar_state *st, struct bar_output *bo) {
    if (!st || !bo) return;
    int ix = (int)bo->px, iy = (int)bo->py;
    const char *tip = "";
    int ax = 0, ay = 0;
    bool is_task = false;
    for (int i = 0; i < bo->n_boxes; i++) {
        const struct hitbox *b = &bo->boxes[i];
        if (ix >= b->x0 && ix <= b->x1 && iy >= b->y0 && iy <= b->y1) {
            if (b->act == ACT_TASK) {
                for (int ti = 0; ti < bo->n_tasks; ti++) {
                    if (bo->tasks[ti].idx == b->param) {
                        tip = bo->tasks[ti].title[0] ? bo->tasks[ti].title : bo->tasks[ti].app;
                        ax = b->x0;
                        ay = b->y0;
                        is_task = true;
                        break;
                    }
                }
                break;
            } else if (b->act == ACT_TRAY) {
                const struct cruor_sni_item *it = cruor_sni_get(st->sni, b->param);
                if (it) {
                    tip = it->tooltip[0] ? it->tooltip : it->label;
                    ax = b->x0;
                    ay = b->y0;
                }
                break;
            }
        }
    }
    if (tip[0]) {
        show_tooltip(st, bo, tip, ax, ay, is_task);
    } else if (st->tip_layer || st->hover_tooltip[0]) {
        hide_tooltip(st);
    }
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)serial;
    struct bar_state *st = data;
    st->scroll_acc = 0.0;
    st->scroll_dir = 0;
    st->pointer_on_pop = (st->pop_surface && s == st->pop_surface);
    if (st->pointer_on_pop) {
        st->pointer_output = NULL;
        st->pop_px = wl_fixed_to_double(x);
        st->pop_py = wl_fixed_to_double(y);
    } else {
        st->pointer_output = find_output_by_surface(st, s);
        if (st->pointer_output) {
            st->pointer_output->px = wl_fixed_to_double(x);
            st->pointer_output->py = wl_fixed_to_double(y);
            update_hover_tooltip(st, st->pointer_output);
        }
    }
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)p; (void)serial;
    struct bar_state *st = data;
    st->scroll_acc = 0.0;
    st->scroll_dir = 0;
    if (st->pop_surface && s == st->pop_surface) st->pointer_on_pop = false;
    else if (st->pointer_output && st->pointer_output->surface == s) {
        if (st->hover_output == st->pointer_output || st->tip_layer) {
            hide_tooltip(st);
        }
        st->pointer_output = NULL;
    }
}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)t;
    struct bar_state *st = data;
    if (st->pointer_on_pop) {
        st->pop_px = wl_fixed_to_double(x);
        st->pop_py = wl_fixed_to_double(y);
    } else if (st->pointer_output) {
        struct bar_output *bo = st->pointer_output;
        bo->px = wl_fixed_to_double(x);
        bo->py = wl_fixed_to_double(y);
        update_hover_tooltip(st, bo);
    }
}

static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
                           uint32_t t, uint32_t btn, uint32_t state) {
    (void)p; (void)serial; (void)t;
    struct bar_state *st = data;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (btn != BTN_LEFT && btn != BTN_RIGHT) return;
    if (st->pointer_on_pop && st->pop_kind != POPUP_NONE) {
        if (btn == BTN_LEFT) {
            int ix = (int)st->pop_px, iy = (int)st->pop_py;
            for (int i = 0; i < st->n_pop_boxes; i++) {
                const struct pop_hitbox *pb = &st->pop_boxes[i];
                if (ix >= pb->x0 && ix <= pb->x1 && iy >= pb->y0 && iy <= pb->y1) {
                    if (pb->audio_id == -ACT_CAL_PREV) {
                        st->cal_month_offset--;
                        render_popup(st);
                        return;
                    }
                    if (pb->audio_id == -ACT_CAL_NEXT) {
                        st->cal_month_offset++;
                        render_popup(st);
                        return;
                    }
                    if (pb->audio_id == -ACT_VOL_DOWN) {
                        char *argv[] = {"wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "5%-", NULL};
                        async_cmd_start(st, CMD_VOL_ACT, argv);
                        return;
                    }
                    if (pb->audio_id == -ACT_VOL_UP) {
                        char *argv[] = {"wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SINK@", "5%+", NULL};
                        async_cmd_start(st, CMD_VOL_ACT, argv);
                        return;
                    }
                    if (pb->audio_id == -ACT_VOL_MUTE) {
                        char *argv[] = {"wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL};
                        async_cmd_start(st, CMD_VOL_ACT, argv);
                        return;
                    }
                    if (st->pop_kind == POPUP_AUDIO && pb->audio_id > 0) {
                        char idbuf[16];
                        snprintf(idbuf, sizeof(idbuf), "%d", pb->audio_id);
                        char *argv[] = {"wpctl", "set-default", idbuf, NULL};
                        async_cmd_start(st, CMD_VOL_ACT, argv);
                        close_popup(st);
                        return;
                    }
                }
            }
        }
        close_popup(st);
        return;
    }
    struct bar_output *bo = st->pointer_output;
    if (!bo) {
        if (st->pop_kind != POPUP_NONE) close_popup(st);
        return;
    }
    int ix = (int)bo->px;
    int iy = (int)bo->py;
    for (int i = 0; i < bo->n_boxes; i++) {
        const struct hitbox *b = &bo->boxes[i];
        if (ix >= b->x0 && ix <= b->x1 && iy >= b->y0 && iy <= b->y1) {
            if (b->act == ACT_TRAY) {
                int sc = bo->scale > 0 ? bo->scale : 1;
                int lw = bo->out_w;
                int lh = bo->out_h;
                if (sc > 1 && lw == bo->width * sc) lw /= sc;
                if (sc > 1 && lh == bo->height * sc) lh /= sc;
                int gx = bo->out_x + ix;
                int gy = bo->out_y + iy;
                if (st->theme.bar_pos == 0 && lh > bo->height) {
                    gy = bo->out_y + (lh - bo->height) + iy;
                } else if (st->theme.bar_pos == 3 && lw > bo->width) {
                    gx = bo->out_x + (lw - bo->width) + ix;
                }
                cruor_sni_activate(st->sni, b->param, gx, gy, btn == BTN_RIGHT);
                return;
            }
            if (b->act == ACT_VOL && btn == BTN_RIGHT) {
                char *argv[] = {"wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL};
                async_cmd_start(st, CMD_VOL_ACT, argv);
                return;
            }
            if (btn != BTN_LEFT) {
                close_popup(st);
                return;
            }
            if (b->act == ACT_APPS) {
                close_popup(st);
                hide_tooltip(st);
                const char *xdg = getenv("XDG_CONFIG_HOME");
                const char *home = getenv("HOME");
                char fcfg[512] = {0};
                if (xdg && *xdg) snprintf(fcfg, sizeof(fcfg), "%s/cruor-wm/generated/fuzzel.ini", xdg);
                else if (home && *home) snprintf(fcfg, sizeof(fcfg), "%s/.config/cruor-wm/generated/fuzzel.ini", home);
                if (fcfg[0] && access(fcfg, R_OK) == 0) {
                    char *argv[] = {"fuzzel", "--config", fcfg, NULL};
                    spawn_argv(argv);
                } else {
                    char *argv[] = {"fuzzel", NULL};
                    spawn_argv(argv);
                }
            } else if (b->act == ACT_TASK) {
                close_popup(st);
                hide_tooltip(st);
                char msg[64];
                snprintf(msg, sizeof(msg), "activate %d\n", b->param);
                ipc_send(st, msg);
            } else if (b->act == ACT_WS) {
                close_popup(st);
                char msg[96];
                if (bo->out_name[0]) snprintf(msg, sizeof(msg), "ws %d %s\n", b->param, bo->out_name);
                else snprintf(msg, sizeof(msg), "ws %d\n", b->param);
                ipc_send(st, msg);
            } else if (b->act == ACT_KB) {
                close_popup(st);
                ipc_send(st, "kb_next\n");
            } else if (b->act == ACT_VOL) {
                toggle_popup(st, bo, POPUP_AUDIO, b->x0, b->x1, b->y0, b->y1);
            } else if (b->act == ACT_CLOCK) {
                toggle_popup(st, bo, POPUP_CAL, b->x0, b->x1, b->y0, b->y1);
            } else if (b->act == ACT_NET || b->act == ACT_BT) {
                close_popup(st);
                char *argv[] = {"cruor-menu", NULL};
                spawn_argv(argv);
            } else if (b->act == ACT_DND) {
                close_popup(st);
                char *argv[] = {"makoctl", "mode", "-t", "do-not-disturb", NULL};
                spawn_argv(argv);
                st->dnd_active = !st->dnd_active;
                mark_all_dirty(st, false);
            } else if (b->act == ACT_MIN) {
                close_popup(st);
                char *argv[] = {"cruor-settings", "--restore-window", NULL};
                spawn_argv(argv);
            }
            return;
        }
    }
    close_popup(st);
}

static void apply_scroll_step(struct bar_state *st, int dir) {
    if (dir == 0) return;
    if (st->pointer_on_pop && st->pop_kind == POPUP_AUDIO) {
        if (st->n_audio_items <= 1) return;
        int ns = st->audio_scroll + dir;
        if (ns < 0) ns = 0;
        if (ns > st->n_audio_items - 1) ns = st->n_audio_items - 1;
        if (ns != st->audio_scroll) {
            st->audio_scroll = ns;
            render_popup(st);
        }
        return;
    }
    struct bar_output *bo = st->pointer_output;
    if (!bo) {
        if (st->pop_kind != POPUP_NONE) close_popup(st);
        return;
    }
    int ix = (int)bo->px;
    int iy = (int)bo->py;
    for (int i = 0; i < bo->n_boxes; i++) {
        const struct hitbox *b = &bo->boxes[i];
        if (ix >= b->x0 && ix <= b->x1 && iy >= b->y0 && iy <= b->y1) {
            if (b->act == ACT_WS) {
                int cur = bo->has_outstate ? bo->cur_ws : st->cur_ws;
                int target = cur + dir;
                if (target < 1) target = NUM_WS;
                if (target > NUM_WS) target = 1;
                char msg[96];
                if (bo->out_name[0]) snprintf(msg, sizeof(msg), "ws %d %s\n", target, bo->out_name);
                else snprintf(msg, sizeof(msg), "ws %d\n", target);
                ipc_send(st, msg);
                return;
            } else if (b->act == ACT_VOL) {
                char *argv[] = {"wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SINK@", dir < 0 ? "5%+" : "5%-", NULL};
                async_cmd_start(st, CMD_VOL_ACT, argv);
                return;
            }
        }
    }
}

static void pointer_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)p; (void)t;
    if (a != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    struct bar_state *st = d;
    st->pending_scroll_dv += wl_fixed_to_double(v);
    st->pending_has_axis = true;
}

static void pointer_frame(void *d, struct wl_pointer *p) {
    (void)p;
    struct bar_state *st = d;
    if (st->pending_axis_discrete != 0) {
        st->scroll_acc = 0.0;
        apply_scroll_step(st, st->pending_axis_discrete > 0 ? 1 : -1);
    } else if (st->pending_has_axis && st->pending_scroll_dv != 0.0) {
        double dv = st->pending_scroll_dv;
        int dir = dv > 0.0 ? 1 : -1;
        if (st->scroll_dir != 0 && st->scroll_dir != dir) st->scroll_acc = 0.0;
        st->scroll_dir = dir;
        st->scroll_acc += dv;
        while (st->scroll_acc >= SCROLL_THRESHOLD) {
            st->scroll_acc -= SCROLL_THRESHOLD;
            apply_scroll_step(st, 1);
        }
        while (st->scroll_acc <= -SCROLL_THRESHOLD) {
            st->scroll_acc += SCROLL_THRESHOLD;
            apply_scroll_step(st, -1);
        }
    }
    st->pending_scroll_dv = 0.0;
    st->pending_axis_discrete = 0;
    st->pending_has_axis = false;
}

static void pointer_axis_src(void *d, struct wl_pointer *p, uint32_t s) {
    (void)d; (void)p; (void)s;
}

static void pointer_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {
    (void)p; (void)t;
    if (a == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        struct bar_state *st = d;
        st->scroll_acc = 0.0;
        st->scroll_dir = 0;
        st->pending_scroll_dv = 0.0;
    }
}

static void pointer_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t discrete) {
    (void)p;
    if (a != WL_POINTER_AXIS_VERTICAL_SCROLL || discrete == 0) return;
    struct bar_state *st = d;
    st->pending_axis_discrete += discrete;
}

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

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)d; (void)k; (void)fmt; (void)sz;
    if (fd >= 0) close(fd);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *surf, struct wl_array *keys) {
    (void)k; (void)s; (void)keys;
    struct bar_state *st = d;
    if (st->pop_surface && surf == st->pop_surface) {
        st->pop_has_kb = true;
    }
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *surf) {
    (void)k; (void)s;
    struct bar_state *st = d;
    if (st->pop_has_kb && st->pop_surface && surf == st->pop_surface) {
        close_popup(st);
    }
}
static void kb_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t state) {
    (void)k; (void)s; (void)t;
    struct bar_state *st = d;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED && key == KEY_ESC && st->pop_kind != POPUP_NONE) {
        close_popup(st);
    }
}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp) {
    (void)d; (void)k; (void)s; (void)dep; (void)lat; (void)lck; (void)grp;
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t del) {
    (void)d; (void)k; (void)r; (void)del;
}
static const struct wl_keyboard_listener kb_listener = {
    .keymap = kb_keymap,
    .enter = kb_enter,
    .leave = kb_leave,
    .key = kb_key,
    .modifiers = kb_mods,
    .repeat_info = kb_repeat,
};

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    struct bar_state *st = data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !st->pointer) {
        st->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(st->pointer, &pointer_listener, st);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && st->pointer) {
        wl_pointer_destroy(st->pointer);
        st->pointer = NULL;
        st->pointer_on_pop = false;
        st->pointer_output = NULL;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !st->keyboard) {
        st->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(st->keyboard, &kb_listener, st);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && st->keyboard) {
        wl_keyboard_destroy(st->keyboard);
        st->keyboard = NULL;
        st->pop_has_kb = false;
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_caps,
    .name = seat_name,
};

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
                         int32_t pw, int32_t ph, int32_t sub, const char *make,
                         const char *model, int32_t transform) {
    (void)o; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)transform;
    struct bar_output *bo = d;
    bo->out_x = x;
    bo->out_y = y;
}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t ref) {
    (void)o; (void)ref;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        struct bar_output *bo = d;
        bo->out_w = w;
        bo->out_h = h;
    }
}
static void out_done(void *d, struct wl_output *o) {
    (void)o;
    struct bar_output *bo = d;
    bo->need_redraw = true;
    bo->last_sig[0] = '\0';
}
static void out_scale(void *d, struct wl_output *o, int32_t factor) {
    (void)o;
    struct bar_output *bo = d;
    int ns = factor > 0 ? factor : 1;
    if (bo->scale != ns) {
        bo->scale = ns;
        bo->need_redraw = true;
        bo->last_sig[0] = '\0';
        if (bo->st->pop_output == bo && bo->st->pop_kind != POPUP_NONE) {
            render_popup(bo->st);
        }
    }
}
static void out_name(void *d, struct wl_output *o, const char *name) {
    (void)o;
    struct bar_output *bo = d;
    if (name) {
        snprintf(bo->out_name, sizeof(bo->out_name), "%s", name);
        bo->need_redraw = true;
        bo->last_sig[0] = '\0';
    }
}
static void out_desc(void *d, struct wl_output *o, const char *desc) {
    (void)d; (void)o; (void)desc;
}
static const struct wl_output_listener output_listener = {
    .geometry = out_geometry,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
    .name = out_name,
    .description = out_desc,
};

static void add_bar_output(struct bar_state *st, struct wl_registry *reg, uint32_t name, uint32_t ver) {
    if (st->n_outputs >= MAX_OUTPUTS) return;
    struct bar_output *bo = calloc(1, sizeof(*bo));
    if (!bo) return;
    bo->st = st;
    bo->global_name = name;
    bo->scale = 1;
    bo->cur_ws = 1;
    bo->applied_pos = -1;
    bo->applied_size = -1;
    uint32_t bind_ver = ver < 4 ? ver : 4;
    bo->wl_output = wl_registry_bind(reg, name, &wl_output_interface, bind_ver);
    wl_output_add_listener(bo->wl_output, &output_listener, bo);
    st->outputs[st->n_outputs++] = bo;
    if (st->compositor && st->layer_shell) {
        apply_layer_layout_out(bo);
    }
}

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    struct bar_state *st = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        st->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        st->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        st->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        st->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        if (!st->seat) {
            st->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
            wl_seat_add_listener(st->seat, &seat_listener, st);
        }
    } else if (strcmp(iface, wl_output_interface.name) == 0) {
        add_bar_output(st, reg, name, ver);
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    struct bar_state *st = data;
    for (int i = 0; i < st->n_outputs; i++) {
        if (st->outputs[i]->global_name == name) {
            destroy_bar_output(st->outputs[i]);
            return;
        }
    }
}

static const struct wl_registry_listener reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

static void load_bar_fonts(struct bar_state *st) {
    const char *fam = st->theme.font[0] ? st->theme.font : "DejaVu Sans Mono";
    size_t flen = strlen(fam);
    bool has_size = (flen > 0 && isdigit((unsigned char)fam[flen - 1]));
    char f1[112], f2[112];
    if (has_size) {
        snprintf(f1, sizeof(f1), "%s", fam);
        snprintf(f2, sizeof(f2), "%s", fam);
    } else {
        snprintf(f1, sizeof(f1), "%s 9.5", fam);
        snprintf(f2, sizeof(f2), "%s 8", fam);
    }
    if (st->font_main) pango_font_description_free(st->font_main);
    if (st->font_small) pango_font_description_free(st->font_small);
    st->font_main = pango_font_description_from_string(f1);
    st->font_small = pango_font_description_from_string(f2);
}

static void reload_theme_and_ui(struct bar_state *st) {
    int prev_pos = st->theme.bar_pos;
    cruor_theme_load(&st->theme);
    load_bar_fonts(st);
    apply_layer_layout_all(st);
    mark_all_dirty(st, true);
    if (st->pop_kind != POPUP_NONE) {
        if (st->theme.bar_pos != prev_pos) close_popup(st);
        else render_popup(st);
    }
}

static void handle_ipc_line(struct bar_state *st, char *line) {
    if (strcmp(line, "RELOAD") == 0) {
        reload_theme_and_ui(st);
    } else if (strncmp(line, "OSD ", 4) == 0) {
        char label[48] = {0};
        int pct = 0;
        if (sscanf(line + 4, "%47s %d", label, &pct) == 2) {
            snprintf(st->osd_label, sizeof(st->osd_label), "%s", label);
            st->osd_pct = pct;
            st->osd_until_ms = now_mono_ms() + 1200;
            mark_all_dirty(st, false);
        }
    } else if (strncmp(line, "MIN ", 4) == 0) {
        char oname[64] = {0};
        int cnt = 0;
        if (sscanf(line + 4, "%63s %d", oname, &cnt) == 2) {
            if (cnt < 0) cnt = 0;
            for (int i = 0; i < st->n_outputs; i++) {
                struct bar_output *bo = st->outputs[i];
                if (bo->out_name[0] && strcmp(bo->out_name, oname) == 0) {
                    bo->min_count = cnt;
                    bo->need_redraw = true;
                }
            }
        }
    } else if (strncmp(line, "TASKSTART ", 10) == 0) {
        const char *oname = line + 10;
        for (int i = 0; i < st->n_outputs; i++) {
            struct bar_output *bo = st->outputs[i];
            if (bo->out_name[0] && strcmp(bo->out_name, oname) == 0) {
                bo->n_pending_tasks = 0;
                bo->in_tasks = true;
            }
        }
    } else if (strncmp(line, "TASK ", 5) == 0) {
        char *p = line + 5;
        char *t1 = strchr(p, '\t');
        if (!t1) return;
        *t1++ = '\0';
        char *t2 = strchr(t1, '\t');
        if (!t2) return;
        *t2++ = '\0';
        char *t3 = strchr(t2, '\t');
        if (!t3) return;
        *t3++ = '\0';
        char *t4 = strchr(t3, '\t');
        if (!t4) return;
        *t4++ = '\0';
        char *t5 = strchr(t4, '\t');
        if (!t5) return;
        *t5++ = '\0';
        int idx = (int)strtol(t1, NULL, 10);
        int foc = (int)strtol(t2, NULL, 10);
        int minf = (int)strtol(t3, NULL, 10);
        for (int i = 0; i < st->n_outputs; i++) {
            struct bar_output *bo = st->outputs[i];
            if (bo->out_name[0] && strcmp(bo->out_name, p) == 0 && bo->in_tasks && bo->n_pending_tasks < MAX_TASKS) {
                struct task_item *tk = &bo->pending_tasks[bo->n_pending_tasks++];
                tk->idx = idx;
                tk->focused = (foc != 0);
                tk->minimized = (minf != 0);
                snprintf(tk->app, sizeof(tk->app), "%s", t4);
                snprintf(tk->title, sizeof(tk->title), "%s", t5);
            }
        }
    } else if (strncmp(line, "TASKEND ", 8) == 0) {
        const char *oname = line + 8;
        for (int i = 0; i < st->n_outputs; i++) {
            struct bar_output *bo = st->outputs[i];
            if (bo->out_name[0] && strcmp(bo->out_name, oname) == 0 && bo->in_tasks) {
                bo->n_tasks = bo->n_pending_tasks;
                if (bo->n_tasks > 0) {
                    memcpy(bo->tasks, bo->pending_tasks, (size_t)bo->n_tasks * sizeof(struct task_item));
                }
                bo->in_tasks = false;
                if (st->tip_output == bo && st->tip_layer && st->tip_is_task) {
                    bool still_exists = false;
                    for (int ti = 0; ti < bo->n_tasks; ti++) {
                        const char *cand = bo->tasks[ti].title[0] ? bo->tasks[ti].title : bo->tasks[ti].app;
                        if (strcmp(cand, st->hover_tooltip) == 0) { still_exists = true; break; }
                    }
                    if (!still_exists) hide_tooltip(st);
                }
                bo->need_redraw = true;
            }
        }
    } else if (strncmp(line, "WINCNT ", 7) == 0) {
        char oname[64] = {0};
        int cnt = 0;
        if (sscanf(line + 7, "%63s %d", oname, &cnt) == 2) {
            if (cnt < 0) cnt = 0;
            for (int i = 0; i < st->n_outputs; i++) {
                struct bar_output *bo = st->outputs[i];
                if (bo->out_name[0] && strcmp(bo->out_name, oname) == 0) {
                    bo->win_count = cnt;
                    bo->need_redraw = true;
                }
            }
        }
    } else if (strncmp(line, "OUTSTATE ", 9) == 0) {
        char oname[64] = {0}, mode[16] = {0}, layout[16] = {0}, title[160] = {0};
        int ox = 0, oy = 0, ow = 0, oh = 0, ws = 1;
        unsigned occ = 0, urg = 0;
        int got = sscanf(line, "OUTSTATE %63s %d %d %d %d %d %u %u %15s %15s %159[^\n]",
                         oname, &ox, &oy, &ow, &oh, &ws, &occ, &urg, mode, layout, title);
        if (got >= 10) {
            for (int i = 0; i < st->n_outputs; i++) {
                struct bar_output *bo = st->outputs[i];
                if (!bo->out_name[0] || strcmp(bo->out_name, oname) != 0) continue;
                bo->has_outstate = true;
                bo->out_x = ox;
                bo->out_y = oy;
                bo->out_w = ow;
                bo->out_h = oh;
                bo->cur_ws = ws;
                bo->occ_mask = occ;
                bo->urgent_mask = urg;
                snprintf(bo->mode_tag, sizeof(bo->mode_tag), "%s", mode);
                snprintf(bo->layout_tag, sizeof(bo->layout_tag), "%s", layout);
                snprintf(bo->title, sizeof(bo->title), "%s", got >= 11 ? title : "");
                bo->need_redraw = true;
            }
        }
    } else if (strncmp(line, "STATE ", 6) == 0) {
        int ws = 1;
        unsigned occ = 0, urg = 0;
        char mode[16] = {0}, theme[64] = {0}, kb[16] = {0}, layout[16] = {0}, title[160] = {0};
        int got = sscanf(line, "STATE %d %u %u %15s %63s %15s %15s %159[^\n]",
                         &ws, &occ, &urg, mode, theme, kb, layout, title);
        if (got >= 7) {
            st->cur_ws = ws;
            st->occ_mask = occ;
            st->urgent_mask = urg;
            snprintf(st->mode_tag, sizeof(st->mode_tag), "%s", mode);
            snprintf(st->kb_tag, sizeof(st->kb_tag), "%s", kb);
            snprintf(st->layout_tag, sizeof(st->layout_tag), "%s", layout);
            snprintf(st->title, sizeof(st->title), "%s", got >= 8 ? title : "");
            char norm_theme[64];
            snprintf(norm_theme, sizeof(norm_theme), "%s", st->theme.name);
            for (char *p = norm_theme; *p; p++) {
                if ((unsigned char)*p <= ' ') *p = '-';
            }
            if (strcmp(theme, norm_theme) != 0) {
                reload_theme_and_ui(st);
            } else {
                mark_all_dirty(st, false);
            }
        }
    }
}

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

    size_t pos = 0;
    while (pos < (size_t)n) {
        if (st->ipc_discard) {
            char *nl = memchr(tmp + pos, '\n', (size_t)n - pos);
            if (!nl) return;
            pos = (size_t)(nl - tmp) + 1;
            st->ipc_discard = false;
            continue;
        }
        char *nl = memchr(tmp + pos, '\n', (size_t)n - pos);
        size_t chunk = nl ? (size_t)(nl - (tmp + pos)) : ((size_t)n - pos);
        if (st->ipc_len + chunk >= sizeof(st->ipc_buf)) {
            st->ipc_len = 0;
            if (!nl) {
                st->ipc_discard = true;
                return;
            }
            pos = (size_t)(nl - tmp) + 1;
            continue;
        }
        memcpy(st->ipc_buf + st->ipc_len, tmp + pos, chunk);
        st->ipc_len += chunk;
        st->ipc_buf[st->ipc_len] = '\0';
        if (nl) {
            handle_ipc_line(st, st->ipc_buf);
            st->ipc_len = 0;
            pos = (size_t)(nl - tmp) + 1;
        } else {
            break;
        }
    }
}

int main(void) {
    setlocale(LC_TIME, "");
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = {0};
    sa.sa_handler = on_sigusr1;
    sigaction(SIGUSR1, &sa, NULL);
    struct sigaction sc = {0};
    sc.sa_handler = on_sigchld;
    sc.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sc, NULL);

    struct bar_state st = {0};
    st.ipc_fd = -1;
    st.cur_ws = 1;
    st.have_wpctl = cmd_exists("wpctl");
    st.have_makoctl = cmd_exists("makoctl");
    st.have_playerctl = cmd_exists("playerctl");
    st.have_iwctl = cmd_exists("iwctl");

    struct {
        char *buf;
        size_t cap;
    } cbufs[CMD_COUNT] = {
        {st.cmd_buf_vol, sizeof(st.cmd_buf_vol)},
        {st.cmd_buf_vol_act, sizeof(st.cmd_buf_vol_act)},
        {st.cmd_buf_audio, sizeof(st.cmd_buf_audio)},
        {st.cmd_buf_dnd, sizeof(st.cmd_buf_dnd)},
        {st.cmd_buf_mpris_s, sizeof(st.cmd_buf_mpris_s)},
        {st.cmd_buf_mpris_t, sizeof(st.cmd_buf_mpris_t)},
        {st.cmd_buf_wifi, sizeof(st.cmd_buf_wifi)},
    };
    for (int i = 0; i < CMD_COUNT; i++) {
        st.cmds[i].pid = -1;
        st.cmds[i].fd = -1;
        st.cmds[i].buf = cbufs[i].buf;
        st.cmds[i].cap = cbufs[i].cap;
    }

    cruor_theme_load(&st.theme);
    load_bar_fonts(&st);
    update_cpu_pct(&st);
    update_battery(&st);
    update_temp(&st);
    trigger_vol_status(&st);
    trigger_audio_list(&st);
    update_net_bt_status(&st);
    trigger_dnd_mpris(&st);

    st.display = wl_display_connect(NULL);
    if (!st.display) {
        fprintf(stderr, "cruorbar: failed to connect to Wayland display\n");
        return 1;
    }
    set_cloexec(wl_display_get_fd(st.display));

    st.registry = wl_display_get_registry(st.display);
    wl_registry_add_listener(st.registry, &reg_listener, &st);
    wl_display_roundtrip(st.display);
    if (!st.compositor || !st.shm || !st.layer_shell) {
        fprintf(stderr, "cruorbar: missing compositor/shm/layer-shell globals\n");
        return 1;
    }

    apply_layer_layout_all(&st);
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
    for (int i = 0; i < st.n_outputs; i++) {
        if (st.outputs[i]->need_redraw) render_bar_output(st.outputs[i], true);
    }
    wl_display_flush(st.display);

    int wl_fd = wl_display_get_fd(st.display);

    while (1) {
        if (g_chld) {
            g_chld = 0;
            int wstatus = 0;
            pid_t cpid;
            while ((cpid = waitpid(-1, &wstatus, WNOHANG)) > 0) {
                for (int i = 0; i < CMD_COUNT; i++) {
                    if (st.cmds[i].pid == cpid) {
                        st.cmds[i].pid = -1;
                        st.cmds[i].exited = true;
                        st.cmds[i].status = wstatus;
                        async_cmd_maybe_finish(&st, (enum async_cmd_id)i);
                        break;
                    }
                }
                if (st.sni) cruor_sni_on_child(st.sni, cpid, wstatus);
            }
        }
        async_cmds_check_timeout(&st);
        if (st.sni) cruor_sni_tick(st.sni);

        if (g_reload) {
            g_reload = 0;
            reload_theme_and_ui(&st);
        }
        if (st.osd_until_ms > 0 && now_mono_ms() >= st.osd_until_ms) {
            st.osd_until_ms = 0;
            mark_all_dirty(&st, false);
        }
        for (int i = 0; i < st.n_outputs; i++) {
            if (st.outputs[i]->need_redraw) render_bar_output(st.outputs[i], false);
        }
        if (st.pop_need_redraw && !st.pop_slot.busy && st.pop_kind != POPUP_NONE) {
            render_popup(&st);
        }

        while (wl_display_prepare_read(st.display) != 0) {
            wl_display_dispatch_pending(st.display);
        }
        int flush_rc = wl_display_flush(st.display);
        bool want_wl_out = false;
        if (flush_rc < 0) {
            if (errno == EAGAIN) want_wl_out = true;
            else {
                wl_display_cancel_read(st.display);
                break;
            }
        }

        struct pollfd fds[5 + CMD_COUNT];
        int nfds = 0;
        int wl_idx = nfds++;
        fds[wl_idx] = (struct pollfd){.fd = wl_fd, .events = (short)(POLLIN | (want_wl_out ? POLLOUT : 0))};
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
            fds[sni_idx] = (struct pollfd){.fd = sni_fd, .events = POLLIN | POLLHUP | POLLERR};
        }
        int menu_idx = -1;
        int menu_fd = cruor_sni_menu_fd(st.sni);
        if (menu_fd >= 0) {
            menu_idx = nfds++;
            fds[menu_idx] = (struct pollfd){.fd = menu_fd, .events = POLLIN | POLLHUP | POLLERR};
        }
        int cmd_idx[CMD_COUNT];
        bool any_cmd = false;
        for (int i = 0; i < CMD_COUNT; i++) {
            cmd_idx[i] = -1;
            if (st.cmds[i].active && st.cmds[i].fd >= 0) {
                cmd_idx[i] = nfds++;
                fds[cmd_idx[i]] = (struct pollfd){.fd = st.cmds[i].fd, .events = POLLIN | POLLHUP | POLLERR};
                any_cmd = true;
            }
        }

        int timeout = (st.osd_until_ms > 0 || any_cmd) ? 250 : 2000;
        int rc = poll(fds, (nfds_t)nfds, timeout);
        if (rc >= 0 && (fds[wl_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (fds[wl_idx].revents & (POLLHUP | POLLERR)) {
                wl_display_cancel_read(st.display);
                break;
            }
            if (wl_display_read_events(st.display) < 0) break;
            if (wl_display_dispatch_pending(st.display) < 0) break;
        } else {
            wl_display_cancel_read(st.display);
            if (rc < 0 && errno != EINTR) break;
            if (wl_display_dispatch_pending(st.display) < 0) break;
        }

        if (rc > 0) {
            if (t_idx >= 0 && (fds[t_idx].revents & POLLIN)) {
                uint64_t exp = 0;
                while (read(tfd, &exp, sizeof(exp)) > 0) {}
                st.tick++;
                update_cpu_pct(&st);
                update_battery(&st);
                update_temp(&st);
                if (!st.sni && (st.tick % 10) == 0) {
                    st.sni = cruor_sni_init();
                }
                if ((st.tick % 15) == 0) {
                    if (!st.have_wpctl) st.have_wpctl = cmd_exists("wpctl");
                    if (!st.have_makoctl) st.have_makoctl = cmd_exists("makoctl");
                    if (!st.have_playerctl) st.have_playerctl = cmd_exists("playerctl");
                    if (!st.have_iwctl) st.have_iwctl = cmd_exists("iwctl");
                }
                if (bar_has_module(&st.theme, "vol")) {
                    trigger_vol_status(&st);
                    bool need_audio_retry = (!st.audio_ready_seen && st.tick < 10) ||
                                            (strcmp(st.vol_str, "NO AUDIO") == 0 && (st.tick % 3) == 0);
                    if (need_audio_retry || (st.tick % 6) == 0) trigger_audio_list(&st);
                }
                if ((st.tick % 2) == 0 && (bar_has_module(&st.theme, "dnd") || bar_has_module(&st.theme, "mpris"))) {
                    trigger_dnd_mpris(&st);
                }
                if ((st.tick % 3) == 0 && (bar_has_module(&st.theme, "net") || bar_has_module(&st.theme, "bt"))) {
                    update_net_bt_status(&st);
                }
                mark_all_dirty(&st, false);
            }
            if (ipc_idx >= 0 && (fds[ipc_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
                process_ipc(&st);
            }
            if (sni_idx >= 0 && (fds[sni_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
                if (cruor_sni_dispatch(st.sni)) {
                    if (st.hover_tooltip[0]) {
                        st.hover_tooltip[0] = '\0';
                        st.hover_output = NULL;
                    }
                    mark_all_dirty(&st, false);
                }
            }
            if (menu_idx >= 0 && (fds[menu_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
                cruor_sni_menu_dispatch(st.sni);
            }
            for (int i = 0; i < CMD_COUNT; i++) {
                if (cmd_idx[i] >= 0 && (fds[cmd_idx[i]].revents & (POLLIN | POLLHUP | POLLERR))) {
                    async_cmd_drain(&st, (enum async_cmd_id)i);
                }
            }
        }
        if (st.ipc_fd < 0) ipc_connect(&st, false);
    }

    for (int i = 0; i < CMD_COUNT; i++) async_cmd_cancel(&st.cmds[i]);
    hide_tooltip(&st);
    close_popup(&st);
    while (st.n_outputs > 0) destroy_bar_output(st.outputs[st.n_outputs - 1]);
    cruor_sni_destroy(st.sni);
    if (st.pointer) wl_pointer_destroy(st.pointer);
    if (st.keyboard) wl_keyboard_destroy(st.keyboard);
    if (st.seat) wl_seat_destroy(st.seat);
    if (st.viewporter) wp_viewporter_destroy(st.viewporter);
    if (st.layer_shell) zwlr_layer_shell_v1_destroy(st.layer_shell);
    if (st.shm) wl_shm_destroy(st.shm);
    if (st.compositor) wl_compositor_destroy(st.compositor);
    if (st.registry) wl_registry_destroy(st.registry);
    wl_display_disconnect(st.display);
    if (st.font_main) pango_font_description_free(st.font_main);
    if (st.font_small) pango_font_description_free(st.font_small);
    if (tfd >= 0) close(tfd);
    return 0;
}
