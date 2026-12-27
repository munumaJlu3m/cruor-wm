#define _POSIX_C_SOURCE 200809L

#include "cruorbar_sni.h"

#ifdef HAVE_DBUS_SNI

#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WATCHER_BUS "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define WATCHER_IFACE "org.kde.StatusNotifierWatcher"
#define ITEM_IFACE "org.kde.StatusNotifierItem"

struct cruor_sni {
    DBusConnection *conn;
    int fd;
    struct cruor_sni_item items[CRUOR_SNI_MAX_ITEMS];
    int n_items;
    bool dirty;
};

static int find_item(struct cruor_sni *sni, const char *bus, const char *path) {
    for (int i = 0; i < sni->n_items; i++) {
        if (strcmp(sni->items[i].bus, bus) == 0 && (!path || strcmp(sni->items[i].path, path) == 0)) {
            return i;
        }
    }
    return -1;
}

static void remove_by_bus(struct cruor_sni *sni, const char *bus) {
    for (int i = 0; i < sni->n_items; ) {
        if (strcmp(sni->items[i].bus, bus) == 0) {
            for (int j = i; j < sni->n_items - 1; j++) sni->items[j] = sni->items[j + 1];
            sni->n_items--;
            sni->dirty = true;
        } else {
            i++;
        }
    }
}

static void scale_argb_icon(struct cruor_sni_item *it, int sw, int sh, const uint8_t *bytes, int nbytes) {
    if (sw <= 0 || sh <= 0 || nbytes < sw * sh * 4) return;
    for (int dy = 0; dy < CRUOR_SNI_ICON_SZ; dy++) {
        int sy = (dy * sh) / CRUOR_SNI_ICON_SZ;
        for (int dx = 0; dx < CRUOR_SNI_ICON_SZ; dx++) {
            int sx = (dx * sw) / CRUOR_SNI_ICON_SZ;
            size_t off = (size_t)(sy * sw + sx) * 4;
            uint32_t a = bytes[off + 0];
            uint32_t r = bytes[off + 1];
            uint32_t g = bytes[off + 2];
            uint32_t b = bytes[off + 3];
            /* Cairo ARGB32 uses premultiplied host-endian channels */
            if (a < 255) {
                r = (r * a + 127) / 255;
                g = (g * a + 127) / 255;
                b = (b * a + 127) / 255;
            }
            it->icon_argb[dy * CRUOR_SNI_ICON_SZ + dx] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    it->has_icon = true;
}

static void query_item_props(struct cruor_sni *sni, struct cruor_sni_item *it) {
    DBusMessage *msg = dbus_message_new_method_call(it->bus, it->path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!msg) return;
    const char *iface = ITEM_IFACE;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(sni->conn, msg, 150, NULL);
    dbus_message_unref(msg);
    if (!reply) return;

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
                        if (val && *val && (strcmp(key, "Id") == 0 || !it->label[0])) {
                            snprintf(it->label, sizeof(it->label), "%s", val);
                        }
                    } else if (strcmp(key, "IconPixmap") == 0 && vtype == DBUS_TYPE_ARRAY) {
                        DBusMessageIter pics, st, px;
                        int best_w = 0;
                        dbus_message_iter_recurse(&var, &pics);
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
                            if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_ARRAY && w > 0 && h > 0 && w >= best_w) {
                                const uint8_t *bytes = NULL;
                                int nbytes = 0;
                                dbus_message_iter_recurse(&st, &px);
                                dbus_message_iter_get_fixed_array(&px, &bytes, &nbytes);
                                if (bytes && nbytes >= w * h * 4) {
                                    scale_argb_icon(it, w, h, bytes, nbytes);
                                    best_w = w;
                                }
                            }
                            dbus_message_iter_next(&pics);
                        }
                    }
                }
            }
            dbus_message_iter_next(&arr);
        }
    }
    dbus_message_unref(reply);
}

