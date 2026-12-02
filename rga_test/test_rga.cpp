/* RGA ioctl-path smoke test for the RK3588 (OpenHarmony) perf project.
 * Verifies: librga/im2d loads, /dev/rga blit works with user virtual
 * buffers, and color conversion produces sane output.
 *
 * Build (cross): aarch64-linux-gnu-g++ test_rga.cpp -I<librga>/include -L. -lrga -o test_rga
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <im2d.h>
#include <rga.h>

#define W 128
#define H 128

int main(void) {
    unsigned char* src = (unsigned char*)malloc(W * H * 4); /* RGBA8888 */
    unsigned char* dst = (unsigned char*)malloc(W * H * 3 / 2); /* NV12 */
    if (!src || !dst) { printf("alloc fail\n"); return 1; }

    /* solid red source: BT601 limited-range Y should be ~ 82 (0.299*255*0.859+16) */
    memset(src, 0, W * H * 4);
    for (int i = 0; i < W * H; i++) {
        src[i * 4 + 0] = 255; /* R */
        src[i * 4 + 3] = 255; /* A */
    }
    memset(dst, 0xAA, W * H * 3 / 2);

    rga_buffer_t rsrc = wrapbuffer_virtualaddr(src, W, H, RK_FORMAT_RGBA_8888);
    rga_buffer_t rdst = wrapbuffer_virtualaddr(dst, W, H, RK_FORMAT_YCbCr_420_SP);

    int ret = imcvtcolor(rsrc, rdst, src ? RK_FORMAT_RGBA_8888 : RK_FORMAT_RGBA_8888, RK_FORMAT_YCbCr_420_SP, 0);
    printf("imcvtcolor ret=%d\n", ret);
    if (ret < 0) { printf("RGA_FAIL: blit error %d (str=%s)\n", ret, imStrError(ret)); return 2; }

    /* Y plane check: all pixels equal, in plausible luma range */
    unsigned char y0 = dst[0];
    int uniform = 1;
    long sum = 0;
    for (int i = 0; i < W * H; i++) {
        if (dst[i] != y0) uniform = 0;
        sum += dst[i];
    }
    double avg = (double)sum / (W * H);
    printf("Y[0]=%u avg=%.1f uniform=%d\n", y0, avg, uniform);
    /* red -> limited BT601: Y = 16 + 65.481*0.299 + 128.553*0 + 25.064*0 = 35.6? No:
     * full formula: Y = 16 + (65.481*R + 128.553*G + 24.966*B)/255 = 16 + 65.481*255/255 = 81.5 */
    int ok = (y0 > 74 && y0 < 90) && avg > 74 && avg < 90;
    printf("%s: RGA cvt RGBA->NV12 Y=%u (expected ~81.5)\n", ok ? "RGA_PASS" : "RGA_MISMATCH", y0);
    return ok ? 0 : 3;
}
