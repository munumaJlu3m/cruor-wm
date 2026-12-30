#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "cruorbar_sni.h"

#include <stddef.h>

#ifdef HAVE_DBUS_SNI

#include <cairo/cairo.h>
#include <dbus/dbus.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WATCHER_BUS "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define WATCHER_IFACE "org.kde.StatusNotifierWatcher"
#define ITEM_IFACE "org.kde.StatusNotifierItem"
#define MENU_IFACE "com.canonical.dbusmenu"

struct sni_req_ctx {
    struct cruor_sni *sni;
    DBusPendingCall *pc;
    struct sni_req_ctx *prev;
    struct sni_req_ctx *next;
    char bus[128];
    char path[128];
    char menu_path[128];
    int click_x;
    int click_y;
};

struct sni_svg_job {
    pid_t pid;
    int64_t start_ms;
    char bus[128];
    char path[128];
    char tmp_png[256];
};

struct cruor_sni {
    DBusConnection *conn;
    int fd;
    bool owns_watcher;
    struct cruor_sni_item items[CRUOR_SNI_MAX_ITEMS];
    int n_items;
    unsigned rev;
    bool dirty;
    struct sni_req_ctx *pending_head;
    struct sni_svg_job svg_jobs[CRUOR_SNI_MAX_ITEMS];
    pid_t menu_pid;
    int menu_fd;
    char menu_out[4096];
    size_t menu_out_len;
    bool menu_eof;
    bool menu_exited;
    int menu_status;
    char menu_bus[128];
    char menu_path[128];
};

static void close_extra_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (d) {
        int dfd = dirfd(d);
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            int fd = atoi(ent->d_name);
            if (fd > 2 && fd != dfd) close(fd);
        }
        closedir(d);
        return;
    }
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd <= 0 || max_fd > 1024) max_fd = 256;
    for (int fd = 3; fd < max_fd; fd++) close(fd);
}

static void track_pending(struct cruor_sni *sni, struct sni_req_ctx *ctx, DBusPendingCall *pc) {
    ctx->pc = pc;
    ctx->prev = NULL;
    ctx->next = sni->pending_head;
    if (sni->pending_head) sni->pending_head->prev = ctx;
    sni->pending_head = ctx;
}

static void untrack_pending(struct sni_req_ctx *ctx) {
    if (!ctx || !ctx->sni) return;
    if (ctx->prev) ctx->prev->next = ctx->next;
    else if (ctx->sni->pending_head == ctx) ctx->sni->pending_head = ctx->next;
    if (ctx->next) ctx->next->prev = ctx->prev;
    ctx->prev = NULL;
    ctx->next = NULL;
    ctx->pc = NULL;
}

static void close_active_menu(struct cruor_sni *sni, bool kill_proc) {
    if (sni->menu_fd >= 0) {
        close(sni->menu_fd);
        sni->menu_fd = -1;
    }
    if (sni->menu_pid > 0 && kill_proc && !sni->menu_exited) {
        kill(sni->menu_pid, SIGTERM);
    }
    sni->menu_pid = -1;
    sni->menu_out[0] = '\0';
    sni->menu_out_len = 0;
    sni->menu_eof = false;
    sni->menu_exited = false;
    sni->menu_status = 0;
    sni->menu_bus[0] = '\0';
    sni->menu_path[0] = '\0';
}

static void bump_dirty(struct cruor_sni *sni) {
    sni->rev++;
    sni->dirty = true;
}

static int find_item(struct cruor_sni *sni, const char *bus, const char *path) {
    for (int i = 0; i < sni->n_items; i++) {
        if (strcmp(sni->items[i].bus, bus) == 0 && (!path || strcmp(sni->items[i].path, path) == 0)) {
            return i;
        }
    }
    return -1;
}

static void emit_watcher_signal(struct cruor_sni *sni, const char *sig, const char *id) {
    if (!sni->owns_watcher) return;
    DBusMessage *msg = dbus_message_new_signal(WATCHER_PATH, WATCHER_IFACE, sig);
    if (!msg) return;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &id, DBUS_TYPE_INVALID);
    dbus_connection_send(sni->conn, msg, NULL);
    dbus_message_unref(msg);
}

static void remove_by_name_or_owner(struct cruor_sni *sni, const char *name, const char *old_own) {
    for (int i = 0; i < sni->n_items; ) {
        bool match_name = (name && *name && strcmp(sni->items[i].bus, name) == 0);
        bool match_owner = (old_own && *old_own && sni->items[i].owner[0] &&
                            strcmp(sni->items[i].owner, old_own) == 0);
        if (match_name || match_owner) {
            char full_id[260];
            snprintf(full_id, sizeof(full_id), "%s%s", sni->items[i].bus, sni->items[i].path);
            for (int j = i; j < sni->n_items - 1; j++) sni->items[j] = sni->items[j + 1];
            sni->n_items--;
            bump_dirty(sni);
            emit_watcher_signal(sni, "StatusNotifierItemUnregistered", full_id);
        } else {
            i++;
        }
    }
}

static int64_t now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void scale_argb_icon(struct cruor_sni_item *it, int sw, int sh, const uint8_t *bytes, int nbytes) {
    if (sw <= 0 || sh <= 0 || sw > 1024 || sh > 1024) return;
    int64_t need = (int64_t)sw * (int64_t)sh * 4;
    if (need <= 0 || (int64_t)nbytes < need) return;
    uint32_t *tmp = malloc((size_t)sw * (size_t)sh * 4);
    if (!tmp) return;
    for (int i = 0; i < sw * sh; i++) {
        size_t off = (size_t)i * 4;
        uint32_t a = bytes[off + 0];
        uint32_t r = bytes[off + 1];
        uint32_t g = bytes[off + 2];
        uint32_t b = bytes[off + 3];
        if (a < 255) {
            r = (r * a + 127) / 255;
            g = (g * a + 127) / 255;
            b = (b * a + 127) / 255;
        }
        tmp[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    cairo_surface_t *src = cairo_image_surface_create_for_data(
        (unsigned char *)tmp, CAIRO_FORMAT_ARGB32, sw, sh, sw * 4);
    cairo_surface_t *dst = cairo_image_surface_create_for_data(
        (unsigned char *)it->icon_argb, CAIRO_FORMAT_ARGB32,
        CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX * 4);
    cairo_t *cr = cairo_create(dst);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, (double)CRUOR_SNI_ICON_PX / (double)sw, (double)CRUOR_SNI_ICON_PX / (double)sh);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(dst);
    cairo_surface_destroy(dst);
    cairo_surface_destroy(src);
    free(tmp);
    it->has_icon = true;
}

struct png_fd_ctx {
    int fd;
    size_t remaining;
};

static cairo_status_t png_read_from_fd(void *closure, unsigned char *data, unsigned int length) {
    struct png_fd_ctx *ctx = closure;
    if (length > ctx->remaining) return CAIRO_STATUS_READ_ERROR;
    size_t off = 0;
    while (off < length) {
        ssize_t n = read(ctx->fd, data + off, length - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return CAIRO_STATUS_READ_ERROR;
        }
        if (n == 0) return CAIRO_STATUS_READ_ERROR;
        off += (size_t)n;
    }
    ctx->remaining -= length;
    return CAIRO_STATUS_SUCCESS;
}

static bool load_icon_from_png_fd(struct cruor_sni_item *it, int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 4 * 1024 * 1024) {
        return false;
    }
    struct png_fd_ctx ctx = { .fd = fd, .remaining = (size_t)st.st_size };
    cairo_surface_t *src = cairo_image_surface_create_from_png_stream(png_read_from_fd, &ctx);
    if (!src || cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        if (src) cairo_surface_destroy(src);
        return false;
    }
    int sw = cairo_image_surface_get_width(src);
    int sh = cairo_image_surface_get_height(src);
    if (sw <= 0 || sh <= 0 || sw > 1024 || sh > 1024) {
        cairo_surface_destroy(src);
        return false;
    }
    cairo_surface_t *dst = cairo_image_surface_create_for_data(
        (unsigned char *)it->icon_argb, CAIRO_FORMAT_ARGB32,
        CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX, CRUOR_SNI_ICON_PX * 4);
    cairo_t *cr = cairo_create(dst);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, (double)CRUOR_SNI_ICON_PX / (double)sw, (double)CRUOR_SNI_ICON_PX / (double)sh);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(dst);
    cairo_surface_destroy(dst);
    cairo_surface_destroy(src);
    it->has_icon = true;
    return true;
}

