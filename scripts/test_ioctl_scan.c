#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <stdlib.h>

static unsigned int cmd_for_size(unsigned int sz) {
    return (3u << 30) | (sz << 16) | (0x72u << 8) | 0x00u;
}

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "/dev/rknpu";
    int fd = open(path, O_RDWR);
    if (fd < 0) { printf("open %s failed\n", path); return 1; }
    unsigned char buf[512];
    for (unsigned int sz = 8; sz <= 256; sz += 4) {
        memset(buf, 0xEE, sizeof(buf));
        unsigned int cmd = cmd_for_size(sz);
        int rc = ioctl(fd, cmd, buf);
        if (rc == 0) {
            printf("SUCCESS size=%u cmd=0x%08x bytes:", sz, cmd);
            for (unsigned int i = 0; i < (sz < 32 ? sz : 32); i++) printf(" %02x", buf[i]);
            printf("\n");
        } else if (errno != 22) {
            printf("size=%u rc=%d errno=%d (%s)\n", sz, rc, errno, strerror(errno));
        }
    }
    close(fd);
    return 0;
}