static void emit_watcher_signal(struct cruor_sni *sni, const char *sig, const char *id) {
    DBusMessage *msg = dbus_message_new_signal(WATCHER_PATH, WATCHER_IFACE, sig);
    if (!msg) return;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &id, DBUS_TYPE_INVALID);
    dbus_connection_send(sni->conn, msg, NULL);
    dbus_message_unref(msg);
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
    snprintf(it->path, sizeof(it->path), "%s", path);
    snprintf(it->label, sizeof(it->label), "?");
    query_item_props(sni, it);
    sni->n_items++;
    sni->dirty = true;

    char full_id[260];
    snprintf(full_id, sizeof(full_id), "%s%s", bus, path);
    emit_watcher_signal(sni, "StatusNotifierItemRegistered", full_id);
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

static DBusHandlerResult watcher_filter(DBusConnection *conn, DBusMessage *msg, void *data) {
    struct cruor_sni *sni = data;
    if (dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged")) {
        const char *name = NULL, *old_own = NULL, *new_own = NULL;
        if (dbus_message_get_args(msg, NULL,
                                  DBUS_TYPE_STRING, &name,
                                  DBUS_TYPE_STRING, &old_own,
                                  DBUS_TYPE_STRING, &new_own,
                                  DBUS_TYPE_INVALID)) {
            if (name && old_own && *old_own && (!new_own || !*new_own)) {
                remove_by_bus(sni, name);
            }
        }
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
    int ret = dbus_bus_request_name(conn, WATCHER_BUS, DBUS_NAME_FLAG_REPLACE_EXISTING, &err);
    if (dbus_error_is_set(&err) ||
        (ret != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER && ret != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER)) {
        dbus_error_free(&err);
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
    dbus_connection_get_unix_fd(conn, &sni->fd);
    dbus_connection_add_filter(conn, watcher_filter, sni, NULL);
    dbus_bus_add_match(conn, "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged'", NULL);
    dbus_connection_flush(conn);
    return sni;
}

void cruor_sni_destroy(struct cruor_sni *sni) {
    if (!sni) return;
    if (sni->conn) {
        dbus_connection_remove_filter(sni->conn, watcher_filter, sni);
        dbus_connection_unref(sni->conn);
    }
    free(sni);
}

int cruor_sni_fd(struct cruor_sni *sni) {
    return sni ? sni->fd : -1;
}

bool cruor_sni_dispatch(struct cruor_sni *sni) {
    if (!sni || !sni->conn) return false;
    sni->dirty = false;
    while (dbus_connection_read_write_dispatch(sni->conn, 0) && dbus_connection_get_dispatch_status(sni->conn) == DBUS_DISPATCH_DATA_REMAINS) {}
    dbus_connection_flush(sni->conn);
    return sni->dirty;
}

int cruor_sni_count(struct cruor_sni *sni) {
    return sni ? sni->n_items : 0;
}

const struct cruor_sni_item *cruor_sni_get(struct cruor_sni *sni, int idx) {
    if (!sni || idx < 0 || idx >= sni->n_items) return NULL;
    return &sni->items[idx];
}

void cruor_sni_activate(struct cruor_sni *sni, int idx, int x, int y, bool menu) {
    const struct cruor_sni_item *it = cruor_sni_get(sni, idx);
    if (!it) return;
    const char *method = menu ? "ContextMenu" : "Activate";
    DBusMessage *msg = dbus_message_new_method_call(it->bus, it->path, ITEM_IFACE, method);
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
bool cruor_sni_dispatch(struct cruor_sni *sni) { (void)sni; return false; }
int cruor_sni_count(struct cruor_sni *sni) { (void)sni; return 0; }
const struct cruor_sni_item *cruor_sni_get(struct cruor_sni *sni, int idx) { (void)sni; (void)idx; return NULL; }
void cruor_sni_activate(struct cruor_sni *sni, int idx, int x, int y, bool menu) {
    (void)sni; (void)idx; (void)x; (void)y; (void)menu;
}

#endif