static bool load_icon_from_png(struct cruor_sni_item *it, const char *png_path) {
    int fd = open(png_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = load_icon_from_png_fd(it, fd);
    close(fd);
    return ok;
}

static bool has_suffix_ci(const char *s, const char *suf) {
    size_t ls = strlen(s), lf = strlen(suf);
    if (ls < lf) return false;
    return strcasecmp(s + ls - lf, suf) == 0;
}

static bool try_convert_svg_async(struct cruor_sni *sni, struct cruor_sni_item *it, const char *svg_path) {
    static int checked_tool = -1;
    static const char *tool = NULL;
    if (checked_tool < 0) {
        checked_tool = 1;
        if (access("/usr/bin/rsvg-convert", X_OK) == 0) tool = "/usr/bin/rsvg-convert";
        else if (access("/usr/bin/magick", X_OK) == 0) tool = "/usr/bin/magick";
    }
    if (!tool || !sni) return false;

    int slot = -1;
    for (int i = 0; i < CRUOR_SNI_MAX_ITEMS; i++) {
        if (sni->svg_jobs[i].pid > 0 &&
            strcmp(sni->svg_jobs[i].bus, it->bus) == 0 &&
            strcmp(sni->svg_jobs[i].path, it->path) == 0) {
            kill(sni->svg_jobs[i].pid, SIGKILL);
            if (sni->svg_jobs[i].tmp_png[0]) unlink(sni->svg_jobs[i].tmp_png);
            sni->svg_jobs[i].pid = -1;
            sni->svg_jobs[i].tmp_png[0] = '\0';
            slot = i;
            break;
        }
        if (slot < 0 && sni->svg_jobs[i].pid <= 0) slot = i;
    }
    if (slot < 0) return false;

    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    char tmpl[256];
    int tn = snprintf(tmpl, sizeof(tmpl), "%s/cruor-sni-XXXXXX.png", rt);
    if (tn < 0 || (size_t)tn >= sizeof(tmpl)) return false;
    int fd = mkstemps(tmpl, 4);
    if (fd < 0) return false;
    close(fd);

    pid_t pid = fork();
    if (pid == 0) {
        close_extra_fds();
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); close(dn); }
        if (strstr(tool, "rsvg-convert")) {
            execl(tool, tool, "-w", "32", "-h", "32", "-o", tmpl, svg_path, (char *)NULL);
        } else {
            execl(tool, tool, "-background", "none", "-resize", "32x32", svg_path, tmpl, (char *)NULL);
        }
        _exit(127);
    }
    if (pid < 0) {
        unlink(tmpl);
        return false;
    }
    struct sni_svg_job *j = &sni->svg_jobs[slot];
    j->pid = pid;
    j->start_ms = now_mono_ms();
    snprintf(j->bus, sizeof(j->bus), "%s", it->bus);
    snprintf(j->path, sizeof(j->path), "%s", it->path);
    snprintf(j->tmp_png, sizeof(j->tmp_png), "%s", tmpl);
    return true;
}

static bool try_icon_file_nofollow(struct cruor_sni *sni, struct cruor_sni_item *it, const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return false;
    }
    if (has_suffix_ci(path, ".svg")) {
        close(fd);
        return try_convert_svg_async(sni, it, path);
    }
    bool ok = load_icon_from_png_fd(it, fd);
    close(fd);
    return ok;
}

static bool try_icon_file(struct cruor_sni *sni, struct cruor_sni_item *it, const char *path) {
    if (access(path, R_OK) != 0) return false;
    if (has_suffix_ci(path, ".svg")) return try_convert_svg_async(sni, it, path);
    return load_icon_from_png(it, path);
}

static bool has_dotdot_segment(const char *path) {
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        const char *seg = p;
        while (*p && *p != '/') p++;
        if (p - seg == 2 && seg[0] == '.' && seg[1] == '.') {
            return true;
        }
    }
    return false;
}

