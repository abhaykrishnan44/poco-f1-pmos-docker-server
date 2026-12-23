#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static void node(const char *path, unsigned major_num, unsigned minor_num) {
    mknod(path, S_IFCHR | 0600, makedev(major_num, minor_num));
}

int main(void) {
    mkdir("/dev", 0755);
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) != 0)
        mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755");
    node("/dev/kmsg", 1, 11);
    node("/dev/null", 1, 3);
    node("/dev/console", 5, 1);
    node("/dev/fuse", 10, 229);
    int kmsg = open("/dev/kmsg", O_WRONLY | O_NONBLOCK);
    if (kmsg >= 0) dprintf(kmsg, "<6>POCO diagnostic early init reached\n");
    int console = open("/dev/console", O_RDWR | O_NOCTTY);
    if (console >= 0) {
        for (int fd = 0; fd < 3; fd++) dup2(console, fd);
        if (console > 2) close(console);
    }
    char *args[] = {"/bin/sh", "/init.sh", NULL};
    execv(args[0], args);
    if (kmsg >= 0) dprintf(kmsg, "<3>POCO exec failed: %s\n", strerror(errno));
    for (;;) sleep(60);
}
