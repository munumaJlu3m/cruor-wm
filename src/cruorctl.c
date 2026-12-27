#define _POSIX_C_SOURCE 200809L

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    if (argc < 2) {
        fprintf(stderr, "Usage: cruorctl <command...>\n");
        return 2;
    }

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
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("cruorctl connect");
        close(fd);
        return 1;
    }

    char cmd[1024] = {0};
    size_t pos = 0;
    for (int i = 1; i < argc && pos < sizeof(cmd) - 2; i++) {
        if (i > 1 && pos < sizeof(cmd) - 2) cmd[pos++] = ' ';
        size_t n = strlen(argv[i]);
        if (pos + n >= sizeof(cmd) - 2) n = sizeof(cmd) - 2 - pos;
        memcpy(cmd + pos, argv[i], n);
        pos += n;
    }
    cmd[pos++] = '\n';
    if (write(fd, cmd, pos) < 0) {
        perror("write");
        close(fd);
        return 1;
    }

    if (strcmp(argv[1], "subscribe") == 0) {
        char buf[1024];
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            fwrite(buf, 1, (size_t)n, stdout);
            fflush(stdout);
        }
    } else if (strcmp(argv[1], "outputs") == 0 || strcmp(argv[1], "clients") == 0 || strcmp(argv[1], "state") == 0) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        while (poll(&pfd, 1, 250) > 0) {
            char buf[2048];
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            if (n <= 0) break;
            buf[n] = '\0';
            fputs(buf, stdout);
            if (memchr(buf, '\n', (size_t)n)) break;
        }
    }

    close(fd);
    return 0;
}