static void resolve_icon_name(struct cruor_sni *sni, struct cruor_sni_item *it) {
    if (!it->icon_name[0]) return;
    if (has_dotdot_segment(it->icon_name)) {
        return;
    }
    if (it->icon_name[0] == '/') {
        if (has_suffix_ci(it->icon_name, ".png") || has_suffix_ci(it->icon_name, ".svg")) {
            try_icon_file_nofollow(sni, it, it->icon_name);
        }
        return;
    }
    if (strchr(it->icon_name, '/') != NULL) {
        return;
    }
    char p[512];
    if (it->icon_theme_path[0] && !has_dotdot_segment(it->icon_theme_path)) {
        snprintf(p, sizeof(p), "%s/%s.png", it->icon_theme_path, it->icon_name);
        if (try_icon_file_nofollow(sni, it, p)) return;
        snprintf(p, sizeof(p), "%s/%s.svg", it->icon_theme_path, it->icon_name);
        if (try_icon_file_nofollow(sni, it, p)) return;
    }
    static const char *sizes[] = {"16x16", "22x22", "24x24", "32x32", "48x48", "64x64", "128x128", "256x256", NULL};
    static const char *themes[] = {"hicolor", "Adwaita", "Papirus", "Papirus-Dark", "breeze", "breeze-dark", "HighContrast", NULL};
    const char *home = getenv("HOME");
    for (int ti = 0; themes[ti]; ti++) {
        for (int si = 0; sizes[si]; si++) {
            if (home && *home) {
                snprintf(p, sizeof(p), "%s/.local/share/icons/%s/%s/apps/%s.png",
                         home, themes[ti], sizes[si], it->icon_name);
                if (try_icon_file(sni, it, p)) return;
            }
            snprintf(p, sizeof(p), "/usr/share/icons/%s/%s/apps/%s.png",
                     themes[ti], sizes[si], it->icon_name);
            if (try_icon_file(sni, it, p)) return;
            snprintf(p, sizeof(p), "/usr/share/icons/%s/%s/status/%s.png",
                     themes[ti], sizes[si], it->icon_name);
            if (try_icon_file(sni, it, p)) return;
        }
    }
    snprintf(p, sizeof(p), "/usr/share/pixmaps/%s.png", it->icon_name);
    if (try_icon_file(sni, it, p)) return;
    snprintf(p, sizeof(p), "/usr/share/pixmaps/%s.svg", it->icon_name);
    if (try_icon_file(sni, it, p)) return;
    for (int ti = 0; themes[ti]; ti++) {
        if (home && *home) {
            snprintf(p, sizeof(p), "%s/.local/share/icons/%s/scalable/apps/%s.svg",
                     home, themes[ti], it->icon_name);
            if (try_icon_file(sni, it, p)) return;
        }
        snprintf(p, sizeof(p), "/usr/share/icons/%s/scalable/apps/%s.svg",
                 themes[ti], it->icon_name);
        if (try_icon_file(sni, it, p)) return;
        snprintf(p, sizeof(p), "/usr/share/icons/%s/scalable/status/%s.svg",
                 themes[ti], it->icon_name);
        if (try_icon_file(sni, it, p)) return;
    }
}

static void parse_pixmap_array(DBusMessageIter *var, struct cruor_sni_item *it, bool *got_pixmap) {
    DBusMessageIter pics, st, px;
    int best_w = 0;
    dbus_message_iter_recurse(var, &pics);
    while (dbus_message_iter_get_arg_type(&pics) == DBUS_TYPE_STRUCT) {
        dbus_message_iter_recurse(&pics, &st);
        dbus_int32_t w = 0, h = 0;
        if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_INT32) {
            dbus_message_iter_get_basic(&st, &w);
            dbus_message_iter_next(&st);
        }
        if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_INT32) {
            dbus_message_iter_get_basic(&st, &h);
            dbus_message_iter_next(&st);
        }
        if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_ARRAY && w > 0 && h > 0 && w <= 1024 && h <= 1024 && w >= best_w) {
            const uint8_t *bytes = NULL;
            int nbytes = 0;
            dbus_message_iter_recurse(&st, &px);
            dbus_message_iter_get_fixed_array(&px, &bytes, &nbytes);
            int64_t need = (int64_t)w * (int64_t)h * 4;
            if (bytes && need > 0 && (int64_t)nbytes >= need) {
                scale_argb_icon(it, w, h, bytes, nbytes);
                best_w = w;
                *got_pixmap = true;
            }
        }
        dbus_message_iter_next(&pics);
    }
}

static void on_props_reply(DBusPendingCall *pc, void *user_data) {
    struct sni_req_ctx *ctx = user_data;
    struct cruor_sni *sni = ctx->sni;
    untrack_pending(ctx);
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if (!reply || dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN) {
        if (reply) dbus_message_unref(reply);
        free(ctx);
        return;
    }
    int idx = find_item(sni, ctx->bus, ctx->path);
    if (idx < 0) {
        dbus_message_unref(reply);
        free(ctx);
        return;
    }
    struct cruor_sni_item *it = &sni->items[idx];
    bool saw_pixmap_prop = false;
    bool got_pixmap = false;
    bool got_attn_pixmap = false;
    bool status_seen = false;
    bool is_attention = false;
    char new_icon_name[128] = {0};
    char new_theme_path[256] = {0};
    char new_tooltip[96] = {0};
    bool saw_theme_path = false;
    bool saw_tooltip = false;
    struct cruor_sni_item attn_tmp = {0};

    DBusMessageIter iter, arr, entry, var;
    if (dbus_message_iter_init(reply, &iter) && dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_ARRAY) {
        dbus_message_iter_recurse(&iter, &arr);
        while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
            dbus_message_iter_recurse(&arr, &entry);
            const char *key = NULL;
            if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&entry, &key);
                dbus_message_iter_next(&entry);
                if (key && dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
                    dbus_message_iter_recurse(&entry, &var);
                    int vtype = dbus_message_iter_get_arg_type(&var);
                    if ((strcmp(key, "Id") == 0 || strcmp(key, "Title") == 0) && vtype == DBUS_TYPE_STRING) {
                        const char *val = NULL;
                        dbus_message_iter_get_basic(&var, &val);
                        if (val && *val && (strcmp(key, "Title") == 0 || !it->label[0] || strcmp(it->label, "?") == 0)) {
                            snprintf(it->label, sizeof(it->label), "%s", val);
                        }
                    } else if (strcmp(key, "Status") == 0 && vtype == DBUS_TYPE_STRING) {
                        const char *val = NULL;
                        dbus_message_iter_get_basic(&var, &val);
                        status_seen = true;
                        if (val && strcmp(val, "NeedsAttention") == 0) is_attention = true;
                    } else if (strcmp(key, "IconName") == 0 && vtype == DBUS_TYPE_STRING) {
                        const char *val = NULL;
                        dbus_message_iter_get_basic(&var, &val);
                        if (val) snprintf(new_icon_name, sizeof(new_icon_name), "%s", val);
                    } else if (strcmp(key, "IconThemePath") == 0 && vtype == DBUS_TYPE_STRING) {
                        const char *val = NULL;
                        dbus_message_iter_get_basic(&var, &val);
                        saw_theme_path = true;
                        if (val) snprintf(new_theme_path, sizeof(new_theme_path), "%s", val);
                    } else if (strcmp(key, "ToolTip") == 0 && vtype == DBUS_TYPE_STRUCT) {
                        DBusMessageIter tt;
                        dbus_message_iter_recurse(&var, &tt);
                        if (dbus_message_iter_get_arg_type(&tt) == DBUS_TYPE_STRING) dbus_message_iter_next(&tt);
                        if (dbus_message_iter_get_arg_type(&tt) == DBUS_TYPE_ARRAY) dbus_message_iter_next(&tt);
                        if (dbus_message_iter_get_arg_type(&tt) == DBUS_TYPE_STRING) {
                            const char *val = NULL;
                            dbus_message_iter_get_basic(&tt, &val);
                            saw_tooltip = true;
                            if (val && *val) snprintf(new_tooltip, sizeof(new_tooltip), "%s", val);
                        }
                    } else if (strcmp(key, "Menu") == 0 && vtype == DBUS_TYPE_OBJECT_PATH) {
                        const char *val = NULL;
                        dbus_message_iter_get_basic(&var, &val);
                        if (val && *val && strcmp(val, "/") != 0) {
                            snprintf(it->menu_path, sizeof(it->menu_path), "%s", val);
                        } else {
                            it->menu_path[0] = '\0';
                        }
                    } else if (strcmp(key, "IconPixmap") == 0 && vtype == DBUS_TYPE_ARRAY) {
                        saw_pixmap_prop = true;
                        parse_pixmap_array(&var, it, &got_pixmap);
                    } else if (strcmp(key, "AttentionIconPixmap") == 0 && vtype == DBUS_TYPE_ARRAY) {
                        parse_pixmap_array(&var, &attn_tmp, &got_attn_pixmap);
                    }
                }
            }
            dbus_message_iter_next(&arr);
        }
    }
    if (saw_theme_path) snprintf(it->icon_theme_path, sizeof(it->icon_theme_path), "%s", new_theme_path);
    if (saw_tooltip) snprintf(it->tooltip, sizeof(it->tooltip), "%s", new_tooltip);
    if (is_attention && got_attn_pixmap) {
        memcpy(it->icon_argb, attn_tmp.icon_argb, sizeof(it->icon_argb));
        it->has_icon = true;
        it->was_attention = true;
    } else if (status_seen && !is_attention && it->was_attention && !got_pixmap) {
        it->has_icon = false;
        memset(it->icon_argb, 0, sizeof(it->icon_argb));
        it->was_attention = false;
        if (!new_icon_name[0] && it->icon_name[0]) {
            resolve_icon_name(sni, it);
        }
    } else if (got_pixmap) {
        it->was_attention = false;
    } else if (saw_pixmap_prop && !got_pixmap) {
        it->has_icon = false;
        memset(it->icon_argb, 0, sizeof(it->icon_argb));
        it->was_attention = false;
    }
    if (new_icon_name[0]) {
        bool name_changed = (strcmp(it->icon_name, new_icon_name) != 0);
        snprintf(it->icon_name, sizeof(it->icon_name), "%s", new_icon_name);
        if (!got_pixmap && !(is_attention && got_attn_pixmap) && (name_changed || !it->has_icon)) {
            it->has_icon = false;
            resolve_icon_name(sni, it);
        }
    } else if (!got_pixmap && saw_pixmap_prop && !(is_attention && got_attn_pixmap)) {
        it->icon_name[0] = '\0';
    }
    bump_dirty(sni);
    dbus_message_unref(reply);
    free(ctx);
}

