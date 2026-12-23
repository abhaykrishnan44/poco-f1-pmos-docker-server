#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int send_all(int fd, const char *buf, size_t len) {
    while (len) {
        ssize_t n = send(fd, buf, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static void relay(int client) {
    int local = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = htons(8080) };
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (local < 0 || connect(local, (struct sockaddr *)&dst, sizeof(dst)) < 0) _exit(1);
    struct pollfd p[2] = {{client, POLLIN, 0}, {local, POLLIN, 0}};
    char buf[8192];
    for (;;) {
        int n = poll(p, 2, 60000);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (int i = 0; i < 2; i++) {
            if (p[i].revents & POLLIN) {
                ssize_t count = recv(p[i].fd, buf, sizeof(buf), 0);
                if (count <= 0 || send_all(p[1-i].fd, buf, (size_t)count) < 0) goto done;
            } else if (p[i].revents & (POLLERR | POLLHUP | POLLNVAL)) goto done;
        }
    }
done:
    close(local);
    close(client);
    _exit(0);
}

int main(void) {
    signal(SIGCHLD, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    int fd = socket(AF_INET6, SOCK_STREAM, 0), yes = 1;
    if (fd < 0) return 1;
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, "usb0", 5) < 0 ||
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &yes, sizeof(yes)) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) < 0) return 2;
    struct sockaddr_in6 addr = { .sin6_family = AF_INET6, .sin6_port = htons(8080) };
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 16) < 0) return 3;
    for (;;) {
        int client = accept(fd, NULL, NULL);
        if (client < 0) { if (errno == EINTR) continue; return 4; }
        pid_t child = fork();
        if (child == 0) { close(fd); relay(client); }
        close(client);
    }
}
