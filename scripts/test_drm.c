#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <sys/ioctl.h>

struct drm_version {
    int version_major;
    int version_minor;
    int version_patchlevel;
    unsigned long name_len;
    char* name;
    unsigned long date_len;
    char* date;
    unsigned long desc_len;
    char* desc;
};

#define DRM_IOCTL_VERSION_ 0xc0386404

static void probe(const char* path) {
    int fd = open(path, O_RDWR);
    if (fd < 0) { printf("%s: open failed\n", path); return; }
    char name[64] = {0}, date[64] = {0}, desc[128] = {0};
    struct drm_version v; memset(&v, 0, sizeof(v));
    v.name_len = sizeof(name); v.name = name;
    v.date_len = sizeof(date); v.date = date;
    v.desc_len = sizeof(desc); v.desc = desc;
    int rc = ioctl(fd, DRM_IOCTL_VERSION_, &v);
    if (rc == 0) {
        printf("%s: ioctl OK driver='%s' ver=%d.%d.%d\n", path, name, v.version_major, v.version_minor, v.version_patchlevel);
    } else {
        printf("%s: ioctl failed rc=%d errno=%d (%s)\n", path, rc, errno, strerror(errno));
    }
    close(fd);
}

int main(void) {
    probe("/dev/rknpu");
    probe("/dev/dri/renderD128");
    probe("/dev/dri/renderD129");
    probe("/dev/dri/card0");
    probe("/dev/dri/card1");
    return 0;
}