static void request_item_props_async(struct cruor_sni *sni, const struct cruor_sni_item *it) {
    DBusMessage *msg = dbus_message_new_method_call(it->bus, it->path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!msg) return;
    const char *iface = ITEM_IFACE;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID);
    DBusPendingCall *pc = NULL;
    if (!dbus_connection_send_with_reply(sni->conn, msg, &pc, 1500) || !pc) {
        dbus_message_unref(msg);
        return;
    }
    dbus_message_unref(msg);
    struct sni_req_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        dbus_pending_call_cancel(pc);
        dbus_pending_call_unref(pc);
        return;
    }
    ctx->sni = sni;
    snprintf(ctx->bus, sizeof(ctx->bus), "%s", it->bus);
    snprintf(ctx->path, sizeof(ctx->path), "%s", it->path);
    track_pending(sni, ctx, pc);
    dbus_pending_call_set_notify(pc, on_props_reply, ctx, NULL);
}

static void on_owner_reply(DBusPendingCall *pc, void *user_data) {
    struct sni_req_ctx *ctx = user_data;
    struct cruor_sni *sni = ctx->sni;
    untrack_pending(ctx);
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if (reply && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
        const char *own = NULL;
        if (dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &own, DBUS_TYPE_INVALID) && own && *own) {
            int idx = find_item(sni, ctx->bus, ctx->path);
            if (idx >= 0) snprintf(sni->items[idx].owner, sizeof(sni->items[idx].owner), "%s", own);
        }
    }
    if (reply) dbus_message_unref(reply);
    free(ctx);
}

static void resolve_owner_async(struct cruor_sni *sni, const struct cruor_sni_item *it) {
    if (it->bus[0] == ':') return;
    DBusMessage *msg = dbus_message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                    "org.freedesktop.DBus", "GetNameOwner");
    if (!msg) return;
    const char *b = it->bus;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &b, DBUS_TYPE_INVALID);
    DBusPendingCall *pc = NULL;
    if (!dbus_connection_send_with_reply(sni->conn, msg, &pc, 1000) || !pc) {
        dbus_message_unref(msg);
        return;
    }
    dbus_message_unref(msg);
    struct sni_req_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        dbus_pending_call_cancel(pc);
        dbus_pending_call_unref(pc);
        return;
    }
    ctx->sni = sni;
    snprintf(ctx->bus, sizeof(ctx->bus), "%s", it->bus);
    snprintf(ctx->path, sizeof(ctx->path), "%s", it->path);
    track_pending(sni, ctx, pc);
    dbus_pending_call_set_notify(pc, on_owner_reply, ctx, NULL);
}

static void register_item(struct cruor_sni *sni, const char *sender, const char *service) {
    if (!service || !*service) return;
    char bus[128] = {0};
    char path[128] = "/StatusNotifierItem";
    if (service[0] == '/') {
        if (!sender || !*sender) return;
        snprintf(bus, sizeof(bus), "%s", sender);
        snprintf(path, sizeof(path), "%s", service);
    } else {
        snprintf(bus, sizeof(bus), "%s", service);
    }
    if (find_item(sni, bus, path) >= 0) return;
    if (sni->n_items >= CRUOR_SNI_MAX_ITEMS) return;

    struct cruor_sni_item *it = &sni->items[sni->n_items];
    memset(it, 0, sizeof(*it));
    snprintf(it->bus, sizeof(it->bus), "%s", bus);
    if (bus[0] == ':') snprintf(it->owner, sizeof(it->owner), "%s", bus);
    snprintf(it->path, sizeof(it->path), "%s", path);
    snprintf(it->label, sizeof(it->label), "?");
    sni->n_items++;
    bump_dirty(sni);

    request_item_props_async(sni, it);
    if (bus[0] != ':') resolve_owner_async(sni, it);

    char full_id[260];
    snprintf(full_id, sizeof(full_id), "%s%s", bus, path);
    emit_watcher_signal(sni, "StatusNotifierItemRegistered", full_id);
}

static void refresh_by_sender(struct cruor_sni *sni, const char *sender) {
    if (!sender || !*sender) return;
    for (int i = 0; i < sni->n_items; i++) {
        if (strcmp(sni->items[i].bus, sender) == 0 ||
            (sni->items[i].owner[0] && strcmp(sni->items[i].owner, sender) == 0)) {
            request_item_props_async(sni, &sni->items[i]);
        }
    }
}

