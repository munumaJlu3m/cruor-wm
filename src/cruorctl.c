#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_REPLY_BYTES (4u * 1024u * 1024u)

static bool write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += (size_t)n;
    }
    return true;
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        fprintf(stderr, "Usage: cruorctl <command...>\n");
        return 2;
    }

    const char *sock = getenv("CRUORWM_SOCK");
    char fallback[512];
    if (!sock || !*sock) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        int n;
        if (rt && *rt) {
            n = snprintf(fallback, sizeof(fallback), "%s/cruorwm.sock", rt);
        } else {
            n = snprintf(fallback, sizeof(fallback), "/tmp/cruorwm-%lu/cruorwm.sock", (unsigned long)getuid());
        }
        if (n < 0 || (size_t)n >= sizeof(fallback)) {
            fprintf(stderr, "cruorctl: socket path too long\n");
            return 1;
        }
        sock = fallback;
    }

    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    size_t slen = strlen(sock);
    if (slen == 0 || slen >= sizeof(addr.sun_path)) {
        fprintf(stderr, "cruorctl: socket path exceeds %zu bytes: %s\n",
                sizeof(addr.sun_path) - 1, sock);
        return 1;
    }
    memcpy(addr.sun_path, sock, slen + 1);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("cruorctl connect");
        close(fd);
        return 1;
    }

    size_t cmd_cap = 256;
    for (int i = 1; i < argc; i++) cmd_cap += strlen(argv[i]) * 2 + 4;
    char *cmd = malloc(cmd_cap);
    if (!cmd) {
        close(fd);
        return 1;
    }
    size_t pos = 0;
    for (int i = 1; i < argc; i++) {
        if (i > 1) cmd[pos++] = ' ';
        const char *arg = argv[i];
        if (strpbrk(arg, "\r\n") != NULL) {
            fprintf(stderr, "cruorctl: newline not allowed in arguments\n");
            free(cmd);
            close(fd);
            return 1;
        }
        bool need_quote = (arg[0] == '\0' || strpbrk(arg, " \t\"\\") != NULL);
        if (need_quote) cmd[pos++] = '"';
        for (const char *p = arg; *p; p++) {
            if (need_quote && (*p == '"' || *p == '\\')) cmd[pos++] = '\\';
            cmd[pos++] = *p;
        }
        if (need_quote) cmd[pos++] = '"';
    }
    cmd[pos++] = '\n';
    bool wok = write_all(fd, cmd, pos);
    free(cmd);
    if (!wok) {
        perror("write");
        close(fd);
        return 1;
    }

    if (strcmp(argv[1], "subscribe") == 0) {
        char buf[1024];
        bool checked_first = false;
        int sub_rc = 1;
        for (;;) {
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                if (!checked_first) {
                    checked_first = true;
                    if (strncmp(buf, "ERROR", 5) == 0) {
                        fwrite(buf, 1, (size_t)n, stderr);
                        fflush(stderr);
                        close(fd);
                        return 1;
                    }
                    sub_rc = 0;
                }
                if (fwrite(buf, 1, (size_t)n, stdout) != (size_t)n || fflush(stdout) != 0) {
                    close(fd);
                    return 0;
                }
            } else if (n == 0) {
                break;
            } else if (errno != EINTR) {
                close(fd);
                return 1;
            }
        }
        close(fd);
        return sub_rc;
    }

    bool expect_json = (strcmp(argv[1], "outputs") == 0 ||
                        strcmp(argv[1], "clients") == 0 ||
                        strcmp(argv[1], "state") == 0);
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    size_t cap = 4096;
    size_t len = 0;
    char *acc = malloc(cap);
    if (!acc) {
        close(fd);
        return 1;
    }
    int timeout_ms = 4000;
    bool timed_out = false;
    bool got_eof = false;
    int rc = 1;

    for (;;) {
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            timed_out = true;
            break;
        }
        if (len + 4096 >= cap) {
            if (cap >= MAX_REPLY_BYTES) {
                fprintf(stderr, "cruorctl: reply exceeded %u bytes\n", MAX_REPLY_BYTES);
                rc = 1;
                break;
            }
            size_t ncap = cap * 2;
            if (ncap > MAX_REPLY_BYTES) ncap = MAX_REPLY_BYTES;
            char *nacc = realloc(acc, ncap);
            if (!nacc) {
                rc = 1;
                break;
            }
            acc = nacc;
            cap = ncap;
        }
        ssize_t n = read(fd, acc + len, cap - 1 - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) {
            got_eof = true;
            if (len > 0) {
                if (strncmp(acc, "ERROR", 5) == 0) {
                    fprintf(stderr, "%s\n", acc);
                    rc = 1;
                } else if (expect_json ? (acc[0] == '{' || acc[0] == '[') :
                           (strncmp(acc, "STATE ", 6) != 0 &&
                            strncmp(acc, "OUTSTATE ", 9) != 0 &&
                            strncmp(acc, "MIN ", 4) != 0 &&
                            strncmp(acc, "OSD ", 4) != 0 &&
                            strcmp(acc, "RELOAD") != 0)) {
                    puts(acc);
                    rc = 0;
                } else {
                    fprintf(stderr, "cruorctl: connection closed before %s response\n", argv[1]);
                    rc = 1;
                }
            } else {
                fprintf(stderr, "cruorctl: connection closed before %s response\n", argv[1]);
                rc = 1;
            }
            break;
        }
        len += (size_t)n;
        acc[len] = '\0';

        char *start = acc;
        char *nl;
        while ((nl = strchr(start, '\n')) != NULL) {
            *nl = '\0';
            if (strncmp(start, "ERROR", 5) == 0) {
                fprintf(stderr, "%s\n", start);
                free(acc);
                close(fd);
                return 1;
            }
            if (expect_json) {
                if (start[0] == '{' || start[0] == '[') {
                    puts(start);
                    free(acc);
                    close(fd);
                    return 0;
                }
            } else if (strncmp(start, "STATE ", 6) != 0 &&
                       strncmp(start, "OUTSTATE ", 9) != 0 &&
                       strncmp(start, "MIN ", 4) != 0 &&
                       strncmp(start, "OSD ", 4) != 0 &&
                       strcmp(start, "RELOAD") != 0 && *start) {
                puts(start);
                free(acc);
                close(fd);
                return 0;
            }
            start = nl + 1;
        }
        size_t rem = strlen(start);
        memmove(acc, start, rem);
        len = rem;
        acc[len] = '\0';
    }

    if (rc != 0 && timed_out && !got_eof) {
        fprintf(stderr, "cruorctl: timed out waiting for %s response\n", argv[1]);
    }
    free(acc);
    close(fd);
    return rc;
}