static void append_prop_items(DBusMessageIter *out, struct cruor_sni *sni) {
    DBusMessageIter var, arr;
    dbus_message_iter_open_container(out, DBUS_TYPE_VARIANT, "as", &var);
    dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &arr);
    for (int i = 0; i < sni->n_items; i++) {
        char full_id[260];
        snprintf(full_id, sizeof(full_id), "%s%s", sni->items[i].bus, sni->items[i].path);
        const char *p = full_id;
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &p);
    }
    dbus_message_iter_close_container(&var, &arr);
    dbus_message_iter_close_container(out, &var);
}

static void send_menu_event(struct cruor_sni *sni, const char *bus, const char *menu_path, int32_t item_id) {
    DBusMessage *msg = dbus_message_new_method_call(bus, menu_path, MENU_IFACE, "Event");
    if (!msg) return;
    DBusMessageIter iter, var;
    const char *ev_type = "clicked";
    const char *empty = "";
    dbus_uint32_t ts = (dbus_uint32_t)time(NULL);
    dbus_message_iter_init_append(msg, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_INT32, &item_id);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &ev_type);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &empty);
    dbus_message_iter_close_container(&iter, &var);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &ts);
    dbus_connection_send(sni->conn, msg, NULL);
    dbus_connection_flush(sni->conn);
    dbus_message_unref(msg);
}

static void on_layout_reply(DBusPendingCall *pc, void *user_data);
static void send_context_menu_fallback(struct cruor_sni *sni, const char *bus, const char *path, int x, int y);

static void request_get_layout(struct cruor_sni *sni, const char *bus, const char *path,
                               const char *menu_path, int x, int y) {
    DBusMessage *msg = dbus_message_new_method_call(bus, menu_path, MENU_IFACE, "GetLayout");
    if (msg) {
        dbus_int32_t parent_id = 0;
        dbus_int32_t depth = -1;
        const char *prop_arr[5] = {"label", "enabled", "visible", "toggle-type", "toggle-state"};
        const char **pp = prop_arr;
        dbus_message_append_args(msg,
                                 DBUS_TYPE_INT32, &parent_id,
                                 DBUS_TYPE_INT32, &depth,
                                 DBUS_TYPE_ARRAY, DBUS_TYPE_STRING, &pp, 5,
                                 DBUS_TYPE_INVALID);
        DBusPendingCall *pc = NULL;
        if (dbus_connection_send_with_reply(sni->conn, msg, &pc, 1500) && pc) {
            dbus_message_unref(msg);
            struct sni_req_ctx *ctx = calloc(1, sizeof(*ctx));
            if (ctx) {
                ctx->sni = sni;
                snprintf(ctx->bus, sizeof(ctx->bus), "%s", bus);
                snprintf(ctx->path, sizeof(ctx->path), "%s", path);
                snprintf(ctx->menu_path, sizeof(ctx->menu_path), "%s", menu_path);
                ctx->click_x = x;
                ctx->click_y = y;
                track_pending(sni, ctx, pc);
                dbus_pending_call_set_notify(pc, on_layout_reply, ctx, NULL);
                dbus_connection_flush(sni->conn);
                return;
            }
            dbus_pending_call_cancel(pc);
            dbus_pending_call_unref(pc);
        } else {
            dbus_message_unref(msg);
        }
    }
    send_context_menu_fallback(sni, bus, path, x, y);
}

static void on_about_to_show_reply(DBusPendingCall *pc, void *user_data) {
    struct sni_req_ctx *ctx = user_data;
    struct cruor_sni *sni = ctx->sni;
    untrack_pending(ctx);
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if (reply) dbus_message_unref(reply);
    request_get_layout(sni, ctx->bus, ctx->path, ctx->menu_path, ctx->click_x, ctx->click_y);
    free(ctx);
}

static void request_menu_with_about_to_show(struct cruor_sni *sni, const struct cruor_sni_item *it, int x, int y) {
    DBusMessage *msg = dbus_message_new_method_call(it->bus, it->menu_path, MENU_IFACE, "AboutToShow");
    if (msg) {
        dbus_int32_t parent_id = 0;
        dbus_message_append_args(msg, DBUS_TYPE_INT32, &parent_id, DBUS_TYPE_INVALID);
        DBusPendingCall *pc = NULL;
        if (dbus_connection_send_with_reply(sni->conn, msg, &pc, 800) && pc) {
            dbus_message_unref(msg);
            struct sni_req_ctx *ctx = calloc(1, sizeof(*ctx));
            if (ctx) {
                ctx->sni = sni;
                snprintf(ctx->bus, sizeof(ctx->bus), "%s", it->bus);
                snprintf(ctx->path, sizeof(ctx->path), "%s", it->path);
                snprintf(ctx->menu_path, sizeof(ctx->menu_path), "%s", it->menu_path);
                ctx->click_x = x;
                ctx->click_y = y;
                track_pending(sni, ctx, pc);
                dbus_pending_call_set_notify(pc, on_about_to_show_reply, ctx, NULL);
                dbus_connection_flush(sni->conn);
                return;
            }
            dbus_pending_call_cancel(pc);
            dbus_pending_call_unref(pc);
        } else {
            dbus_message_unref(msg);
        }
    }
    request_get_layout(sni, it->bus, it->path, it->menu_path, x, y);
}

static void send_context_menu_fallback(struct cruor_sni *sni, const char *bus, const char *path, int x, int y) {
    DBusMessage *msg = dbus_message_new_method_call(bus, path, ITEM_IFACE, "ContextMenu");
    if (!msg) return;
    dbus_int32_t dx = x, dy = y;
    dbus_message_append_args(msg, DBUS_TYPE_INT32, &dx, DBUS_TYPE_INT32, &dy, DBUS_TYPE_INVALID);
    dbus_connection_send(sni->conn, msg, NULL);
    dbus_connection_flush(sni->conn);
    dbus_message_unref(msg);
}

static void spawn_fuzzel_menu_async(struct cruor_sni *sni, const char *bus, const char *menu_path, const char *ids_and_labels) {
    close_active_menu(sni, true);
    int in_pipe[2], out_pipe[2];
    if (pipe(in_pipe) != 0) return;
    if (pipe(out_pipe) != 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        return;
    }
    fcntl(in_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
    fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(out_pipe[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close_extra_fds();
        execlp("fuzzel", "fuzzel", "--dmenu", "-p", "tray> ", (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    if (pid < 0) {
        close(in_pipe[1]);
        close(out_pipe[0]);
        return;
    }
    size_t len = strlen(ids_and_labels);
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(in_pipe[1], ids_and_labels + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (w == 0) break;
        off += (size_t)w;
    }
    close(in_pipe[1]);
    int fl = fcntl(out_pipe[0], F_GETFL, 0);
    if (fl >= 0) fcntl(out_pipe[0], F_SETFL, fl | O_NONBLOCK);
    sni->menu_pid = pid;
    sni->menu_fd = out_pipe[0];
    sni->menu_out[0] = '\0';
    sni->menu_out_len = 0;
    sni->menu_eof = false;
    sni->menu_exited = false;
    sni->menu_status = 0;
    snprintf(sni->menu_bus, sizeof(sni->menu_bus), "%s", bus);
    snprintf(sni->menu_path, sizeof(sni->menu_path), "%s", menu_path);
}

static void finish_menu_if_ready(struct cruor_sni *sni) {
    if (sni->menu_pid <= 0 || !sni->menu_eof || !sni->menu_exited) return;
    if (sni->menu_out_len > 0 && WIFEXITED(sni->menu_status) && WEXITSTATUS(sni->menu_status) == 0) {
        char *endp = NULL;
        long chosen_id = strtol(sni->menu_out, &endp, 10);
        if (endp && endp != sni->menu_out && *endp == ':') {
            send_menu_event(sni, sni->menu_bus, sni->menu_path, (int32_t)chosen_id);
        }
    }
    close_active_menu(sni, false);
}

static void collect_menu_items(DBusMessageIter *node_st, int depth, char *buf, size_t cap, size_t *pos) {
    if (depth > 6 || *pos >= cap - 128) return;
    DBusMessageIter child_st = *node_st;
    dbus_int32_t cid = 0;
    dbus_bool_t enabled = TRUE;
    dbus_bool_t visible = TRUE;
    const char *toggle_type = "";
    dbus_int32_t toggle_state = -1;
    char lbl[96] = {0};
    if (dbus_message_iter_get_arg_type(&child_st) == DBUS_TYPE_INT32) {
        dbus_message_iter_get_basic(&child_st, &cid);
        dbus_message_iter_next(&child_st);
    }
    if (dbus_message_iter_get_arg_type(&child_st) == DBUS_TYPE_ARRAY) {
        DBusMessageIter props, entry, val;
        dbus_message_iter_recurse(&child_st, &props);
        while (dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY) {
            dbus_message_iter_recurse(&props, &entry);
            const char *pk = NULL;
            if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&entry, &pk);
                dbus_message_iter_next(&entry);
                if (pk && dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
                    dbus_message_iter_recurse(&entry, &val);
                    if (strcmp(pk, "label") == 0 && dbus_message_iter_get_arg_type(&val) == DBUS_TYPE_STRING) {
                        const char *lv = NULL;
                        dbus_message_iter_get_basic(&val, &lv);
                        if (lv) {
                            size_t li = 0;
                            for (size_t k = 0; lv[k] && li < sizeof(lbl) - 1; k++) {
                                if (lv[k] == '_') {
                                    if (lv[k + 1] == '_') {
                                        lbl[li++] = '_';
                                        k++;
                                    }
                                    continue;
                                }
                                if (lv[k] == '\n' || lv[k] == '\r' || lv[k] == '\t') {
                                    lbl[li++] = ' ';
                                } else {
                                    lbl[li++] = lv[k];
                                }
                            }
                            lbl[li] = '\0';
                        }
                    } else if (strcmp(pk, "enabled") == 0 && dbus_message_iter_get_arg_type(&val) == DBUS_TYPE_BOOLEAN) {
                        dbus_message_iter_get_basic(&val, &enabled);
                    } else if (strcmp(pk, "visible") == 0 && dbus_message_iter_get_arg_type(&val) == DBUS_TYPE_BOOLEAN) {
                        dbus_message_iter_get_basic(&val, &visible);
                    } else if (strcmp(pk, "toggle-type") == 0 && dbus_message_iter_get_arg_type(&val) == DBUS_TYPE_STRING) {
                        const char *tv = NULL;
                        dbus_message_iter_get_basic(&val, &tv);
                        if (tv) toggle_type = tv;
                    } else if (strcmp(pk, "toggle-state") == 0 && dbus_message_iter_get_arg_type(&val) == DBUS_TYPE_INT32) {
                        dbus_message_iter_get_basic(&val, &toggle_state);
                    }
                }
            }
            dbus_message_iter_next(&props);
        }
        dbus_message_iter_next(&child_st);
    }
    int child_depth = depth;
    if (depth >= 0 && visible && enabled && lbl[0] && *pos < cap - 128) {
        const char *pfx = "";
        if (strcmp(toggle_type, "checkmark") == 0) {
            pfx = (toggle_state == 1) ? "[x] " : "[ ] ";
        } else if (strcmp(toggle_type, "radio") == 0) {
            pfx = (toggle_state == 1) ? "(*) " : "( ) ";
        }
        int written = snprintf(buf + *pos, cap - *pos, "%d: %*s%s%s\n", (int)cid, depth * 2, "", pfx, lbl);
        if (written > 0 && (size_t)written < cap - *pos) *pos += (size_t)written;
        child_depth = depth + 1;
    } else if (depth < 0) {
        child_depth = 0;
    }
    if (visible && enabled && dbus_message_iter_get_arg_type(&child_st) == DBUS_TYPE_ARRAY) {
        DBusMessageIter children, child_var, sub_st;
        dbus_message_iter_recurse(&child_st, &children);
        while (dbus_message_iter_get_arg_type(&children) == DBUS_TYPE_VARIANT && *pos < cap - 128) {
            dbus_message_iter_recurse(&children, &child_var);
            if (dbus_message_iter_get_arg_type(&child_var) == DBUS_TYPE_STRUCT) {
                dbus_message_iter_recurse(&child_var, &sub_st);
                collect_menu_items(&sub_st, child_depth, buf, cap, pos);
            }
            dbus_message_iter_next(&children);
        }
    }
}

static void on_layout_reply(DBusPendingCall *pc, void *user_data) {
    struct sni_req_ctx *ctx = user_data;
    struct cruor_sni *sni = ctx->sni;
    untrack_pending(ctx);
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if (!reply || dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN) {
        if (reply) dbus_message_unref(reply);
        send_context_menu_fallback(sni, ctx->bus, ctx->path, ctx->click_x, ctx->click_y);
        free(ctx);
        return;
    }

    char menu_buf[8192] = {0};
    size_t pos = 0;
    DBusMessageIter iter, root_st;
    if (dbus_message_iter_init(reply, &iter)) {
        if (dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_UINT32) {
            dbus_message_iter_next(&iter);
        }
        if (dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_STRUCT) {
            dbus_message_iter_recurse(&iter, &root_st);
            collect_menu_items(&root_st, -1, menu_buf, sizeof(menu_buf), &pos);
        }
    }
    dbus_message_unref(reply);

    if (pos > 0) {
        spawn_fuzzel_menu_async(sni, ctx->bus, ctx->menu_path, menu_buf);
    } else {
        send_context_menu_fallback(sni, ctx->bus, ctx->path, ctx->click_x, ctx->click_y);
    }
    free(ctx);
}

static DBusHandlerResult watcher_filter(DBusConnection *conn, DBusMessage *msg, void *data) {
    struct cruor_sni *sni = data;
    if (dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameLost")) {
        const char *lost = NULL;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &lost, DBUS_TYPE_INVALID) &&
            lost && strcmp(lost, WATCHER_BUS) == 0) {
            sni->owns_watcher = false;
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    if (dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged")) {
        const char *name = NULL, *old_own = NULL, *new_own = NULL;
        if (dbus_message_get_args(msg, NULL,
                                  DBUS_TYPE_STRING, &name,
                                  DBUS_TYPE_STRING, &old_own,
                                  DBUS_TYPE_STRING, &new_own,
                                  DBUS_TYPE_INVALID)) {
            if (!new_own || !*new_own) {
                if ((name && *name) || (old_own && *old_own)) {
                    remove_by_name_or_owner(sni, name, old_own);
                }
            } else if (name && *name && name[0] != ':') {
                for (int i = 0; i < sni->n_items; i++) {
                    if (strcmp(sni->items[i].bus, name) == 0) {
                        snprintf(sni->items[i].owner, sizeof(sni->items[i].owner), "%s", new_own);
                        request_item_props_async(sni, &sni->items[i]);
                    }
                }
            }
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (dbus_message_is_signal(msg, ITEM_IFACE, "NewIcon") ||
        dbus_message_is_signal(msg, ITEM_IFACE, "NewTitle") ||
        dbus_message_is_signal(msg, ITEM_IFACE, "NewStatus") ||
        dbus_message_is_signal(msg, ITEM_IFACE, "NewIconThemePath") ||
        dbus_message_is_signal(msg, ITEM_IFACE, "NewToolTip") ||
        dbus_message_is_signal(msg, ITEM_IFACE, "NewAttentionIcon")) {
        refresh_by_sender(sni, dbus_message_get_sender(msg));
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (dbus_message_is_method_call(msg, WATCHER_IFACE, "RegisterStatusNotifierItem")) {
        const char *svc = NULL;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &svc, DBUS_TYPE_INVALID)) {
            register_item(sni, dbus_message_get_sender(msg), svc);
        }
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, WATCHER_IFACE, "RegisterStatusNotifierHost")) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Properties", "Get") &&
        dbus_message_has_path(msg, WATCHER_PATH)) {
        const char *iface = NULL, *prop = NULL;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID) && prop) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            if (!reply) return DBUS_HANDLER_RESULT_HANDLED;
            DBusMessageIter iter, var;
            dbus_message_iter_init_append(reply, &iter);
            if (strcmp(prop, "RegisteredStatusNotifierItems") == 0) {
                append_prop_items(&iter, sni);
            } else if (strcmp(prop, "IsStatusNotifierHostRegistered") == 0) {
                dbus_bool_t yes = TRUE;
                dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "b", &var);
                dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &yes);
                dbus_message_iter_close_container(&iter, &var);
            } else if (strcmp(prop, "ProtocolVersion") == 0) {
                dbus_int32_t ver = 0;
                dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "i", &var);
                dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &ver);
                dbus_message_iter_close_container(&iter, &var);
            } else {
                dbus_message_unref(reply);
                reply = dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_PROPERTY, "Unknown property");
            }
            if (reply) {
                dbus_connection_send(conn, reply, NULL);
                dbus_message_unref(reply);
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Properties", "GetAll") &&
        dbus_message_has_path(msg, WATCHER_PATH)) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (!reply) return DBUS_HANDLER_RESULT_HANDLED;
        DBusMessageIter iter, arr, entry, var;
        dbus_message_iter_init_append(reply, &iter);
        dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &arr);

        const char *k1 = "RegisteredStatusNotifierItems";
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k1);
        append_prop_items(&entry, sni);
        dbus_message_iter_close_container(&arr, &entry);

        const char *k2 = "IsStatusNotifierHostRegistered";
        dbus_bool_t yes = TRUE;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k2);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &yes);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&arr, &entry);

        const char *k3 = "ProtocolVersion";
        dbus_int32_t ver = 0;
        dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k3);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "i", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &ver);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&arr, &entry);

        dbus_message_iter_close_container(&iter, &arr);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

struct cruor_sni *cruor_sni_init(void) {
    if (!getenv("DBUS_SESSION_BUS_ADDRESS")) return NULL;
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!conn || dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        return NULL;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    int ret = dbus_bus_request_name(conn, WATCHER_BUS, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        dbus_connection_unref(conn);
        return NULL;
    }
    bool owns_watcher = (ret == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER ||
                         ret == DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER);
    if (!owns_watcher) {
        DBusMessage *reg = dbus_message_new_method_call(
            WATCHER_BUS, WATCHER_PATH, WATCHER_IFACE, "RegisterStatusNotifierHost");
        if (reg) {
            char host_name[128];
            snprintf(host_name, sizeof(host_name), "org.freedesktop.StatusNotifierHost-%d", (int)getpid());
            const char *hp = host_name;
            dbus_message_append_args(reg, DBUS_TYPE_STRING, &hp, DBUS_TYPE_INVALID);
            dbus_connection_send(conn, reg, NULL);
            dbus_message_unref(reg);
            dbus_connection_flush(conn);
        }
        dbus_connection_unref(conn);
        return NULL;
    }
    struct cruor_sni *sni = calloc(1, sizeof(*sni));
    if (!sni) {
        dbus_connection_unref(conn);
        return NULL;
    }
    sni->conn = conn;
    sni->fd = -1;
    sni->owns_watcher = owns_watcher;
    sni->menu_fd = -1;
    sni->menu_pid = -1;
    for (int i = 0; i < CRUOR_SNI_MAX_ITEMS; i++) sni->svg_jobs[i].pid = -1;
    dbus_connection_get_unix_fd(conn, &sni->fd);
    if (sni->fd >= 0) fcntl(sni->fd, F_SETFD, FD_CLOEXEC);
    dbus_connection_add_filter(conn, watcher_filter, sni, NULL);
    dbus_bus_add_match(conn, "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged'", NULL);
    dbus_bus_add_match(conn, "type='signal',interface='org.freedesktop.DBus',member='NameLost'", NULL);
    dbus_bus_add_match(conn, "type='signal',interface='org.kde.StatusNotifierItem'", NULL);
    dbus_connection_flush(conn);
    return sni;
}

void cruor_sni_destroy(struct cruor_sni *sni) {
    if (!sni) return;
    close_active_menu(sni, true);
    for (int i = 0; i < CRUOR_SNI_MAX_ITEMS; i++) {
        if (sni->svg_jobs[i].pid > 0) {
            kill(sni->svg_jobs[i].pid, SIGKILL);
            sni->svg_jobs[i].pid = -1;
        }
        if (sni->svg_jobs[i].tmp_png[0]) {
            unlink(sni->svg_jobs[i].tmp_png);
            sni->svg_jobs[i].tmp_png[0] = '\0';
        }
    }
    while (sni->pending_head) {
        struct sni_req_ctx *ctx = sni->pending_head;
        DBusPendingCall *pc = ctx->pc;
        untrack_pending(ctx);
        if (pc) {
            dbus_pending_call_cancel(pc);
            dbus_pending_call_unref(pc);
        }
        free(ctx);
    }
    if (sni->conn) {
        dbus_connection_remove_filter(sni->conn, watcher_filter, sni);
        dbus_connection_unref(sni->conn);
    }
    free(sni);
}

int cruor_sni_fd(struct cruor_sni *sni) {
    return sni ? sni->fd : -1;
}

int cruor_sni_menu_fd(struct cruor_sni *sni) {
    return sni ? sni->menu_fd : -1;
}

void cruor_sni_menu_dispatch(struct cruor_sni *sni) {
    if (!sni || sni->menu_fd < 0) return;
    for (;;) {
        char tmp[256];
        ssize_t n = read(sni->menu_fd, tmp, sizeof(tmp));
        if (n > 0) {
            size_t space = sizeof(sni->menu_out) - 1 - sni->menu_out_len;
            size_t cp = (size_t)n < space ? (size_t)n : space;
            if (cp > 0) {
                memcpy(sni->menu_out + sni->menu_out_len, tmp, cp);
                sni->menu_out_len += cp;
                sni->menu_out[sni->menu_out_len] = '\0';
            }
            continue;
        }
        if (n == 0) {
            close(sni->menu_fd);
            sni->menu_fd = -1;
            sni->menu_eof = true;
            break;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        close(sni->menu_fd);
        sni->menu_fd = -1;
        sni->menu_eof = true;
        break;
    }
    finish_menu_if_ready(sni);
}

void cruor_sni_on_child(struct cruor_sni *sni, pid_t pid, int status) {
    if (!sni) return;
    for (int i = 0; i < CRUOR_SNI_MAX_ITEMS; i++) {
        struct sni_svg_job *j = &sni->svg_jobs[i];
        if (j->pid > 0 && j->pid == pid) {
            j->pid = -1;
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && j->tmp_png[0]) {
                int idx = find_item(sni, j->bus, j->path);
                if (idx >= 0 && load_icon_from_png(&sni->items[idx], j->tmp_png)) {
                    bump_dirty(sni);
                }
            }
            if (j->tmp_png[0]) {
                unlink(j->tmp_png);
                j->tmp_png[0] = '\0';
            }
            return;
        }
    }
    if (sni->menu_pid <= 0 || pid != sni->menu_pid) return;
    sni->menu_exited = true;
    sni->menu_status = status;
    finish_menu_if_ready(sni);
}

void cruor_sni_tick(struct cruor_sni *sni) {
    if (!sni) return;
    int64_t now = now_mono_ms();
    for (int i = 0; i < CRUOR_SNI_MAX_ITEMS; i++) {
        struct sni_svg_job *j = &sni->svg_jobs[i];
        if (j->pid > 0 && now - j->start_ms >= 2000) {
            kill(j->pid, SIGKILL);
            j->pid = -1;
            if (j->tmp_png[0]) {
                unlink(j->tmp_png);
                j->tmp_png[0] = '\0';
            }
        }
    }
}

static void clear_on_disconnect(struct cruor_sni *sni) {
    while (sni->pending_head) {
        struct sni_req_ctx *ctx = sni->pending_head;
        DBusPendingCall *pc = ctx->pc;
        untrack_pending(ctx);
        if (pc) {
            dbus_pending_call_cancel(pc);
            dbus_pending_call_unref(pc);
        }
        free(ctx);
    }
    if (sni->n_items > 0) {
        sni->n_items = 0;
        memset(sni->items, 0, sizeof(sni->items));
        bump_dirty(sni);
    }
    if (sni->conn) {
        dbus_connection_unref(sni->conn);
        sni->conn = NULL;
    }
    sni->fd = -1;
}

bool cruor_sni_dispatch(struct cruor_sni *sni) {
    if (!sni || !sni->conn) return false;
    if (!dbus_connection_get_is_connected(sni->conn)) {
        sni->dirty = false;
        clear_on_disconnect(sni);
        return sni->dirty;
    }
    sni->dirty = false;
    dbus_connection_read_write(sni->conn, 0);
    while (dbus_connection_dispatch(sni->conn) == DBUS_DISPATCH_DATA_REMAINS) {}
    if (!dbus_connection_get_is_connected(sni->conn)) {
        clear_on_disconnect(sni);
        return sni->dirty;
    }
    dbus_connection_flush(sni->conn);
    return sni->dirty;
}

int cruor_sni_count(struct cruor_sni *sni) {
    return sni ? sni->n_items : 0;
}

unsigned cruor_sni_rev(struct cruor_sni *sni) {
    return sni ? sni->rev : 0;
}

const struct cruor_sni_item *cruor_sni_get(struct cruor_sni *sni, int idx) {
    if (!sni || idx < 0 || idx >= sni->n_items) return NULL;
    return &sni->items[idx];
}

void cruor_sni_activate(struct cruor_sni *sni, int idx, int x, int y, bool menu) {
    const struct cruor_sni_item *it = cruor_sni_get(sni, idx);
    if (!it) return;
    if (menu && it->menu_path[0]) {
        request_menu_with_about_to_show(sni, it, x, y);
        return;
    }
    if (menu) {
        send_context_menu_fallback(sni, it->bus, it->path, x, y);
        return;
    }
    DBusMessage *msg = dbus_message_new_method_call(it->bus, it->path, ITEM_IFACE, "Activate");
    if (!msg) return;
    dbus_int32_t dx = x, dy = y;
    dbus_message_append_args(msg, DBUS_TYPE_INT32, &dx, DBUS_TYPE_INT32, &dy, DBUS_TYPE_INVALID);
    dbus_connection_send(sni->conn, msg, NULL);
    dbus_connection_flush(sni->conn);
    dbus_message_unref(msg);
}

#else

struct cruor_sni *cruor_sni_init(void) { return NULL; }
void cruor_sni_destroy(struct cruor_sni *sni) { (void)sni; }
int cruor_sni_fd(struct cruor_sni *sni) { (void)sni; return -1; }
int cruor_sni_menu_fd(struct cruor_sni *sni) { (void)sni; return -1; }
void cruor_sni_menu_dispatch(struct cruor_sni *sni) { (void)sni; }
void cruor_sni_on_child(struct cruor_sni *sni, pid_t pid, int status) { (void)sni; (void)pid; (void)status; }
void cruor_sni_tick(struct cruor_sni *sni) { (void)sni; }
bool cruor_sni_dispatch(struct cruor_sni *sni) { (void)sni; return false; }
int cruor_sni_count(struct cruor_sni *sni) { (void)sni; return 0; }
unsigned cruor_sni_rev(struct cruor_sni *sni) { (void)sni; return 0; }
const struct cruor_sni_item *cruor_sni_get(struct cruor_sni *sni, int idx) { (void)sni; (void)idx; return NULL; }
void cruor_sni_activate(struct cruor_sni *sni, int idx, int x, int y, bool menu) {
    (void)sni; (void)idx; (void)x; (void)y; (void)menu;
}

#endif
