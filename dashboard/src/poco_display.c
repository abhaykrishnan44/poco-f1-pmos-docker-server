#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

/* ---------------- Display / Framebuffer State ---------------- */

struct drm_state {
    int fd;
    uint32_t conn_id;
    uint32_t crtc_id;
    uint32_t dpms_prop_id;
    uint32_t fb_id;
    uint32_t handle;
    uint32_t size;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint32_t ui_top_inset;
    uint32_t *fb_map;
    uint32_t *backbuf;
    drmModeModeInfo mode;
    int is_on;
};

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static void write_sysfs(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd >= 0) {
        ssize_t n = write(fd, val, strlen(val));
        (void)n;
        close(fd);
    }
}

static int read_sysfs_str(const char *path, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return -1;
    out[0] = '\0';
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, out, out_sz - 1);
    close(fd);
    if (n <= 0) {
        out[0] = '\0';
        return -1;
    }
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) {
        out[--n] = '\0';
    }
    return 0;
}

static uint32_t find_dpms_prop(int fd, drmModeConnector *conn) {
    for (int i = 0; i < conn->count_props; i++) {
        drmModePropertyRes *prop = drmModeGetProperty(fd, conn->props[i]);
        if (!prop) continue;
        if (strcmp(prop->name, "DPMS") == 0) {
            uint32_t id = prop->prop_id;
            drmModeFreeProperty(prop);
            return id;
        }
        drmModeFreeProperty(prop);
    }
    return 0;
}

static int init_drm(struct drm_state *st) {
    memset(st, 0, sizeof(*st));
    st->fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (st->fd < 0) {
        perror("open /dev/dri/card0");
        return -1;
    }

    drmModeRes *res = drmModeGetResources(st->fd);
    if (!res) {
        perror("drmModeGetResources");
        return -1;
    }

    drmModeConnector *conn = NULL;
    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnector *c = drmModeGetConnector(st->fd, res->connectors[i]);
        if (!c) continue;
        if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) {
            conn = c;
            break;
        }
        drmModeFreeConnector(c);
    }
    if (!conn) {
        fprintf(stderr, "No connected DRM connector found\n");
        drmModeFreeResources(res);
        return -1;
    }

    st->conn_id = conn->connector_id;
    st->mode = conn->modes[0];
    for (int i = 0; i < conn->count_modes; i++) {
        if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) {
            st->mode = conn->modes[i];
            break;
        }
    }
    st->dpms_prop_id = find_dpms_prop(st->fd, conn);

    uint32_t possible_crtcs = 0;
    if (conn->encoder_id) {
        drmModeEncoder *enc = drmModeGetEncoder(st->fd, conn->encoder_id);
        if (enc) {
            st->crtc_id = enc->crtc_id;
            possible_crtcs = enc->possible_crtcs;
            drmModeFreeEncoder(enc);
        }
    } else if (conn->count_encoders > 0) {
        drmModeEncoder *enc = drmModeGetEncoder(st->fd, conn->encoders[0]);
        if (enc) {
            possible_crtcs = enc->possible_crtcs;
            drmModeFreeEncoder(enc);
        }
    }

    if (!st->crtc_id) {
        for (int i = 0; i < res->count_crtcs; i++) {
            if (possible_crtcs & (1u << i)) {
                st->crtc_id = res->crtcs[i];
                break;
            }
        }
        if (!st->crtc_id && res->count_crtcs > 0) {
            st->crtc_id = res->crtcs[0];
        }
    }

    drmModeFreeConnector(conn);
    drmModeFreeResources(res);

    if (!st->crtc_id) {
        fprintf(stderr, "No CRTC found\n");
        return -1;
    }

    st->width = st->mode.hdisplay;
    st->height = st->mode.vdisplay;

    struct drm_mode_create_dumb creq = {0};
    creq.width = st->width;
    creq.height = st->height;
    creq.bpp = 32;
    if (drmIoctl(st->fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
        perror("DRM_IOCTL_MODE_CREATE_DUMB");
        return -1;
    }
    st->handle = creq.handle;
    st->size = creq.size;
    st->pitch = creq.pitch;

    if (drmModeAddFB(st->fd, st->width, st->height, 24, 32,
                     creq.pitch, creq.handle, &st->fb_id) < 0) {
        perror("drmModeAddFB");
        return -1;
    }

    struct drm_mode_map_dumb mreq = {0};
    mreq.handle = creq.handle;
    if (drmIoctl(st->fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
        perror("DRM_IOCTL_MODE_MAP_DUMB");
        return -1;
    }
    st->fb_map = mmap(0, creq.size, PROT_READ | PROT_WRITE, MAP_SHARED, st->fd, mreq.offset);
    if (st->fb_map == MAP_FAILED) {
        perror("mmap dumb fb");
        st->fb_map = NULL;
        return -1;
    }

    st->backbuf = malloc(creq.size);
    if (!st->backbuf) {
        perror("malloc backbuf");
        return -1;
    }
    memset(st->backbuf, 0, creq.size);
    return 0;
}

static void present_fb(struct drm_state *st) {
    if (st->fb_map && st->backbuf) {
        memcpy(st->fb_map, st->backbuf, st->size);
    }
}

static int uses_soft_dt2w(void) {
    return access("/sys/bus/i2c/drivers/novatek-nvt-ts", F_OK) == 0 &&
           access("/sys/bus/i2c/drivers/NVT-ts", F_OK) != 0;
}

static const char *detect_backlight_dir(void) {
    return (access("/sys/class/backlight/backlight/brightness", F_OK) == 0)
        ? "/sys/class/backlight/backlight"
        : "/sys/class/backlight/panel0-backlight";
}

static void set_display(struct drm_state *st, int on) {
    if (!st->fb_map || !st->backbuf) return;
    const char *bl_dir = detect_backlight_dir();
    char bl_pow[96], bl_bri[96];
    snprintf(bl_pow, sizeof(bl_pow), "%s/bl_power", bl_dir);
    snprintf(bl_bri, sizeof(bl_bri), "%s/brightness", bl_dir);
    if (on) {
        present_fb(st);
        if (drmModeSetCrtc(st->fd, st->crtc_id, st->fb_id, 0, 0,
                           &st->conn_id, 1, &st->mode) < 0) {
            perror("drmModeSetCrtc on");
        }
        if (st->dpms_prop_id) {
            drmModeConnectorSetProperty(st->fd, st->conn_id, st->dpms_prop_id, DRM_MODE_DPMS_ON);
        }
        char bl_max[96], mbuf[32], val[32];
        snprintf(bl_max, sizeof(bl_max), "%s/max_brightness", bl_dir);
        int max_b = (read_sysfs_str(bl_max, mbuf, sizeof(mbuf)) == 0 && atoi(mbuf) > 0) ? atoi(mbuf) : 255;
        int target_b = (max_b > 255) ? (max_b / 2) : 180;
        snprintf(val, sizeof(val), "%d", target_b);
        write_sysfs(bl_pow, "0");
        write_sysfs(bl_bri, val);
        st->is_on = 1;
        {
            static int logged_on = 0;
            if (!logged_on) {
                fprintf(stderr, "poco_display: display ON\n");
                logged_on = 1;
            }
        }
    } else {
        write_sysfs(bl_bri, "0");
        write_sysfs(bl_pow, "4");
        if (uses_soft_dt2w()) {
            /* Mainline novatek-nvt-ts is devlinked to the DSI panel and has no
             * hardware gesture_enable/KEY_WAKEUP support. Keep CRTC/DSI alive
             * with a black framebuffer so double-tap events keep arriving. */
            memset(st->fb_map, 0, st->size);
        } else {
            if (st->dpms_prop_id) {
                drmModeConnectorSetProperty(st->fd, st->conn_id, st->dpms_prop_id, DRM_MODE_DPMS_OFF);
            }
            drmModeSetCrtc(st->fd, st->crtc_id, 0, 0, 0, NULL, 0, NULL);
        }
        st->is_on = 0;
    }
}

/* ---------------- Compact 5x7 ASCII Font (0x20..0x7E) ---------------- */

static const uint8_t FONT5X7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /*   */
    {0x00,0x00,0x5F,0x00,0x00}, /* ! */
    {0x00,0x07,0x00,0x07,0x00}, /* " */
    {0x14,0x7F,0x14,0x7F,0x14}, /* # */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* $ */
    {0x23,0x13,0x08,0x64,0x62}, /* % */
    {0x36,0x49,0x55,0x22,0x50}, /* & */
    {0x00,0x05,0x03,0x00,0x00}, /* ' */
    {0x00,0x1C,0x22,0x41,0x00}, /* ( */
    {0x00,0x41,0x22,0x1C,0x00}, /* ) */
    {0x14,0x08,0x3E,0x08,0x14}, /* * */
    {0x08,0x08,0x3E,0x08,0x08}, /* + */
    {0x00,0x50,0x30,0x00,0x00}, /* , */
    {0x08,0x08,0x08,0x08,0x08}, /* - */
    {0x00,0x60,0x60,0x00,0x00}, /* . */
    {0x20,0x10,0x08,0x04,0x02}, /* / */
    {0x3E,0x51,0x49,0x45,0x3E}, /* 0 */
    {0x00,0x42,0x7F,0x40,0x00}, /* 1 */
    {0x42,0x61,0x51,0x49,0x46}, /* 2 */
    {0x21,0x41,0x45,0x4B,0x31}, /* 3 */
    {0x18,0x14,0x12,0x7F,0x10}, /* 4 */
    {0x27,0x45,0x45,0x45,0x39}, /* 5 */
    {0x3C,0x4A,0x49,0x49,0x30}, /* 6 */
    {0x01,0x71,0x09,0x05,0x03}, /* 7 */
    {0x36,0x49,0x49,0x49,0x36}, /* 8 */
    {0x06,0x49,0x49,0x29,0x1E}, /* 9 */
    {0x00,0x36,0x36,0x00,0x00}, /* : */
    {0x00,0x56,0x36,0x00,0x00}, /* ; */
    {0x08,0x14,0x22,0x41,0x00}, /* < */
    {0x14,0x14,0x14,0x14,0x14}, /* = */
    {0x00,0x41,0x22,0x14,0x08}, /* > */
    {0x02,0x01,0x51,0x09,0x06}, /* ? */
    {0x32,0x49,0x79,0x41,0x3E}, /* @ */
    {0x7E,0x11,0x11,0x11,0x7E}, /* A */
    {0x7F,0x49,0x49,0x49,0x36}, /* B */
    {0x3E,0x41,0x41,0x41,0x22}, /* C */
    {0x7F,0x41,0x41,0x22,0x1C}, /* D */
    {0x7F,0x49,0x49,0x49,0x41}, /* E */
    {0x7F,0x09,0x09,0x09,0x01}, /* F */
    {0x3E,0x41,0x49,0x49,0x7A}, /* G */
    {0x7F,0x08,0x08,0x08,0x7F}, /* H */
    {0x00,0x41,0x7F,0x41,0x00}, /* I */
    {0x20,0x40,0x41,0x3F,0x01}, /* J */
    {0x7F,0x08,0x14,0x22,0x41}, /* K */
    {0x7F,0x40,0x40,0x40,0x40}, /* L */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* M */
    {0x7F,0x04,0x08,0x10,0x7F}, /* N */
    {0x3E,0x41,0x41,0x41,0x3E}, /* O */
    {0x7F,0x09,0x09,0x09,0x06}, /* P */
    {0x3E,0x41,0x51,0x21,0x5E}, /* Q */
    {0x7F,0x09,0x19,0x29,0x46}, /* R */
    {0x46,0x49,0x49,0x49,0x31}, /* S */
    {0x01,0x01,0x7F,0x01,0x01}, /* T */
    {0x3F,0x40,0x40,0x40,0x3F}, /* U */
    {0x1F,0x20,0x40,0x20,0x1F}, /* V */
    {0x3F,0x40,0x38,0x40,0x3F}, /* W */
    {0x63,0x14,0x08,0x14,0x63}, /* X */
    {0x07,0x08,0x70,0x08,0x07}, /* Y */
    {0x61,0x51,0x49,0x45,0x43}, /* Z */
    {0x00,0x7F,0x41,0x41,0x00}, /* [ */
    {0x02,0x04,0x08,0x10,0x20}, /* \ */
    {0x00,0x41,0x41,0x7F,0x00}, /* ] */
    {0x04,0x02,0x01,0x02,0x04}, /* ^ */
    {0x40,0x40,0x40,0x40,0x40}, /* _ */
    {0x00,0x01,0x02,0x04,0x00}, /* ` */
    {0x20,0x54,0x54,0x54,0x78}, /* a */
    {0x7F,0x48,0x44,0x44,0x38}, /* b */
    {0x38,0x44,0x44,0x44,0x20}, /* c */
    {0x38,0x44,0x44,0x48,0x7F}, /* d */
    {0x38,0x54,0x54,0x54,0x18}, /* e */
    {0x08,0x7E,0x09,0x01,0x02}, /* f */
    {0x0C,0x52,0x52,0x52,0x3E}, /* g */
    {0x7F,0x08,0x04,0x04,0x78}, /* h */
    {0x00,0x44,0x7D,0x40,0x00}, /* i */
    {0x20,0x40,0x44,0x3D,0x00}, /* j */
    {0x7F,0x10,0x28,0x44,0x00}, /* k */
    {0x00,0x41,0x7F,0x40,0x00}, /* l */
    {0x7C,0x04,0x18,0x04,0x78}, /* m */
    {0x7C,0x08,0x04,0x04,0x78}, /* n */
    {0x38,0x44,0x44,0x44,0x38}, /* o */
    {0x7C,0x14,0x14,0x14,0x08}, /* p */
    {0x08,0x14,0x14,0x18,0x7C}, /* q */
    {0x7C,0x08,0x04,0x04,0x08}, /* r */
    {0x48,0x54,0x54,0x54,0x20}, /* s */
    {0x04,0x3F,0x44,0x40,0x20}, /* t */
    {0x3C,0x40,0x40,0x20,0x7C}, /* u */
    {0x1C,0x20,0x40,0x20,0x1C}, /* v */
    {0x3C,0x40,0x30,0x40,0x3C}, /* w */
    {0x44,0x28,0x10,0x28,0x44}, /* x */
    {0x0C,0x50,0x50,0x50,0x3C}, /* y */
    {0x44,0x64,0x54,0x4C,0x44}, /* z */
    {0x00,0x08,0x36,0x41,0x00}, /* { */
    {0x00,0x00,0x7F,0x00,0x00}, /* | */
    {0x00,0x41,0x36,0x08,0x00}, /* } */
    {0x10,0x08,0x08,0x10,0x08}  /* ~ */
};

/* ---------------- 2D Drawing Primitives ---------------- */

/* Map dashboard coordinates into the area below the display cutout.
 * The boot selector leaves ui_top_inset at zero. */
static inline int ui_physical_y(const struct drm_state *st, int y) {
    if (!st->ui_top_inset || !st->height) return y;
    return (int)st->ui_top_inset +
        (int)((int64_t)y * (st->height - st->ui_top_inset) / st->height);
}

static inline void put_px(struct drm_state *st, int x, int y, uint32_t c) {
    if ((unsigned)x < st->width && (unsigned)y < st->height) {
        uint32_t stride = st->pitch / 4;
        st->backbuf[ui_physical_y(st, y) * stride + x] = c;
    }
}

static void fill_rect(struct drm_state *st, int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > (int)st->width ? (int)st->width : x + w;
    int y1 = y + h > (int)st->height ? (int)st->height : y + h;
    if (y0 >= y1 || x0 >= x1) return;
    y0 = ui_physical_y(st, y0);
    y1 = ui_physical_y(st, y1);
    uint32_t stride = st->pitch / 4;
    for (int py = y0; py < y1; py++) {
        uint32_t *row = st->backbuf + py * stride;
        for (int px = x0; px < x1; px++) {
            row[px] = c;
        }
    }
}

static void fill_round_rect(struct drm_state *st, int x, int y, int w, int h, int r, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    if (r <= 0) {
        fill_rect(st, x, y, w, h, c);
        return;
    }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;

    fill_rect(st, x + r, y, w - 2 * r, h, c);
    fill_rect(st, x, y + r, r, h - 2 * r, c);
    fill_rect(st, x + w - r, y + r, r, h - 2 * r, c);

    int r2 = r * r;
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            int cx = r - 1 - dx;
            int cy = r - 1 - dy;
            if (cx * cx + cy * cy <= r2) {
                put_px(st, x + dx, y + dy, c);
                put_px(st, x + w - 1 - dx, y + dy, c);
                put_px(st, x + dx, y + h - 1 - dy, c);
                put_px(st, x + w - 1 - dx, y + h - 1 - dy, c);
            }
        }
    }
}

static void stroke_round_rect(struct drm_state *st, int x, int y, int w, int h, int r, int b, uint32_t c) {
    if (b <= 0) return;
    fill_rect(st, x + r, y, w - 2 * r, b, c);
    fill_rect(st, x + r, y + h - b, w - 2 * r, b, c);
    fill_rect(st, x, y + r, b, h - 2 * r, c);
    fill_rect(st, x + w - b, y + r, b, h - 2 * r, c);

    if (r > 0) {
        int ro2 = r * r;
        int ri = r > b ? r - b : 0;
        int ri2 = ri * ri;
        for (int dy = 0; dy < r; dy++) {
            for (int dx = 0; dx < r; dx++) {
                int cx = r - 1 - dx;
                int cy = r - 1 - dy;
                int d2 = cx * cx + cy * cy;
                if (d2 <= ro2 && d2 >= ri2) {
                    put_px(st, x + dx, y + dy, c);
                    put_px(st, x + w - 1 - dx, y + dy, c);
                    put_px(st, x + dx, y + h - 1 - dy, c);
                    put_px(st, x + w - 1 - dx, y + h - 1 - dy, c);
                }
            }
        }
    }
}

static void draw_char(struct drm_state *st, int x, int y, char ch, int scale, uint32_t c) {
    unsigned char uc = (unsigned char)ch;
    if (uc < 0x20 || uc > 0x7E) uc = '?';
    const uint8_t *glyph = FONT5X7[uc - 0x20];
    for (int col = 0; col < 5; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; row++) {
            if (bits & (1u << row)) {
                fill_rect(st, x + col * scale, y + row * scale, scale, scale, c);
            }
        }
    }
}

static int text_width(const char *s, int scale) {
    size_t n = strlen(s);
    if (n == 0) return 0;
    return (int)(n * 6 - 1) * scale;
}

static void draw_text_clipped(struct drm_state *st, int x, int y, const char *s, int scale, uint32_t c, int max_w) {
    int adv = 6 * scale;
    int cx = x;
    for (size_t i = 0; s[i]; i++) {
        if (max_w > 0 && cx + 5 * scale > x + max_w) break;
        draw_char(st, cx, y, s[i], scale, c);
        cx += adv;
    }
}

static void draw_text_centered(struct drm_state *st, int rx, int ry, int rw, int rh, const char *s, int scale, uint32_t c) {
    int tw = text_width(s, scale);
    int th = 7 * scale;
    int tx = rx + (rw - tw) / 2;
    int ty = ry + (rh - th) / 2;
    if (tx < rx + 4) tx = rx + 4;
    draw_text_clipped(st, tx, ty, s, scale, c, rw - 8);
}

/* ---------------- Wi-Fi & Network Management ---------------- */

#define MAX_APS 32
#define MAX_SSID 64
#define MAX_PASS 64

struct wifi_ap {
    char ssid[MAX_SSID];
    int rssi;
    int freq;
    int secured;
};

enum kbd_layer {
    KBD_LOWER = 0,
    KBD_UPPER = 1,
    KBD_SYM1  = 2,
    KBD_SYM2  = 3
};

enum ui_page {
    PAGE_OVERVIEW = 0,
    PAGE_STATS    = 1,
    PAGE_DOCKER   = 2,
    PAGE_HA       = 3,
    PAGE_POWER    = 4
};

struct docker_ctr {
    char name[48];
    char state[20];
    char status[48];
    char image[64];
    char cpu[16];
    char mem[32];
    int host_port;
    int port_up;
};

struct docker_img {
    char repo[80];
    char id[24];
    char size[24];
};

struct ha_entity {
    char entity_id[64];
    char domain[24];
    char name[48];
    char state[32];
    char unit[16];
    int controllable;
    int priority;
};

#define MAX_CTRS 12
#define MAX_IMGS 24
#define MAX_HA_LOGS 12
#define MAX_HA_ENTS 64
#define HA_PER_PAGE 8

struct ui_rect {
    int x, y, w, h;
};

static int hit_rect(const struct ui_rect *r, int px, int py) {
    return px >= r->x && px < r->x + r->w && py >= r->y && py < r->y + r->h;
}

struct app_state {
    struct drm_state drm;

    /* Display power / timeout */
    uint64_t idle_timeout_ms;
    uint64_t last_activity_ms;
    int dirty;
    enum ui_page page;
    int power_confirm;

    /* Touchscreen tracking */
    int touch_fd;
    struct input_absinfo abs_x;
    struct input_absinfo abs_y;
    int cur_slot;
    int active_slot;
    int touch_down;
    int raw_x;
    int raw_y;
    int tap_x;
    int tap_y;
    uint64_t last_wake_tap_ms;
    int last_wake_tap_x;
    int last_wake_tap_y;

    /* Wi-Fi state */
    struct wifi_ap aps[MAX_APS];
    int ap_count;
    int ap_page;
    int selected_ap;
    char selected_ssid[MAX_SSID];
    int selected_secured;

    char password[MAX_PASS];
    int pass_len;
    int show_password;
    enum kbd_layer layer;

    char status_line[128];
    char wlan_ip[32];
    char connecting_ssid[MAX_SSID];
    char connected_ssid[MAX_SSID];
    int wlan_associated;
    int is_connected;
    int user_disconnected;
    int wifi_disabled;
    int usb_carrier;
    int usb_failover;
    char lan_ip_saved[32];
    int ntp_synced;
    int bat_pct;
    char bat_status[32];
    int charge_limited;
    int charging_to_max;

    /* Detailed Battery & System Stats (Page 2) */
    int bat_mv;
    int bat_ma;
    int bat_avg_ma;
    int bat_temp_dc;
    int bat_slate;
    int bat_full_cap;
    int bat_siop;
    int bat_rechg;
    int usb_online;
    long uptime_s;
    int cpu_cores;
    char load_str[48];
    unsigned long mem_total_mb;
    unsigned long mem_used_mb;
    unsigned long mem_avail_mb;
    unsigned long fs_data_used, fs_data_tot;
    unsigned long fs_root_used, fs_root_tot;
    unsigned long fs_dkr_used, fs_dkr_tot;
    unsigned long fs_cache_used, fs_cache_tot;
    unsigned long fs_run_used, fs_run_tot;
    char kern_rel[48];
    char host_name[48];
    char time_str[32];

#define MAX_THERMS 48
    struct {
        char name[32];
        int temp_mc;
    } therms[MAX_THERMS];
    int therm_count;

    /* Docker & Home Assistant State (Pages 3 & 4) */
    int docker_up;
    char docker_ver[32];
    struct docker_ctr ctrs[MAX_CTRS];
    int ctr_count;
    int selected_ctr;
    struct docker_img imgs[MAX_IMGS];
    int img_count;
    int ha_present;
    int ha_running;
    int ha_port_up;
    char ha_status[48];
    char ha_cpu[16];
    char ha_mem[32];
    char ha_cfg_size[24];
    char ha_logs[MAX_HA_LOGS][112];
    int ha_log_count;
    struct ha_entity ha_ents[MAX_HA_ENTS];
    int ha_ent_count;
    int ha_page;
    int ha_has_token;
    int ha_token_err;
    char cmd_status[128];

    /* Async worker pipes */
    int scan_fd;
    pid_t scan_pid;
    char *scan_buf;
    size_t scan_len;
    size_t scan_cap;

    int conn_fd;
    pid_t conn_pid;
    char conn_buf[256];
    size_t conn_len;

    int dkr_fd;
    pid_t dkr_pid;
    char *dkr_buf;
    size_t dkr_len;
    size_t dkr_cap;

    int cmd_fd;
    pid_t cmd_pid;
    char cmd_buf[512];
    size_t cmd_len;

    uint64_t last_net_poll_ms;
    uint64_t last_dkr_poll_ms;
    uint64_t last_auto_retry_ms;
    uint64_t last_web_poll_ms;

    int web_listen_fd;
    int web_alt_fd;

    char web_user[32];
    char web_salt[33];
    char web_hash[65];
    struct {
        char sid[65];
        uint64_t exp_ms;
    } web_sessions[16];
    int web_fail_count;
    uint64_t web_lock_until_ms;
};

#define WEB_PORT 80
#define WEB_ALT_PORT 8080
#define MAX_WEB_CLIENTS 12
#define MAX_WEB_SESSIONS 16
#define WEB_SESSION_TTL_MS (24ULL * 3600ULL * 1000ULL)
#define WEB_AUTH_FILE "/var/lib/poco/web_auth.conf"
#define WEB_AUTH_FALLBACK "/var/lib/poco/web_auth.conf"

struct web_client {
    int fd;
    char rx[4096];
    size_t rx_len;
    char *tx;
    size_t tx_len;
    size_t tx_off;
    uint64_t accept_ms;
};

static void read_iface_ipv4(const char *ifname, char *out, size_t out_sz) {
    out[0] = '\0';
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (ioctl(s, SIOCGIFADDR, &ifr) == 0) {
        struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
        inet_ntop(AF_INET, &sin->sin_addr, out, out_sz);
    }
    close(s);
}

#define CHG_LIMIT_MIN 50
#define CHG_LIMIT_MAX 66

static int uses_nm(void) {
    return access("/usr/bin/nmcli", X_OK) == 0 && access("/run/NetworkManager", F_OK) == 0;
}

static int run_argv_quiet(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) return -1;
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return -1;
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

static void read_connected_ssid_once(char *out, size_t out_sz) {
    out[0] = '\0';
    int pfd[2];
    if (pipe(pfd) < 0) return;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    int nm = uses_nm();
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        close(pfd[1]);
        if (nm) {
            execl("/usr/sbin/iw", "iw", "dev", "wlan0", "link", NULL);
        } else {
            execl("/sbin/wpa_cli", "wpa_cli", "-i", "wlan0", "status", NULL);
        }
        _exit(1);
    }
    close(pfd[1]);
    if (pid > 0) {
        char buf[1024] = {0};
        size_t tot = 0;
        while (tot < sizeof(buf) - 1) {
            ssize_t r = read(pfd[0], buf + tot, sizeof(buf) - 1 - tot);
            if (r <= 0) break;
            tot += (size_t)r;
        }
        close(pfd[0]);
        waitpid(pid, NULL, 0);
        char *line = buf;
        while (line && *line) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = '\0';
            while (nm && (*line == ' ' || *line == '\t')) line++;
            if (nm && strncmp(line, "SSID: ", 6) == 0 && line[6] != '\0') {
                snprintf(out, out_sz, "%s", line + 6);
                return;
            }
            if (!nm && strncmp(line, "ssid=", 5) == 0 && line[5] != '\0') {
                snprintf(out, out_sz, "%s", line + 5);
                return;
            }
            line = nl ? nl + 1 : NULL;
        }
    } else {
        close(pfd[0]);
    }
}

static const char *usb0_ip_or_default(char *buf, size_t sz) {
    read_iface_ipv4("usb0", buf, sz);
    if (buf[0] == '\0') snprintf(buf, sz, "172.16.42.1");
    return buf;
}

static void enforce_charge_limit(struct app_state *app) {
    const char *imax_path = "/sys/class/power_supply/pmi8998-charger/current_max";
    if (access(imax_path, W_OK) != 0 || app->bat_pct < 0) {
        app->charge_limited = 0;
        app->charging_to_max = 0;
        return;
    }
    if (app->bat_pct >= CHG_LIMIT_MAX) {
        app->charge_limited = 1;
        app->charging_to_max = 0;
    } else if (app->bat_pct <= CHG_LIMIT_MIN) {
        app->charge_limited = 0;
        app->charging_to_max = 1;
    }
    /* Cap USB input at 100 mA while limited so USB stays online while battery coasts down.
     * Only write sysfs when the current value differs to avoid unnecessary PMIC churn. */
    const char *target = app->charge_limited ? "100000" : "1500000";
    char cur[32];
    if (read_sysfs_str(imax_path, cur, sizeof(cur)) != 0 || strcmp(cur, target) != 0) {
        write_sysfs(imax_path, target);
    }
    app->bat_slate = app->charge_limited ? 1 : 0;
    app->bat_full_cap = CHG_LIMIT_MAX;
    app->bat_rechg = CHG_LIMIT_MIN;
}

static void stop_scan(struct app_state *app) {
    if (app->scan_pid > 0) {
        kill(app->scan_pid, SIGTERM);
        waitpid(app->scan_pid, NULL, 0);
        app->scan_pid = 0;
    }
    if (app->scan_fd >= 0) {
        close(app->scan_fd);
        app->scan_fd = -1;
    }
}

static void read_fs_mb(const char *path, unsigned long *used_mb, unsigned long *tot_mb) {
    *used_mb = 0;
    *tot_mb = 0;
    struct statvfs sv;
    if (statvfs(path, &sv) == 0 && sv.f_blocks > 0) {
        unsigned long long tot = (unsigned long long)sv.f_blocks * sv.f_frsize;
        unsigned long long freeb = (unsigned long long)sv.f_bfree * sv.f_frsize;
        unsigned long long used = tot > freeb ? (tot - freeb) : 0;
        *tot_mb = (unsigned long)(tot / (1024ULL * 1024ULL));
        *used_mb = (unsigned long)(used / (1024ULL * 1024ULL));
    }
}

static int check_tcp_port(int port) {
    if (port <= 0 || port > 65535) return 0;
    int s = socket(AF_INET, SOCK_STREAM | O_NONBLOCK | O_CLOEXEC, 0);
    if (s < 0) return 0;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int r = connect(s, (struct sockaddr *)&sa, sizeof(sa));
    int up = 0;
    if (r == 0) {
        up = 1;
    } else if (errno == EINPROGRESS) {
        struct pollfd p = { .fd = s, .events = POLLOUT };
        if (poll(&p, 1, 80) > 0) {
            int err = 0;
            socklen_t el = sizeof(err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0) {
                up = 1;
            }
        }
    }
    close(s);
    return up;
}

static int parse_host_port(const char *ports_str) {
    if (!ports_str || !ports_str[0]) return 0;
    const char *p = ports_str;
    while (*p) {
        const char *arrow = strstr(p, "->");
        if (!arrow) break;
        const char *colon = arrow;
        while (colon > p && *(colon - 1) != ':') colon--;
        if (colon > p && *(colon - 1) == ':') {
            int val = atoi(colon);
            if (val > 0 && val <= 65535) return val;
        }
        p = arrow + 2;
    }
    return 0;
}

static void refresh_sys_stats(struct app_state *app) {
    char buf[64];
    if (read_sysfs_str("/sys/class/power_supply/battery/voltage_now", buf, sizeof(buf)) == 0 ||
        read_sysfs_str("/sys/class/power_supply/qcom-battery/voltage_now", buf, sizeof(buf)) == 0)
        app->bat_mv = (int)(atol(buf) / 1000L);
    if (read_sysfs_str("/sys/class/power_supply/battery/current_now", buf, sizeof(buf)) == 0 ||
        read_sysfs_str("/sys/class/power_supply/qcom-battery/current_now", buf, sizeof(buf)) == 0)
        app->bat_ma = (int)(atol(buf) / 1000L);
    if (read_sysfs_str("/sys/class/power_supply/battery/batt_current_ua_avg", buf, sizeof(buf)) == 0)
        app->bat_avg_ma = (int)(atol(buf) / 1000L);
    if (read_sysfs_str("/sys/class/power_supply/battery/temp", buf, sizeof(buf)) == 0 ||
        read_sysfs_str("/sys/class/power_supply/qcom-battery/temp", buf, sizeof(buf)) == 0)
        app->bat_temp_dc = atoi(buf);
    if (read_sysfs_str("/sys/class/power_supply/battery/batt_slate_mode", buf, sizeof(buf)) == 0)
        app->bat_slate = atoi(buf);
    if (read_sysfs_str("/sys/class/power_supply/battery/batt_full_capacity", buf, sizeof(buf)) == 0)
        app->bat_full_cap = atoi(buf);
    if (read_sysfs_str("/sys/class/power_supply/battery/siop_level", buf, sizeof(buf)) == 0)
        app->bat_siop = atoi(buf);
    if (read_sysfs_str("/sys/class/power_supply/battery/batt_soc_rechg", buf, sizeof(buf)) == 0)
        app->bat_rechg = atoi(buf);
    if (read_sysfs_str("/sys/class/power_supply/usb/online", buf, sizeof(buf)) == 0 ||
        read_sysfs_str("/sys/class/power_supply/pmi8998-charger/online", buf, sizeof(buf)) == 0)
        app->usb_online = atoi(buf);

    struct sysinfo si;
    if (sysinfo(&si) == 0) app->uptime_s = si.uptime;
    app->cpu_cores = (int)sysconf(_SC_NPROCESSORS_ONLN);

    FILE *lf = fopen("/proc/loadavg", "r");
    if (lf) {
        char a[16] = {0}, b[16] = {0}, c[16] = {0};
        if (fscanf(lf, "%15s %15s %15s", a, b, c) == 3) {
            snprintf(app->load_str, sizeof(app->load_str), "%s %s %s", a, b, c);
        }
        fclose(lf);
    }

    FILE *mf = fopen("/proc/meminfo", "r");
    if (mf) {
        char line[128];
        unsigned long mt = 0, ma = 0;
        while (fgets(line, sizeof(line), mf)) {
            if (sscanf(line, "MemTotal: %lu kB", &mt) == 1) continue;
            if (sscanf(line, "MemAvailable: %lu kB", &ma) == 1) continue;
        }
        fclose(mf);
        app->mem_total_mb = mt / 1024UL;
        app->mem_avail_mb = ma / 1024UL;
        app->mem_used_mb = app->mem_total_mb > app->mem_avail_mb ? (app->mem_total_mb - app->mem_avail_mb) : 0;
    }

    struct utsname un;
    if (uname(&un) == 0) {
        snprintf(app->host_name, sizeof(app->host_name), "%.47s", un.nodename);
        snprintf(app->kern_rel, sizeof(app->kern_rel), "%.47s", un.release);
    }

    tzset();
    time_t now = time(NULL);
    struct tm tm_now;
    if (localtime_r(&now, &tm_now)) {
        strftime(app->time_str, sizeof(app->time_str), "%Y-%m-%d %H:%M:%S %Z", &tm_now);
    }

    read_fs_mb("/var/lib/poco", &app->fs_data_used, &app->fs_data_tot);
    read_fs_mb("/", &app->fs_root_used, &app->fs_root_tot);
    read_fs_mb("/var/lib/docker", &app->fs_dkr_used, &app->fs_dkr_tot);
    read_fs_mb("/var/lib/poco", &app->fs_cache_used, &app->fs_cache_tot);
    read_fs_mb("/run", &app->fs_run_used, &app->fs_run_tot);
    app->ha_port_up = check_tcp_port(8123);
    for (int i = 0; i < app->ctr_count; i++) {
        if (strcmp(app->ctrs[i].state, "running") == 0 && app->ctrs[i].host_port > 0) {
            app->ctrs[i].port_up = check_tcp_port(app->ctrs[i].host_port);
        } else {
            app->ctrs[i].port_up = 0;
        }
    }

    app->therm_count = 0;
    for (int i = 0; i < 64 && app->therm_count < MAX_THERMS; i++) {
        char tp[96], tv[96], tname[64] = {0}, tval[64] = {0};
        snprintf(tp, sizeof(tp), "/sys/class/thermal/thermal_zone%d/type", i);
        snprintf(tv, sizeof(tv), "/sys/class/thermal/thermal_zone%d/temp", i);
        if (read_sysfs_str(tp, tname, sizeof(tname)) == 0 &&
            read_sysfs_str(tv, tval, sizeof(tval)) == 0 &&
            tname[0] && tval[0]) {
            char *ep = NULL;
            long mc = strtol(tval, &ep, 10);
            if (ep != tval && mc > -40000L && mc < 150000L) {
                snprintf(app->therms[app->therm_count].name,
                         sizeof(app->therms[app->therm_count].name), "%s", tname);
                app->therms[app->therm_count].temp_mc = (int)mc;
                app->therm_count++;
            }
        }
    }
}

#define WIFI_DISABLED_FLAG "/var/lib/poco/wifi_disabled"
#define LAST_LAN_IP_FILE   "/var/lib/poco/last_lan_ip"

static int is_valid_ipv4(const char *s) {
    if (!s || !s[0] || strlen(s) > 15) return 0;
    int dots = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '.') dots++;
        else if (*p < '0' || *p > '9') return 0;
    }
    struct in_addr ina;
    return dots == 3 && inet_aton(s, &ina) != 0;
}

static int read_usb0_carrier(void) {
    int fd = open("/sys/class/net/usb0/carrier", O_RDONLY);
    if (fd < 0) return 0;
    char c = 0;
    ssize_t n = read(fd, &c, 1);
    close(fd);
    return (n == 1 && c == '1') ? 1 : 0;
}

static const char *effective_lan_ip(const struct app_state *app) {
    if (app->wlan_ip[0] != '\0') return app->wlan_ip;
    if (app->usb_failover && app->lan_ip_saved[0] != '\0') return app->lan_ip_saved;
    return "";
}

static void load_last_lan_ip(struct app_state *app) {
    snprintf(app->lan_ip_saved, sizeof(app->lan_ip_saved), "192.168.1.5");
    FILE *f = fopen(LAST_LAN_IP_FILE, "r");
    if (!f) return;
    char buf[32] = {0};
    if (fgets(buf, sizeof(buf), f)) {
        size_t l = strcspn(buf, " \t\r\n");
        buf[l] = '\0';
        if (is_valid_ipv4(buf)) {
            snprintf(app->lan_ip_saved, sizeof(app->lan_ip_saved), "%s", buf);
        }
    }
    fclose(f);
}

static void save_last_lan_ip(const char *ip) {
    if (!is_valid_ipv4(ip)) return;
    FILE *f = fopen(LAST_LAN_IP_FILE, "r");
    if (f) {
        char cur[32] = {0};
        if (fgets(cur, sizeof(cur), f)) {
            cur[strcspn(cur, " \t\r\n")] = '\0';
            if (strcmp(cur, ip) == 0) {
                fclose(f);
                return;
            }
        }
        fclose(f);
    }
    FILE *w = fopen(LAST_LAN_IP_FILE, "w");
    if (w) {
        fprintf(w, "%s\n", ip);
        fclose(w);
    }
}

static int run_sh_wait(const char *cmd) {
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl("/bin/sh", "sh", "-c", cmd, NULL);
        _exit(127);
    }
    if (pid < 0) return -1;
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return -1;
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

static int is_alpine_usb_subnet(void) {
    char usb_ip[32] = {0};
    read_iface_ipv4("usb0", usb_ip, sizeof(usb_ip));
    return strncmp(usb_ip, "10.42.0.", 8) == 0;
}

static void apply_usb_failover(struct app_state *app, int enable) {
    if (enable && !is_alpine_usb_subnet()) {
        app->usb_failover = 0;
        return;
    }
    const char *ip = is_valid_ipv4(app->lan_ip_saved) ? app->lan_ip_saved : "192.168.1.5";
    char net24[32];
    snprintf(net24, sizeof(net24), "%s", ip);
    char *last_dot = strrchr(net24, '.');
    if (last_dot) snprintf(last_dot, sizeof(net24) - (size_t)(last_dot - net24), ".0/24");
    else snprintf(net24, sizeof(net24), "192.168.1.0/24");

    char cmd[1024];
    if (enable) {
        snprintf(cmd, sizeof(cmd),
                 "/sbin/ip addr replace %s/32 dev lo 2>/dev/null || "
                 "{ /sbin/ip addr del %s/32 dev lo 2>/dev/null; /sbin/ip addr add %s/32 dev lo; }; "
                 "/sbin/ip route replace %s via 10.42.0.1 dev usb0 src %s 2>/dev/null; "
                 "/sbin/ip route replace default via 10.42.0.1 dev usb0 metric 400 src %s 2>/dev/null; "
                 "iptables -t nat -C POSTROUTING -s 172.16.0.0/12 ! -d 10.42.0.0/24 -o usb0 -j SNAT --to-source %s 2>/dev/null || "
                 "iptables -t nat -I POSTROUTING 1 -s 172.16.0.0/12 ! -d 10.42.0.0/24 -o usb0 -j SNAT --to-source %s 2>/dev/null; "
                 "grep -q nameserver /etc/resolv.conf 2>/dev/null || "
                 "printf 'nameserver 192.168.1.1\\nnameserver 192.168.1.2\\n' > /etc/resolv.conf",
                 ip, ip, ip, net24, ip, ip, ip, ip);
        run_sh_wait(cmd);
        app->usb_failover = 1;
    } else {
        snprintf(cmd, sizeof(cmd),
                 "while iptables -t nat -D POSTROUTING -s 172.16.0.0/12 ! -d 10.42.0.0/24 -o usb0 -j SNAT --to-source %s 2>/dev/null; do :; done; "
                 "while iptables -t nat -D POSTROUTING -s 172.16.0.0/12 -o usb0 -j SNAT --to-source %s 2>/dev/null; do :; done; "
                 "/sbin/ip route del %s via 10.42.0.1 dev usb0 2>/dev/null; "
                 "/sbin/ip route del default via 10.42.0.1 dev usb0 2>/dev/null; "
                 "/sbin/ip addr del %s/32 dev lo 2>/dev/null; "
                 "true",
                 ip, ip, net24, ip);
        run_sh_wait(cmd);
        app->usb_failover = 0;
    }
}

static void refresh_net_status(struct app_state *app) {
    char ip[32] = {0};
    read_iface_ipv4("wlan0", ip, sizeof(ip));
    snprintf(app->wlan_ip, sizeof(app->wlan_ip), "%s", ip);
    app->usb_carrier = read_usb0_carrier();

    int prev_conn = app->is_connected;
    char prev_ssid[MAX_SSID];
    snprintf(prev_ssid, sizeof(prev_ssid), "%s", app->connected_ssid);

    app->wlan_associated = 0;

    /* Quick non-blocking read of /sys/class/net/wlan0/operstate */
    int fd = open("/sys/class/net/wlan0/operstate", O_RDONLY);
    if (fd >= 0) {
        char stbuf[32] = {0};
        ssize_t n = read(fd, stbuf, sizeof(stbuf) - 1);
        close(fd);
        if (n > 0 && strncmp(stbuf, "up", 2) == 0) {
            app->wlan_associated = 1;
        }
    }

    if (app->wlan_associated && app->wlan_ip[0] != '\0') {
        app->is_connected = 1;
        snprintf(app->lan_ip_saved, sizeof(app->lan_ip_saved), "%s", app->wlan_ip);
        save_last_lan_ip(app->wlan_ip);
        if (app->usb_failover || !prev_conn) {
            apply_usb_failover(app, 0);
        }
        if (app->connected_ssid[0] == '\0') {
            if (app->connecting_ssid[0] != '\0') {
                snprintf(app->connected_ssid, sizeof(app->connected_ssid), "%s", app->connecting_ssid);
            } else {
                read_connected_ssid_once(app->connected_ssid, sizeof(app->connected_ssid));
            }
        }
        /* Once connected, stop any ongoing scan */
        if (app->scan_fd >= 0) {
            stop_scan(app);
        }
    } else {
        app->is_connected = 0;
        app->connected_ssid[0] = '\0';
        if (app->wifi_disabled && app->usb_carrier && !app->usb_failover) {
            apply_usb_failover(app, 1);
        }
    }

    int prev_bat = app->bat_pct;
    int prev_lim = app->charge_limited;
    char prev_bstat[32];
    snprintf(prev_bstat, sizeof(prev_bstat), "%s", app->bat_status);

    char bbuf[32];
    if (read_sysfs_str("/sys/class/power_supply/battery/capacity", bbuf, sizeof(bbuf)) == 0 ||
        read_sysfs_str("/sys/class/power_supply/qcom-battery/capacity", bbuf, sizeof(bbuf)) == 0) {
        int pct = atoi(bbuf);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        app->bat_pct = pct;
    } else {
        app->bat_pct = -1;
    }
    if (read_sysfs_str("/sys/class/power_supply/battery/status", bbuf, sizeof(bbuf)) == 0 ||
        read_sysfs_str("/sys/class/power_supply/qcom-battery/status", bbuf, sizeof(bbuf)) == 0) {
        snprintf(app->bat_status, sizeof(app->bat_status), "%s", bbuf);
    } else {
        app->bat_status[0] = '\0';
    }

    enforce_charge_limit(app);
    if (app->page == PAGE_STATS || app->page == PAGE_HA) {
        refresh_sys_stats(app);
    }

    if (prev_conn != app->is_connected || strcmp(prev_ssid, app->connected_ssid) != 0 ||
        prev_bat != app->bat_pct || prev_lim != app->charge_limited ||
        strcmp(prev_bstat, app->bat_status) != 0 || app->page == PAGE_STATS) {
        app->dirty = 1;
    }
}

static void parse_dkr_poll(struct app_state *app, const char *buf) {
    app->docker_up = 0;
    app->docker_ver[0] = '\0';
    app->ctr_count = 0;
    app->img_count = 0;
    app->ha_present = 0;
    app->ha_running = 0;
    snprintf(app->ha_status, sizeof(app->ha_status), "Not Running");
    app->ha_cpu[0] = '\0';
    app->ha_mem[0] = '\0';
    app->ha_cfg_size[0] = '\0';
    app->ha_log_count = 0;
    app->ha_has_token = 0;
    app->ha_token_err = 0;
    app->ha_ent_count = 0;

    char *copy = strdup(buf ? buf : "");
    if (!copy) return;

    int sec = 0; /* 1=VER, 2=CTRS, 3=STATS, 4=IMGS, 5=HACFG */
    char *line = copy;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';

        if (strcmp(line, "==VER==") == 0) { sec = 1; }
        else if (strcmp(line, "==CTRS==") == 0) { sec = 2; }
        else if (strcmp(line, "==STATS==") == 0) { sec = 3; }
        else if (strcmp(line, "==IMGS==") == 0) { sec = 4; }
        else if (strcmp(line, "==HACFG==") == 0) { sec = 5; }
        else if (line[0] != '\0') {
            if (sec == 1) {
                if (line[0] && strcmp(line, "DOWN") != 0) {
                    app->docker_up = 1;
                    snprintf(app->docker_ver, sizeof(app->docker_ver), "%s", line);
                }
            } else if (sec == 2 && app->ctr_count < MAX_CTRS) {
                char *p1 = strchr(line, '\t');
                char *p2 = p1 ? strchr(p1 + 1, '\t') : NULL;
                char *p3 = p2 ? strchr(p2 + 1, '\t') : NULL;
                char *p4 = p3 ? strchr(p3 + 1, '\t') : NULL;
                if (p1 && p2 && p3) {
                    *p1 = *p2 = *p3 = '\0';
                    if (p4) *p4 = '\0';
                    struct docker_ctr *c = &app->ctrs[app->ctr_count++];
                    memset(c, 0, sizeof(*c));
                    snprintf(c->name, sizeof(c->name), "%s", line);
                    snprintf(c->state, sizeof(c->state), "%s", p1 + 1);
                    snprintf(c->status, sizeof(c->status), "%s", p2 + 1);
                    snprintf(c->image, sizeof(c->image), "%s", p3 + 1);
                    if (p4) c->host_port = parse_host_port(p4 + 1);
                    if (strcmp(c->state, "running") == 0 && c->host_port > 0) {
                        c->port_up = check_tcp_port(c->host_port);
                    }
                    if (strcmp(c->name, "homeassistant") == 0) {
                        app->ha_present = 1;
                        app->ha_running = (strcmp(c->state, "running") == 0);
                        snprintf(app->ha_status, sizeof(app->ha_status), "%s", c->status);
                    }
                }
            } else if (sec == 3) {
                char *p1 = strchr(line, '\t');
                char *p2 = p1 ? strchr(p1 + 1, '\t') : NULL;
                if (p1 && p2) {
                    *p1 = *p2 = '\0';
                    for (int i = 0; i < app->ctr_count; i++) {
                        if (strcmp(app->ctrs[i].name, line) == 0) {
                            snprintf(app->ctrs[i].cpu, sizeof(app->ctrs[i].cpu), "%s", p1 + 1);
                            snprintf(app->ctrs[i].mem, sizeof(app->ctrs[i].mem), "%s", p2 + 1);
                        }
                    }
                    if (strcmp(line, "homeassistant") == 0) {
                        snprintf(app->ha_cpu, sizeof(app->ha_cpu), "%s", p1 + 1);
                        snprintf(app->ha_mem, sizeof(app->ha_mem), "%s", p2 + 1);
                    }
                }
            } else if (sec == 4 && app->img_count < MAX_IMGS) {
                char *p1 = strchr(line, '\t');
                if (p1) {
                    *p1 = '\0';
                    char *p2 = strchr(p1 + 1, '\t');
                    struct docker_img *im = &app->imgs[app->img_count++];
                    snprintf(im->repo, sizeof(im->repo), "%s", line);
                    if (p2) {
                        *p2 = '\0';
                        snprintf(im->id, sizeof(im->id), "%s", p1 + 1);
                        snprintf(im->size, sizeof(im->size), "%s", p2 + 1);
                    } else {
                        im->id[0] = '\0';
                        snprintf(im->size, sizeof(im->size), "%s", p1 + 1);
                    }
                }
            } else if (sec == 5) {
                char *sp = strchr(line, '\t');
                if (!sp) sp = strchr(line, ' ');
                if (sp) *sp = '\0';
                snprintf(app->ha_cfg_size, sizeof(app->ha_cfg_size), "%s", line);
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    free(copy);

    for (int i = 1; i < app->ctr_count; i++) {
        if (strcmp(app->ctrs[i].name, "homeassistant") == 0) {
            struct docker_ctr tmp = app->ctrs[0];
            app->ctrs[0] = app->ctrs[i];
            app->ctrs[i] = tmp;
            break;
        }
    }

    int total_cp = (app->ctr_count + 3) / 4;
    if (total_cp < 1) total_cp = 1;
    if (app->ha_page >= total_cp) app->ha_page = total_cp - 1;

    if (app->selected_ctr >= app->ctr_count) {
        app->selected_ctr = app->ctr_count > 0 ? 0 : -1;
    }
    app->ha_port_up = check_tcp_port(8123);
}

static void start_dkr_poll(struct app_state *app) {
    if (app->dkr_fd >= 0) return;
    int pfd[2];
    if (pipe(pfd) < 0) return;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        close(pfd[1]);
        const char *sc =
            "HDIR=/var/lib/poco/homeassistant;"
            "[ -d /var/lib/poco/homeassistant ] && HDIR=/var/lib/poco/homeassistant;"
            "echo '==VER==';"
            "docker version --format '{{.Server.Version}}' 2>/dev/null || echo DOWN;"
            "echo '==CTRS==';"
            "docker ps -a --format '{{.Names}}\t{{.State}}\t{{.Status}}\t{{.Image}}\t{{.Ports}}' 2>/dev/null;"
            "echo '==STATS==';"
            "docker stats --no-stream --format '{{.Name}}\t{{.CPUPerc}}\t{{.MemUsage}}' 2>/dev/null;"
            "echo '==IMGS==';"
            "docker images --format '{{.Repository}}:{{.Tag}}\t{{.ID}}\t{{.Size}}' 2>/dev/null;"
            "echo '==HACFG==';"
            "du -sh \"$HDIR\" 2>/dev/null || echo '0B'";
        execl("/bin/sh", "sh", "-c", sc, NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return;
    }
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    app->dkr_fd = pfd[0];
    app->dkr_pid = pid;
    app->dkr_len = 0;
    if (!app->dkr_buf) {
        app->dkr_cap = 131072;
        app->dkr_buf = malloc(app->dkr_cap);
    }
}

static void start_cmd(struct app_state *app, const char *label, const char *sh_cmd) {
    if (app->cmd_fd >= 0) return;
    int pfd[2];
    if (pipe(pfd) < 0) return;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execl("/bin/sh", "sh", "-c", sh_cmd, NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return;
    }
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    app->cmd_fd = pfd[0];
    app->cmd_pid = pid;
    app->cmd_len = 0;
    snprintf(app->cmd_status, sizeof(app->cmd_status), "%s...", label);
    app->dirty = 1;
}

static void kill_pidfile(const char *pidfile) {
    FILE *f = fopen(pidfile, "r");
    if (!f) return;
    int pid = 0;
    if (fscanf(f, "%d", &pid) == 1 && pid > 1) {
        kill(pid, SIGTERM);
        usleep(150000);
        kill(pid, SIGKILL);
    }
    fclose(f);
    unlink(pidfile);
}

static void do_disconnect(struct app_state *app) {
    if (app->conn_pid > 0) {
        kill(app->conn_pid, SIGKILL);
        waitpid(app->conn_pid, NULL, 0);
        app->conn_pid = 0;
    }
    if (app->conn_fd >= 0) {
        close(app->conn_fd);
        app->conn_fd = -1;
    }
    app->connecting_ssid[0] = '\0';
    app->connected_ssid[0] = '\0';
    kill_pidfile("/run/udhcpc_wlan0.pid");
    kill_pidfile("/run/wpa_supplicant_wlan0.pid");

    if (uses_nm()) {
        char *const args[] = { "/usr/bin/nmcli", "device", "disconnect", "wlan0", NULL };
        run_argv_quiet(args);
    } else {
        char *const args[] = { "/sbin/ip", "-4", "addr", "flush", "dev", "wlan0", NULL };
        run_argv_quiet(args);
    }

    app->is_connected = 0;
    app->wlan_associated = 0;
    app->wlan_ip[0] = '\0';
    app->connected_ssid[0] = '\0';
    snprintf(app->status_line, sizeof(app->status_line), "Disconnected wlan0");
    app->dirty = 1;
}

static int set_wifi_radio(struct app_state *app, int enable, int check_gw) {
    if (!enable) {
        app->usb_carrier = read_usb0_carrier();
        if (!app->usb_carrier) {
            snprintf(app->status_line, sizeof(app->status_line),
                     "ERR USB link down - connect USB data cable to 192.168.1.3 first");
            snprintf(app->cmd_status, sizeof(app->cmd_status), "%s", app->status_line);
            app->dirty = 1;
            return -1;
        }
        int alpine_usb = is_alpine_usb_subnet();
        if (alpine_usb && check_gw && run_sh_wait("ping -c 1 -W 1 -I usb0 10.42.0.1 >/dev/null 2>&1") != 0) {
            snprintf(app->status_line, sizeof(app->status_line),
                     "ERR USB carrier up, but router 10.42.0.1 not reachable over usb0");
            snprintf(app->cmd_status, sizeof(app->cmd_status), "%s", app->status_line);
            app->dirty = 1;
            return -1;
        }
        if (is_valid_ipv4(app->wlan_ip)) {
            snprintf(app->lan_ip_saved, sizeof(app->lan_ip_saved), "%s", app->wlan_ip);
            save_last_lan_ip(app->wlan_ip);
        }
        stop_scan(app);
        app->wifi_disabled = 1;
        app->user_disconnected = 1;
        FILE *f = fopen(WIFI_DISABLED_FLAG, "w");
        if (f) { fputs("1\n", f); fclose(f); }
        do_disconnect(app);
        if (uses_nm()) {
            char *const args[] = { "/usr/bin/nmcli", "radio", "wifi", "off", NULL };
            run_argv_quiet(args);
        } else {
            run_sh_wait("/sbin/ip link set wlan0 down 2>/dev/null || true");
        }
        if (alpine_usb) {
            apply_usb_failover(app, 1);
            snprintf(app->status_line, sizeof(app->status_line),
                     "Wi-Fi OFF - serving %s over USB (usb0 -> 10.42.0.1)", app->lan_ip_saved);
            snprintf(app->cmd_status, sizeof(app->cmd_status),
                     "OK Wi-Fi OFF - %s active over USB", app->lan_ip_saved);
        } else {
            app->usb_failover = 0;
            snprintf(app->status_line, sizeof(app->status_line),
                     "Wi-Fi OFF (USB SSH on usb0)");
            snprintf(app->cmd_status, sizeof(app->cmd_status),
                     "OK Wi-Fi OFF");
        }
        app->dirty = 1;
        return 0;
    } else {
        unlink(WIFI_DISABLED_FLAG);
        app->wifi_disabled = 0;
        app->user_disconnected = 0;
        if (uses_nm()) {
            char *const args[] = { "/usr/bin/nmcli", "radio", "wifi", "on", NULL };
            run_argv_quiet(args);
        } else {
            run_sh_wait("/sbin/ip link set wlan0 up 2>/dev/null || true");
        }
        snprintf(app->status_line, sizeof(app->status_line), "Turning Wi-Fi ON...");
        snprintf(app->cmd_status, sizeof(app->cmd_status), "OK Turning Wi-Fi ON...");
        app->dirty = 1;
        return 0;
    }
}

static void parse_iw_scan(struct app_state *app, const char *buf) {
    struct wifi_ap found[128];
    int count = 0;
    struct wifi_ap cur;
    int has_cur = 0;

    memset(&cur, 0, sizeof(cur));
    cur.rssi = -100;

    const char *p = buf;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        if (strncmp(line, "BSS ", 4) == 0) {
            if (has_cur && cur.ssid[0] != '\0' && count < 128) {
                found[count++] = cur;
            }
            memset(&cur, 0, sizeof(cur));
            cur.rssi = -100;
            has_cur = 1;
        } else if (has_cur) {
            const char *t = line;
            while (*t == ' ' || *t == '\t') t++;
            if (strncmp(t, "freq:", 5) == 0) {
                cur.freq = atoi(t + 5);
            } else if (strncmp(t, "signal:", 7) == 0) {
                cur.rssi = (int)atof(t + 7);
            } else if (strncmp(t, "SSID:", 5) == 0) {
                const char *s = t + 5;
                while (*s == ' ') s++;
                snprintf(cur.ssid, sizeof(cur.ssid), "%s", s);
            } else if (strncmp(t, "RSN:", 4) == 0 || strncmp(t, "WPA:", 4) == 0 ||
                       (strncmp(t, "capability:", 11) == 0 && strstr(t, "Privacy") != NULL)) {
                cur.secured = 1;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (has_cur && cur.ssid[0] != '\0' && count < 128) {
        found[count++] = cur;
    }

    /* Deduplicate by SSID keeping strongest RSSI */
    struct wifi_ap dedup[MAX_APS];
    int dcount = 0;
    for (int i = 0; i < count; i++) {
        int dup = -1;
        for (int j = 0; j < dcount; j++) {
            if (strcmp(dedup[j].ssid, found[i].ssid) == 0) {
                dup = j;
                break;
            }
        }
        if (dup >= 0) {
            if (found[i].rssi > dedup[dup].rssi) {
                dedup[dup] = found[i];
            }
        } else if (dcount < MAX_APS) {
            dedup[dcount++] = found[i];
        }
    }

    /* Sort descending by RSSI */
    for (int i = 0; i < dcount; i++) {
        for (int j = i + 1; j < dcount; j++) {
            if (dedup[j].rssi > dedup[i].rssi) {
                struct wifi_ap tmp = dedup[i];
                dedup[i] = dedup[j];
                dedup[j] = tmp;
            }
        }
    }

    app->ap_count = dcount;
    memcpy(app->aps, dedup, (size_t)dcount * sizeof(struct wifi_ap));
    app->ap_page = 0;
    app->selected_ap = -1;
    if (app->selected_ssid[0] != '\0') {
        for (int i = 0; i < app->ap_count; i++) {
            if (strcmp(app->aps[i].ssid, app->selected_ssid) == 0) {
                app->selected_ap = i;
                app->selected_secured = app->aps[i].secured;
                break;
            }
        }
    }
    if (app->ap_count == 0) {
        snprintf(app->status_line, sizeof(app->status_line), "No Wi-Fi networks found (tap Search)");
    } else {
        snprintf(app->status_line, sizeof(app->status_line), "Found %d networks - tap one below", app->ap_count);
    }
}

static void start_scan(struct app_state *app) {
    if (app->wifi_disabled || app->is_connected || app->scan_fd >= 0 || app->conn_fd >= 0) return;
    int pfd[2];
    if (pipe(pfd) < 0) return;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);

        pid_t up_pid = fork();
        if (up_pid == 0) {
            execl("/sbin/ip", "ip", "link", "set", "wlan0", "up", NULL);
            _exit(1);
        }
        if (up_pid > 0) waitpid(up_pid, NULL, 0);

        execl("/usr/sbin/iw", "iw", "dev", "wlan0", "scan", NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        snprintf(app->status_line, sizeof(app->status_line), "Scan fork failed");
        app->dirty = 1;
        return;
    }
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    app->scan_fd = pfd[0];
    app->scan_pid = pid;
    app->scan_len = 0;
    if (!app->scan_buf) {
        app->scan_cap = 65536;
        app->scan_buf = malloc(app->scan_cap);
    }
    snprintf(app->status_line, sizeof(app->status_line), "Scanning Wi-Fi networks...");
    app->dirty = 1;
}

static void write_hex_ssid(FILE *f, const char *ssid) {
    fprintf(f, "\tssid=");
    for (size_t i = 0; ssid[i]; i++) {
        fprintf(f, "%02x", (unsigned char)ssid[i]);
    }
    fprintf(f, "\n");
}

static int compute_wpa_psk_hex(const char *ssid, const char *pass, char *psk_hex, size_t sz) {
    int pfd[2];
    if (pipe(pfd) < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        execl("/sbin/wpa_passphrase", "wpa_passphrase", ssid, pass, NULL);
        _exit(1);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return -1;
    }
    char out[1024] = {0};
    size_t tot = 0;
    while (tot < sizeof(out) - 1) {
        ssize_t n = read(pfd[0], out + tot, sizeof(out) - 1 - tot);
        if (n <= 0) break;
        tot += (size_t)n;
    }
    close(pfd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return -1;

    /* Look for non-comment line "\tpsk=<64hex>" */
    char *line = out;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *t = line;
        while (*t == ' ' || *t == '\t') t++;
        if (strncmp(t, "psk=", 4) == 0) {
            snprintf(psk_hex, sz, "%s", t + 4);
            return strlen(psk_hex) == 64 ? 0 : -1;
        }
        line = nl ? nl + 1 : NULL;
    }
    return -1;
}

#define WIFI_SAVED_CONF "/var/lib/poco/wifi_saved.conf"
#define WIFI_LEGACY_CONF "/var/lib/poco/wifi_last.conf"
#define WIFI_LEGACY_SSID "/var/lib/poco/wifi_last.ssid"
#define MAX_SAVED_WIFI 2

struct saved_wifi {
    char ssid[MAX_SSID];
    char psk[80];
};

static void decode_hex_ssid(const char *hex, char *out, size_t sz) {
    if (!sz) return;
    size_t j = 0;
    for (size_t i = 0; hex[i] && hex[i + 1] && j + 1 < sz; i += 2) {
        unsigned int v = 0;
        if (sscanf(hex + i, "%2x", &v) != 1) break;
        out[j++] = (char)v;
    }
    out[j] = '\0';
}

static int parse_saved_wifi_file(const char *path, struct saved_wifi *list, int max_n) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;

    int count = 0;
    int in_net = 0;
    struct saved_wifi cur;
    memset(&cur, 0, sizeof(cur));

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        char *t = line;
        while (*t == ' ' || *t == '\t') t++;
        if (strncmp(t, "network={", 9) == 0) {
            in_net = 1;
            memset(&cur, 0, sizeof(cur));
        } else if (in_net && t[0] == '}') {
            if (cur.ssid[0] != '\0' && count < max_n) {
                int dup = 0;
                for (int i = 0; i < count; i++) {
                    if (strcmp(list[i].ssid, cur.ssid) == 0) { dup = 1; break; }
                }
                if (!dup) list[count++] = cur;
            }
            in_net = 0;
        } else if (in_net) {
            if (strncmp(t, "# saved_ssid=", 13) == 0) {
                snprintf(cur.ssid, sizeof(cur.ssid), "%s", t + 13);
            } else if (strncmp(t, "ssid=", 5) == 0) {
                const char *val = t + 5;
                if (val[0] == '"') {
                    snprintf(cur.ssid, sizeof(cur.ssid), "%s", val + 1);
                    char *q = strrchr(cur.ssid, '"');
                    if (q) *q = '\0';
                } else if (cur.ssid[0] == '\0') {
                    decode_hex_ssid(val, cur.ssid, sizeof(cur.ssid));
                }
            } else if (strncmp(t, "psk=", 4) == 0) {
                snprintf(cur.psk, sizeof(cur.psk), "%s", t + 4);
            }
        }
    }
    fclose(f);
    return count;
}

static int load_saved_wifi(struct saved_wifi *list, int max_n) {
    int n = parse_saved_wifi_file(WIFI_SAVED_CONF, list, max_n);
    if (n > 0) return n;
    return parse_saved_wifi_file(WIFI_LEGACY_CONF, list, max_n);
}

static int write_wpa_conf_list(const char *path, const struct saved_wifi *list, int count, int persist_flash) {
    char tmp[160];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return -1; }

    fprintf(f, "ctrl_interface=/run/wpa_supplicant\nupdate_config=0\n");
    for (int i = 0; i < count; i++) {
        int prio = (count - i) * 10;
        fprintf(f, "network={\n\t# saved_ssid=%s\n", list[i].ssid);
        write_hex_ssid(f, list[i].ssid);
        if (list[i].psk[0] != '\0') {
            fprintf(f, "\tpsk=%s\n", list[i].psk);
        } else {
            fprintf(f, "\tkey_mgmt=NONE\n");
        }
        fprintf(f, "\tscan_ssid=1\n\tpriority=%d\n}\n", prio);
    }
    fflush(f);
    if (persist_flash) fsync(fileno(f));
    fclose(f);

    if (rename(tmp, path) < 0) {
        unlink(tmp);
        return -1;
    }
    if (persist_flash) sync();
    return 0;
}

static void save_wifi_profile(const char *ssid, const char *psk_hex) {
    if (!ssid || ssid[0] == '\0') return;
    struct saved_wifi existing[MAX_SAVED_WIFI];
    int n = load_saved_wifi(existing, MAX_SAVED_WIFI);
    const char *new_psk = psk_hex ? psk_hex : "";

    /* Skip flash write if top saved profile and file already match */
    if (n >= 1 && access(WIFI_SAVED_CONF, F_OK) == 0 &&
        strcmp(existing[0].ssid, ssid) == 0 &&
        strcmp(existing[0].psk, new_psk) == 0) {
        return;
    }

    struct saved_wifi out[MAX_SAVED_WIFI];
    int out_n = 0;
    snprintf(out[0].ssid, sizeof(out[0].ssid), "%s", ssid);
    snprintf(out[0].psk, sizeof(out[0].psk), "%s", new_psk);
    out_n = 1;

    for (int i = 0; i < n && out_n < MAX_SAVED_WIFI; i++) {
        if (strcmp(existing[i].ssid, ssid) != 0) {
            out[out_n++] = existing[i];
        }
    }

    if (write_wpa_conf_list(WIFI_SAVED_CONF, out, out_n, 1) == 0) {
        unlink(WIFI_LEGACY_CONF);
        unlink(WIFI_LEGACY_SSID);
    }
}

static void run_nm_connect(int out_fd, int save_last, const char *ssid_copy,
                           const char *psk_secret, const char *psk_hex) {
    /* Ensure any legacy standalone wpa_supplicant isn't fighting NetworkManager */
    kill_pidfile("/run/udhcpc_wlan0.pid");
    kill_pidfile("/run/wpa_supplicant_wlan0.pid");

    char *const radio_on[] = { "/usr/bin/nmcli", "radio", "wifi", "on", NULL };
    run_argv_quiet(radio_on);

    int ok = -1;
    if (ssid_copy && ssid_copy[0] != '\0') {
        struct saved_wifi prev[MAX_SAVED_WIFI];
        int pn = load_saved_wifi(prev, MAX_SAVED_WIFI);

        if (psk_secret && psk_secret[0] != '\0') {
            char *const del_args[] = { "/usr/bin/nmcli", "con", "delete", (char *)ssid_copy, NULL };
            run_argv_quiet(del_args);
            char *const add_args[] = {
                "/usr/bin/nmcli", "con", "add", "type", "wifi", "ifname", "wlan0",
                "con-name", (char *)ssid_copy, "ssid", (char *)ssid_copy,
                "wifi-sec.key-mgmt", "wpa-psk", "wifi-sec.psk", (char *)psk_secret,
                "connection.autoconnect", "yes", "connection.autoconnect-priority", "20", NULL
            };
            run_argv_quiet(add_args);
            char *const up_args[] = { "/usr/bin/nmcli", "con", "up", (char *)ssid_copy, NULL };
            ok = run_argv_quiet(up_args);
        } else {
            /* Saved profile or open network */
            char *const up_args[] = { "/usr/bin/nmcli", "con", "up", (char *)ssid_copy, NULL };
            ok = run_argv_quiet(up_args);
            if (ok != 0) {
                char *const add_args[] = {
                    "/usr/bin/nmcli", "con", "add", "type", "wifi", "ifname", "wlan0",
                    "con-name", (char *)ssid_copy, "ssid", (char *)ssid_copy,
                    "connection.autoconnect", "yes", "connection.autoconnect-priority", "20", NULL
                };
                run_argv_quiet(add_args);
                ok = run_argv_quiet(up_args);
            }
        }
        if (ok == 0) {
            char *const mod_cur[] = {
                "/usr/bin/nmcli", "con", "modify", (char *)ssid_copy,
                "connection.autoconnect", "yes", "connection.autoconnect-priority", "20", NULL
            };
            run_argv_quiet(mod_cur);
            /* Demote previous top saved SSID to priority 10 so last 2 auto-connect in order */
            for (int i = 0; i < pn; i++) {
                if (strcmp(prev[i].ssid, ssid_copy) != 0) {
                    char *const mod_prev[] = {
                        "/usr/bin/nmcli", "con", "modify", prev[i].ssid,
                        "connection.autoconnect", "yes", "connection.autoconnect-priority", "10", NULL
                    };
                    run_argv_quiet(mod_prev);
                    break;
                }
            }
        }
    } else {
        char *const rescan[] = { "/usr/bin/nmcli", "dev", "wifi", "rescan", NULL };
        run_argv_quiet(rescan);
        usleep(1500000);
        char *const conn_args[] = { "/usr/bin/nmcli", "device", "connect", "wlan0", NULL };
        ok = run_argv_quiet(conn_args);
    }

    char ip[32] = {0}, actual_ssid[MAX_SSID] = {0};
    for (int i = 0; i < 20; i++) {
        read_iface_ipv4("wlan0", ip, sizeof(ip));
        if (ip[0] != '\0') break;
        usleep(500000);
    }
    read_connected_ssid_once(actual_ssid, sizeof(actual_ssid));
    if (ip[0] != '\0' && actual_ssid[0] != '\0') {
        if (save_last) {
            save_wifi_profile(actual_ssid, psk_hex);
        }
        dprintf(out_fd, "OK %s\t%s\n", ip, actual_ssid);
    } else if (ok != 0) {
        dprintf(out_fd, "ERR Connect failed (NetworkManager)\n");
    } else {
        dprintf(out_fd, "ERR Connected (no DHCP IP)\n");
    }
    close(out_fd);
    _exit(0);
}

static void run_wpa_and_dhcp(int out_fd, int wait_wlan0, int save_last,
                             const char *ssid_copy, const char *psk_hex) {
    int devnull = open("/dev/null", O_RDWR);

    if (wait_wlan0) {
        for (int i = 0; i < 50; i++) {
            if (access("/sys/class/net/wlan0", F_OK) == 0) break;
            usleep(500000);
        }
        if (access("/sys/class/net/wlan0", F_OK) != 0) {
            dprintf(out_fd, "ERR wlan0 interface timeout\n");
            if (devnull >= 0) close(devnull);
            close(out_fd);
            _exit(1);
        }
    }

    kill_pidfile("/run/udhcpc_wlan0.pid");
    kill_pidfile("/run/wpa_supplicant_wlan0.pid");

    pid_t up_pid = fork();
    if (up_pid == 0) {
        close(out_fd);
        if (devnull >= 0) { dup2(devnull, STDOUT_FILENO); dup2(devnull, STDERR_FILENO); if (devnull > 2) close(devnull); }
        execl("/sbin/ip", "ip", "link", "set", "wlan0", "up", NULL);
        _exit(1);
    }
    if (up_pid > 0) waitpid(up_pid, NULL, 0);

    pid_t fl_pid = fork();
    if (fl_pid == 0) {
        close(out_fd);
        if (devnull >= 0) { dup2(devnull, STDOUT_FILENO); dup2(devnull, STDERR_FILENO); if (devnull > 2) close(devnull); }
        execl("/sbin/ip", "ip", "-4", "addr", "flush", "dev", "wlan0", NULL);
        _exit(1);
    }
    if (fl_pid > 0) waitpid(fl_pid, NULL, 0);

    pid_t wpa_pid = fork();
    if (wpa_pid == 0) {
        close(out_fd);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl("/sbin/wpa_supplicant", "wpa_supplicant", "-B", "-i", "wlan0",
              "-c", "/run/wpa_supplicant_wlan0.conf", "-P", "/run/wpa_supplicant_wlan0.pid", NULL);
        _exit(1);
    }
    int wst = 0;
    if (wpa_pid > 0) waitpid(wpa_pid, &wst, 0);
    if (!WIFEXITED(wst) || WEXITSTATUS(wst) != 0) {
        dprintf(out_fd, "ERR wpa_supplicant failed to start\n");
        if (devnull >= 0) close(devnull);
        close(out_fd);
        _exit(1);
    }

    int assoc = 0;
    char actual_ssid[MAX_SSID] = {0};
    for (int i = 0; i < 40; i++) {
        usleep(500000);
        int sp[2];
        if (pipe(sp) == 0) {
            pid_t cp = fork();
            if (cp == 0) {
                close(out_fd);
                close(sp[0]);
                dup2(sp[1], STDOUT_FILENO);
                if (devnull >= 0) { dup2(devnull, STDERR_FILENO); if (devnull > 2) close(devnull); }
                close(sp[1]);
                execl("/sbin/wpa_cli", "wpa_cli", "-i", "wlan0", "status", NULL);
                _exit(1);
            }
            close(sp[1]);
            char stbuf[512] = {0};
            size_t slen = 0;
            while (slen < sizeof(stbuf) - 1) {
                ssize_t r = read(sp[0], stbuf + slen, sizeof(stbuf) - 1 - slen);
                if (r <= 0) break;
                slen += (size_t)r;
            }
            close(sp[0]);
            waitpid(cp, NULL, 0);
            if (strstr(stbuf, "wpa_state=COMPLETED") != NULL) {
                char *sl = strstr(stbuf, "\nssid=");
                if (!sl && strncmp(stbuf, "ssid=", 5) == 0) sl = stbuf;
                else if (sl) sl++;
                if (sl) {
                    const char *v = sl + 5;
                    const char *e = strchr(v, '\n');
                    size_t l = e ? (size_t)(e - v) : strlen(v);
                    if (l >= sizeof(actual_ssid)) l = sizeof(actual_ssid) - 1;
                    memcpy(actual_ssid, v, l);
                    actual_ssid[l] = '\0';
                }
                assoc = 1;
                break;
            }
        }
    }

    if (!assoc) {
        kill_pidfile("/run/wpa_supplicant_wlan0.pid");
        dprintf(out_fd, "ERR Association failed (check Wi-Fi/password)\n");
        if (devnull >= 0) close(devnull);
        close(out_fd);
        _exit(1);
    }

    pid_t dh_pid = fork();
    if (dh_pid == 0) {
        close(out_fd);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl("/sbin/udhcpc", "udhcpc", "-i", "wlan0",
              "-p", "/run/udhcpc_wlan0.pid", "-t", "8", "-T", "2", "-n", "-q", NULL);
        _exit(1);
    }
    if (dh_pid > 0) waitpid(dh_pid, NULL, 0);

    /* Keep Wi-Fi responsive 24x7 instead of sleeping between DTIM beacons */
    pid_t ps_pid = fork();
    if (ps_pid == 0) {
        close(out_fd);
        if (devnull >= 0) { dup2(devnull, STDOUT_FILENO); dup2(devnull, STDERR_FILENO); if (devnull > 2) close(devnull); }
        execl("/usr/sbin/iw", "iw", "dev", "wlan0", "set", "power_save", "off", NULL);
        _exit(0);
    }
    if (ps_pid > 0) waitpid(ps_pid, NULL, 0);

    char ip[32] = {0};
    read_iface_ipv4("wlan0", ip, sizeof(ip));
    if (ip[0] != '\0') {
        const char *fin_ssid = actual_ssid[0] ? actual_ssid : (ssid_copy ? ssid_copy : "");
        if (save_last && fin_ssid[0] != '\0') {
            save_wifi_profile(fin_ssid, psk_hex);
        }
        dprintf(out_fd, "OK %s\t%s\n", ip, fin_ssid);
    } else {
        dprintf(out_fd, "ERR Connected (no DHCP IP)\n");
    }
    if (devnull >= 0) close(devnull);
    close(out_fd);
    _exit(0);
}

static void start_connect(struct app_state *app) {
    if (app->conn_fd >= 0) return;
    if (app->selected_ssid[0] == '\0') {
        snprintf(app->status_line, sizeof(app->status_line), "Select a Wi-Fi network first");
        app->dirty = 1;
        return;
    }

    char saved_psk[80] = {0};
    int have_saved_psk = 0;
    if (app->pass_len == 0) {
        struct saved_wifi saved[MAX_SAVED_WIFI];
        int sn = load_saved_wifi(saved, MAX_SAVED_WIFI);
        for (int i = 0; i < sn; i++) {
            if (strcmp(saved[i].ssid, app->selected_ssid) == 0 && saved[i].psk[0] != '\0') {
                snprintf(saved_psk, sizeof(saved_psk), "%s", saved[i].psk);
                have_saved_psk = 1;
                break;
            }
        }
    }

    if (app->selected_secured && !have_saved_psk && (app->pass_len < 8 || app->pass_len > 63)) {
        snprintf(app->status_line, sizeof(app->status_line), "Password must be 8..63 characters");
        app->dirty = 1;
        return;
    }
    app->wifi_disabled = 0;
    unlink(WIFI_DISABLED_FLAG);
    app->user_disconnected = 0;
    stop_scan(app);

    int pfd[2];
    if (pipe(pfd) < 0) return;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    char ssid_copy[MAX_SSID];
    char pass_copy[MAX_PASS];
    int secured_copy = app->selected_secured;
    snprintf(ssid_copy, sizeof(ssid_copy), "%s", app->selected_ssid);
    snprintf(pass_copy, sizeof(pass_copy), "%s", app->password);
    snprintf(app->connecting_ssid, sizeof(app->connecting_ssid), "%s", app->selected_ssid);

    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        if (app->web_listen_fd >= 0) close(app->web_listen_fd);
        if (app->web_alt_fd >= 0) close(app->web_alt_fd);

        char psk_hex[80] = {0};
        if (have_saved_psk) {
            snprintf(psk_hex, sizeof(psk_hex), "%s", saved_psk);
        } else if (secured_copy || pass_copy[0] != '\0') {
            if (compute_wpa_psk_hex(ssid_copy, pass_copy, psk_hex, sizeof(psk_hex)) < 0) {
                dprintf(pfd[1], "ERR Invalid passphrase\n");
                close(pfd[1]);
                _exit(1);
            }
        }

        if (uses_nm()) {
            const char *secret = pass_copy[0] ? pass_copy : (have_saved_psk ? saved_psk : "");
            run_nm_connect(pfd[1], 1, ssid_copy, secret, psk_hex);
        }

        struct saved_wifi single;
        memset(&single, 0, sizeof(single));
        snprintf(single.ssid, sizeof(single.ssid), "%s", ssid_copy);
        snprintf(single.psk, sizeof(single.psk), "%s", psk_hex);
        if (write_wpa_conf_list("/run/wpa_supplicant_wlan0.conf", &single, 1, 0) < 0) {
            dprintf(pfd[1], "ERR Failed writing config\n");
            close(pfd[1]);
            _exit(1);
        }

        run_wpa_and_dhcp(pfd[1], 0, 1, ssid_copy, psk_hex);
    }

    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        snprintf(app->status_line, sizeof(app->status_line), "Connect fork failed");
        app->dirty = 1;
        return;
    }
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    app->conn_fd = pfd[0];
    app->conn_pid = pid;
    app->conn_len = 0;
    snprintf(app->status_line, sizeof(app->status_line), "Connecting to %s...", app->selected_ssid);
    app->dirty = 1;
}

static void start_autoconnect(struct app_state *app) {
    if (app->is_connected || app->conn_fd >= 0) return;
    if (app->wifi_disabled) {
        unlink(WIFI_DISABLED_FLAG);
        app->wifi_disabled = 0;
    }

    struct saved_wifi saved[MAX_SAVED_WIFI];
    int sn = load_saved_wifi(saved, MAX_SAVED_WIFI);
    int nm = uses_nm();
    if (!nm && sn <= 0) return;

    /* Silently ensure legacy wifi_last.conf is migrated once */
    if (sn > 0 && access(WIFI_SAVED_CONF, F_OK) != 0) {
        if (write_wpa_conf_list(WIFI_SAVED_CONF, saved, sn, 1) == 0) {
            unlink(WIFI_LEGACY_CONF);
            unlink(WIFI_LEGACY_SSID);
        }
    }

    if (sn > 0) {
        snprintf(app->connecting_ssid, sizeof(app->connecting_ssid), "%s", saved[0].ssid);
        if (app->selected_ssid[0] == '\0') {
            snprintf(app->selected_ssid, sizeof(app->selected_ssid), "%s", saved[0].ssid);
        }
    }

    int pfd[2];
    if (pipe(pfd) < 0) return;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        if (app->web_listen_fd >= 0) close(app->web_listen_fd);
        if (app->web_alt_fd >= 0) close(app->web_alt_fd);
        if (nm) {
            run_nm_connect(pfd[1], 0, "", "", "");
        }
        if (write_wpa_conf_list("/run/wpa_supplicant_wlan0.conf", saved, sn, 0) < 0) {
            dprintf(pfd[1], "ERR Failed writing Wi-Fi config\n");
            close(pfd[1]);
            _exit(1);
        }
        run_wpa_and_dhcp(pfd[1], 1, 0, saved[0].ssid, saved[0].psk);
    }

    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return;
    }
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    app->conn_fd = pfd[0];
    app->conn_pid = pid;
    app->conn_len = 0;
    if (sn >= 2) {
        snprintf(app->status_line, sizeof(app->status_line), "Auto-connecting (%.40s / %.40s)...",
                 saved[0].ssid, saved[1].ssid);
    } else {
        snprintf(app->status_line, sizeof(app->status_line), "Auto-connecting to %.80s...", saved[0].ssid);
    }
    app->dirty = 1;
}

/* ---------------- UI Layout & Rendering ---------------- */

#define COL_BG         0xFF0B111E
#define COL_CARD       0xFF151F32
#define COL_CARD_ALT   0xFF1C2942
#define COL_CARD_SEL   0xFF1D3557
#define COL_BORDER     0xFF2B3A55
#define COL_ACCENT     0xFF38BDF8
#define COL_BTN_BLUE   0xFF2563EB
#define COL_BTN_GREEN  0xFF16A34A
#define COL_BTN_RED    0xFFDC2626
#define COL_BTN_GRAY   0xFF334155
#define COL_KEY        0xFF24324B
#define COL_KEY_SPEC   0xFF334155
#define COL_KEY_PRESS  0xFF3B82F6
#define COL_TEXT       0xFFF1F5F9
#define COL_MUTED      0xFF94A3B8
#define COL_GREEN      0xFF4ADE80
#define COL_AMBER      0xFFFBBF24

#define LIST_ROWS 6

/* Navigation tabs (shared top bar) */
static const struct ui_rect RC_TABS[5] = {
    { 36, 128, 195, 74 }, { 239, 128, 195, 74 },
    { 442, 128, 195, 74 }, { 645, 128, 195, 74 }, { 848, 128, 196, 74 }
};
static const struct ui_rect RC_POWER_ANDROID = { 60, 380, 960, 120 };
static const struct ui_rect RC_POWER_REBOOT = { 60, 540, 960, 120 };
static const struct ui_rect RC_POWER_FASTBOOT = { 60, 700, 960, 120 };
static const struct ui_rect RC_POWER_OFF = { 60, 860, 960, 120 };
static const struct ui_rect RC_POWER_CONFIRM = { 60, 840, 450, 110 };
static const struct ui_rect RC_POWER_CANCEL = { 570, 840, 450, 110 };

/* Page 1: Wi-Fi Overview */
static const struct ui_rect RC_BTN_SEARCH  = { 36,  434, 240, 110 };
static const struct ui_rect RC_BTN_CONNECT = { 292, 434, 240, 110 };
static const struct ui_rect RC_BTN_THIRD   = { 548, 434, 240, 110 };
static const struct ui_rect RC_BTN_SCROFF  = { 804, 434, 240, 110 };

static const struct ui_rect RC_PAGE_PREV   = { 760, 570, 130, 54 };
static const struct ui_rect RC_PAGE_NEXT   = { 904, 570, 130, 54 };

static const struct ui_rect RC_PASS_SHOW   = { 718, 1330, 152, 90 };
static const struct ui_rect RC_PASS_CLEAR  = { 884, 1330, 150, 90 };

/* Page 2: Battery & System Stats */
static const struct ui_rect RC_P2_REFRESH  = { 36,  2084, 322, 112 };
static const struct ui_rect RC_P2_NTP      = { 378, 2084, 322, 112 };
static const struct ui_rect RC_P2_OFF      = { 720, 2084, 324, 112 };

/* Page 3: Docker Containers */
static const struct ui_rect RC_P3_REFRESH  = { 36,  434, 240, 110 };
static const struct ui_rect RC_P3_START    = { 292, 434, 240, 110 };
static const struct ui_rect RC_P3_STOP     = { 548, 434, 240, 110 };
static const struct ui_rect RC_P3_RESTART  = { 804, 434, 240, 110 };

/* Page 4: Containers Overview */
static const struct ui_rect RC_P4_REFRESH  = { 36,  224, 240, 96 };
static const struct ui_rect RC_P4_START    = { 292, 224, 240, 96 };
static const struct ui_rect RC_P4_STOP     = { 548, 224, 240, 96 };
static const struct ui_rect RC_P4_RESTART  = { 804, 224, 240, 96 };

static const struct ui_rect RC_P4_PREV     = { 36,  2118, 240, 88 };
static const struct ui_rect RC_P4_NEXT     = { 804, 2118, 240, 88 };

static struct ui_rect ctr_card_rect(int slot) {
    return (struct ui_rect){ 36, 338 + slot * 442, 1008, 424 };
}

struct key_def {
    struct ui_rect rc;
    const char *label;
    char ch;       /* non-zero => append char */
    int action;    /* 0=char, 1=shift, 2=bksp, 3=layer_num, 4=layer_abc, 5=layer_sym2, 6=go */
    int special;
};

#define K_MAX 40

static int build_keyboard(enum kbd_layer layer, struct key_def *keys) {
    int n = 0;
    const char *r1_chars = NULL;
    const char *r2_chars = NULL;
    const char *r3_chars = NULL;

    if (layer == KBD_LOWER) {
        r1_chars = "qwertyuiop";
        r2_chars = "asdfghjkl";
        r3_chars = "zxcvbnm";
    } else if (layer == KBD_UPPER) {
        r1_chars = "QWERTYUIOP";
        r2_chars = "ASDFGHJKL";
        r3_chars = "ZXCVBNM";
    } else if (layer == KBD_SYM1) {
        r1_chars = "1234567890";
        r2_chars = "@#$_&-+()";
        r3_chars = "*\"':;!?";
    } else {
        r1_chars = "~`|\\^{}[]=";
        r2_chars = "%<>!?,./;";
        r3_chars = "*_-+@#$";
    }

    int y1 = 1492;
    int y2 = 1662;
    int y3 = 1832;
    int y4 = 2002;
    int kh = 148;

    /* Row 1: 10 keys across 1048px (x=16..1064) */
    for (int i = 0; i < 10 && r1_chars[i]; i++) {
        int kx = 18 + i * 105;
        keys[n].rc = (struct ui_rect){ kx, y1, 96, kh };
        static char lbl1[10][2];
        lbl1[i][0] = r1_chars[i]; lbl1[i][1] = '\0';
        keys[n].label = lbl1[i];
        keys[n].ch = r1_chars[i];
        keys[n].action = 0;
        keys[n].special = 0;
        n++;
    }

    /* Row 2: 9 keys centered */
    int r2_len = (int)strlen(r2_chars);
    int r2_start = (1080 - (r2_len * 105 - 9)) / 2;
    for (int i = 0; i < r2_len; i++) {
        int kx = r2_start + i * 105;
        keys[n].rc = (struct ui_rect){ kx, y2, 96, kh };
        static char lbl2[10][2];
        lbl2[i][0] = r2_chars[i]; lbl2[i][1] = '\0';
        keys[n].label = lbl2[i];
        keys[n].ch = r2_chars[i];
        keys[n].action = 0;
        keys[n].special = 0;
        n++;
    }

    /* Row 3: Left modifier + 7 keys + Backspace */
    keys[n].rc = (struct ui_rect){ 18, y3, 146, kh };
    if (layer == KBD_LOWER) {
        keys[n].label = "SHIFT"; keys[n].action = 1;
    } else if (layer == KBD_UPPER) {
        keys[n].label = "abc";   keys[n].action = 1;
    } else if (layer == KBD_SYM1) {
        keys[n].label = "#+=";   keys[n].action = 5;
    } else {
        keys[n].label = "123";   keys[n].action = 3;
    }
    keys[n].ch = 0; keys[n].special = 1;
    n++;

    for (int i = 0; i < 7 && r3_chars[i]; i++) {
        int kx = 174 + i * 105;
        keys[n].rc = (struct ui_rect){ kx, y3, 96, kh };
        static char lbl3[8][2];
        lbl3[i][0] = r3_chars[i]; lbl3[i][1] = '\0';
        keys[n].label = lbl3[i];
        keys[n].ch = r3_chars[i];
        keys[n].action = 0;
        keys[n].special = 0;
        n++;
    }

    keys[n++] = (struct key_def){ { 912, y3, 150, kh }, "DEL", 0, 2, 1 };

    /* Row 4: [123/abc] [/] [SPACE] [.] [GO] */
    if (layer == KBD_LOWER || layer == KBD_UPPER) {
        keys[n++] = (struct key_def){ { 18,  y4, 174, kh }, "123",   0, 3, 1 };
    } else {
        keys[n++] = (struct key_def){ { 18,  y4, 174, kh }, "abc",   0, 4, 1 };
    }
    keys[n++] = (struct key_def){ { 202, y4, 100, kh }, "-",     '-', 0, 0 };
    keys[n++] = (struct key_def){ { 312, y4, 434, kh }, "SPACE", ' ', 0, 0 };
    keys[n++] = (struct key_def){ { 756, y4, 100, kh }, ".",     '.', 0, 0 };
    keys[n++] = (struct key_def){ { 866, y4, 196, kh }, "GO",    0,   6, 1 };

    return n;
}

static struct ui_rect row_rect(int idx) {
    return (struct ui_rect){ 48, 638 + idx * 102, 984, 90 };
}

static struct ui_rect ctr_row_rect(int idx) {
    return (struct ui_rect){ 48, 638 + idx * 160, 984, 146 };
}

static void render_page_overview(struct app_state *app) {
    struct drm_state *st = &app->drm;

    /* Status Card */
    fill_round_rect(st, 36, 224, 1008, 188, 20, COL_CARD);
    stroke_round_rect(st, 36, 224, 1008, 188, 20, 2, COL_BORDER);

    char l1[128];
    const char *lan_ip = effective_lan_ip(app);
    if (app->is_connected) {
        snprintf(l1, sizeof(l1), "SSID: %s  (%s)",
                 app->connected_ssid[0] ? app->connected_ssid : "wlan0",
                 app->wlan_ip[0] ? app->wlan_ip : "-");
    } else if (app->wifi_disabled && app->usb_failover) {
        snprintf(l1, sizeof(l1), "Wi-Fi OFF  |  USB LAN (%s via usb0)", lan_ip);
    } else if (app->wifi_disabled) {
        snprintf(l1, sizeof(l1), "Wi-Fi OFF  |  usb0: %s",
                 app->usb_carrier ? "LINK UP" : "NO CARRIER");
    } else {
        snprintf(l1, sizeof(l1), "%s", app->status_line);
    }
    draw_text_clipped(st, 62, 252, l1, 3,
                      (app->is_connected || app->usb_failover) ? COL_GREEN : COL_TEXT, 956);

    char l2[128], usb_ip[32];
    usb0_ip_or_default(usb_ip, sizeof(usb_ip));
    snprintf(l2, sizeof(l2), "wlan0: %s  |  usb0: %s (%s)",
             app->wlan_ip[0] ? app->wlan_ip : (app->wifi_disabled ? "OFF" : "no IP"),
             usb_ip,
             app->usb_carrier ? "UP" : "NO LINK");
    draw_text_clipped(st, 62, 304, l2, 3, COL_MUTED, 956);

    char l3[128];
    snprintf(l3, sizeof(l3), "%s",
             (app->is_connected || app->usb_failover) ? app->status_line
                                                      : "Tap Search, pick SSID, type password & Connect");
    draw_text_clipped(st, 62, 354, l3, 3, COL_ACCENT, 956);

    /* Action Buttons Row */
    int busy = (app->scan_fd >= 0 || app->conn_fd >= 0);
    int can_search = (!busy && !app->is_connected && !app->wifi_disabled);
    fill_round_rect(st, RC_BTN_SEARCH.x, RC_BTN_SEARCH.y, RC_BTN_SEARCH.w, RC_BTN_SEARCH.h, 18,
                    (app->scan_fd >= 0) ? COL_KEY_PRESS : (can_search ? COL_BTN_BLUE : COL_BTN_GRAY));
    draw_text_centered(st, RC_BTN_SEARCH.x, RC_BTN_SEARCH.y, RC_BTN_SEARCH.w, RC_BTN_SEARCH.h,
                       (app->scan_fd >= 0) ? "Scan..." : "Search", 3,
                       ((app->is_connected || app->wifi_disabled) && app->scan_fd < 0) ? COL_MUTED : COL_TEXT);

    int can_conn = (!busy && !app->wifi_disabled && app->selected_ssid[0] != '\0');
    fill_round_rect(st, RC_BTN_CONNECT.x, RC_BTN_CONNECT.y, RC_BTN_CONNECT.w, RC_BTN_CONNECT.h, 18,
                    (app->conn_fd >= 0) ? COL_KEY_PRESS : (can_conn ? COL_BTN_GREEN : COL_BTN_GRAY));
    draw_text_centered(st, RC_BTN_CONNECT.x, RC_BTN_CONNECT.y, RC_BTN_CONNECT.w, RC_BTN_CONNECT.h,
                       (app->conn_fd >= 0) ? "Wait..." : "Connect", 3, COL_TEXT);

    const char *third_lbl = (app->is_connected || app->conn_fd >= 0) ? "Disconn" :
                            (app->wifi_disabled ? "Wi-Fi On" : "Wi-Fi Off");
    uint32_t third_col = (app->is_connected || app->conn_fd >= 0) ? COL_BTN_RED :
                         (app->wifi_disabled ? COL_BTN_GREEN : 0xFFB45309);
    fill_round_rect(st, RC_BTN_THIRD.x, RC_BTN_THIRD.y, RC_BTN_THIRD.w, RC_BTN_THIRD.h, 18, third_col);
    draw_text_centered(st, RC_BTN_THIRD.x, RC_BTN_THIRD.y, RC_BTN_THIRD.w, RC_BTN_THIRD.h, third_lbl, 3, COL_TEXT);

    fill_round_rect(st, RC_BTN_SCROFF.x, RC_BTN_SCROFF.y, RC_BTN_SCROFF.w, RC_BTN_SCROFF.h, 18, COL_KEY_SPEC);
    draw_text_centered(st, RC_BTN_SCROFF.x, RC_BTN_SCROFF.y, RC_BTN_SCROFF.w, RC_BTN_SCROFF.h, "Scr Off", 3, COL_TEXT);

    /* Wi-Fi Networks List Container */
    fill_round_rect(st, 36, 562, 1008, 710, 20, COL_CARD);
    stroke_round_rect(st, 36, 562, 1008, 710, 20, 2, COL_BORDER);

    int total_pages = (app->ap_count + LIST_ROWS - 1) / LIST_ROWS;
    if (total_pages < 1) total_pages = 1;
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "Networks (%d)  Page %d/%d", app->ap_count, app->ap_page + 1, total_pages);
    draw_text_clipped(st, 60, 582, hdr, 3, COL_MUTED, 660);

    fill_round_rect(st, RC_PAGE_PREV.x, RC_PAGE_PREV.y, RC_PAGE_PREV.w, RC_PAGE_PREV.h, 12,
                    app->ap_page > 0 ? COL_KEY_SPEC : COL_CARD_ALT);
    draw_text_centered(st, RC_PAGE_PREV.x, RC_PAGE_PREV.y, RC_PAGE_PREV.w, RC_PAGE_PREV.h, "< Prev", 3, COL_TEXT);

    fill_round_rect(st, RC_PAGE_NEXT.x, RC_PAGE_NEXT.y, RC_PAGE_NEXT.w, RC_PAGE_NEXT.h, 12,
                    (app->ap_page + 1 < total_pages) ? COL_KEY_SPEC : COL_CARD_ALT);
    draw_text_centered(st, RC_PAGE_NEXT.x, RC_PAGE_NEXT.y, RC_PAGE_NEXT.w, RC_PAGE_NEXT.h, "Next >", 3, COL_TEXT);

    if (app->ap_count == 0) {
        draw_text_centered(st, 48, 820, 984, 100, "Tap Search to scan nearby Wi-Fi", 4, COL_MUTED);
    } else {
        int start = app->ap_page * LIST_ROWS;
        for (int r = 0; r < LIST_ROWS; r++) {
            int idx = start + r;
            if (idx >= app->ap_count) break;
            struct ui_rect rr = row_rect(r);
            int sel = (idx == app->selected_ap) ||
                      (app->selected_ssid[0] && strcmp(app->aps[idx].ssid, app->selected_ssid) == 0);
            fill_round_rect(st, rr.x, rr.y, rr.w, rr.h, 14, sel ? COL_CARD_SEL : COL_CARD_ALT);
            if (sel) {
                stroke_round_rect(st, rr.x, rr.y, rr.w, rr.h, 14, 3, COL_ACCENT);
            }
            draw_text_clipped(st, rr.x + 22, rr.y + 30, app->aps[idx].ssid, 4, COL_TEXT, 610);

            char meta[48];
            const char *band = (app->aps[idx].freq >= 5000) ? "5G" : "2.4G";
            const char *sec = app->aps[idx].secured ? "WPA" : "OPEN";
            snprintf(meta, sizeof(meta), "%s %s %ddBm", band, sec, app->aps[idx].rssi);
            uint32_t mcol = app->aps[idx].rssi > -60 ? COL_GREEN :
                            (app->aps[idx].rssi > -78 ? COL_AMBER : COL_MUTED);
            draw_text_clipped(st, rr.x + 650, rr.y + 34, meta, 3, mcol, 320);
        }
    }

    /* Password & Selected SSID Card */
    fill_round_rect(st, 36, 1286, 1008, 172, 20, COL_CARD);
    stroke_round_rect(st, 36, 1286, 1008, 172, 20, 2, COL_BORDER);

    char sel_lbl[96];
    if (app->selected_ssid[0]) {
        snprintf(sel_lbl, sizeof(sel_lbl), "Target SSID: %s (%s)",
                 app->selected_ssid, app->selected_secured ? "WPA/PSK" : "Open");
    } else {
        snprintf(sel_lbl, sizeof(sel_lbl), "Target SSID: (none selected)");
    }
    draw_text_clipped(st, 58, 1298, sel_lbl, 3, COL_ACCENT, 950);

    fill_round_rect(st, 54, 1330, 648, 90, 14, COL_BG);
    stroke_round_rect(st, 54, 1330, 648, 90, 14, 2, COL_BORDER);

    char masked[MAX_PASS + 2];
    if (app->pass_len == 0) {
        draw_text_clipped(st, 74, 1362, "Enter Wi-Fi password...", 3, COL_MUTED, 608);
    } else if (app->show_password) {
        draw_text_clipped(st, 74, 1358, app->password, 4, COL_TEXT, 608);
    } else {
        int m = app->pass_len < MAX_PASS ? app->pass_len : MAX_PASS;
        for (int i = 0; i < m; i++) masked[i] = '*';
        masked[m] = '\0';
        draw_text_clipped(st, 74, 1358, masked, 4, COL_TEXT, 608);
    }

    fill_round_rect(st, RC_PASS_SHOW.x, RC_PASS_SHOW.y, RC_PASS_SHOW.w, RC_PASS_SHOW.h, 14, COL_KEY_SPEC);
    draw_text_centered(st, RC_PASS_SHOW.x, RC_PASS_SHOW.y, RC_PASS_SHOW.w, RC_PASS_SHOW.h,
                       app->show_password ? "Hide" : "Show", 3, COL_TEXT);

    fill_round_rect(st, RC_PASS_CLEAR.x, RC_PASS_CLEAR.y, RC_PASS_CLEAR.w, RC_PASS_CLEAR.h, 14, COL_KEY_SPEC);
    draw_text_centered(st, RC_PASS_CLEAR.x, RC_PASS_CLEAR.y, RC_PASS_CLEAR.w, RC_PASS_CLEAR.h, "Clear", 3, COL_TEXT);

    /* Touch Keyboard */
    fill_rect(st, 0, 1474, (int)st->width, (int)st->height - 1474, 0xFF0E1626);
    struct key_def keys[K_MAX];
    int nk = build_keyboard(app->layer, keys);
    for (int i = 0; i < nk; i++) {
        int pressed = app->touch_down && hit_rect(&keys[i].rc, app->tap_x, app->tap_y);
        uint32_t kcol = pressed ? COL_KEY_PRESS :
                        (keys[i].action == 6 ? COL_BTN_GREEN :
                        (keys[i].special ? COL_KEY_SPEC : COL_KEY));
        fill_round_rect(st, keys[i].rc.x, keys[i].rc.y, keys[i].rc.w, keys[i].rc.h, 14, kcol);
        int sc = strlen(keys[i].label) > 1 ? 3 : 5;
        draw_text_centered(st, keys[i].rc.x, keys[i].rc.y, keys[i].rc.w, keys[i].rc.h, keys[i].label, sc, COL_TEXT);
    }
}

static void render_page_stats(struct app_state *app) {
    struct drm_state *st = &app->drm;
    char line[128];

    /* Card 1: Battery Health & Bypass Charge Control */
    fill_round_rect(st, 36, 218, 1008, 330, 20, COL_CARD);
    stroke_round_rect(st, 36, 218, 1008, 330, 20, 2, COL_BORDER);
    draw_text_clipped(st, 62, 234, "BATTERY STATUS", 3, COL_ACCENT, 956);

    const char *mode_desc = app->bat_status[0] ? app->bat_status : "Unknown";
    uint32_t mode_col = COL_TEXT;
    snprintf(line, sizeof(line), "Level: %d%%   Status: %s", app->bat_pct,
             app->bat_status[0] ? app->bat_status : "-");
    draw_text_clipped(st, 62, 274, line, 3, COL_TEXT, 956);
    draw_text_clipped(st, 62, 316, mode_desc, 3, mode_col, 956);

    snprintf(line, sizeof(line), "Voltage: %d mV   |   Current: %d mA (avg %d mA)",
             app->bat_mv, app->bat_ma, app->bat_avg_ma);
    draw_text_clipped(st, 62, 358, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "Temp: %.1f C   |   USB Power: %s   |   Window: %d-%d%%",
             app->bat_temp_dc / 10.0, app->usb_online ? "ONLINE" : "OFFLINE",
             CHG_LIMIT_MIN, CHG_LIMIT_MAX);
    draw_text_clipped(st, 62, 400, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "Limit: %s  |  Cap=%d%%  Resume=%d%%",
             app->bat_slate ? "ON" : "OFF", app->bat_full_cap, app->bat_rechg);
    draw_text_clipped(st, 62, 442, line, 3, COL_MUTED, 956);

    snprintf(line, sizeof(line), "Charge control: %s",
             app->charge_limited ? "BYPASS 100mA (coast to 50%)" : "CHARGING (cap at 66%)");
    draw_text_clipped(st, 62, 484, line, 3, app->charge_limited ? COL_GREEN : COL_ACCENT, 956);

    /* Card 2: System Hardware & OS */
    fill_round_rect(st, 36, 562, 1008, 320, 20, COL_CARD);
    stroke_round_rect(st, 36, 562, 1008, 320, 20, 2, COL_BORDER);
    draw_text_clipped(st, 62, 578, "SYSTEM & HARDWARE", 3, COL_ACCENT, 956);

    long up_h = app->uptime_s / 3600L;
    long up_m = (app->uptime_s % 3600L) / 60L;
    snprintf(line, sizeof(line), "Host: %s   |   Uptime: %ldh %ldm",
             app->host_name[0] ? app->host_name : "poco-linux", up_h, up_m);
    draw_text_clipped(st, 62, 618, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "Kernel: %s", app->kern_rel[0] ? app->kern_rel : "-");
    draw_text_clipped(st, 62, 660, line, 3, COL_MUTED, 956);

    snprintf(line, sizeof(line), "Time: %s", app->time_str[0] ? app->time_str : "-");
    draw_text_clipped(st, 62, 702, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "CPU: %d cores   |   Load: %s",
             app->cpu_cores, app->load_str[0] ? app->load_str : "-");
    draw_text_clipped(st, 62, 744, line, 3, COL_TEXT, 956);

    unsigned long mem_pct = app->mem_total_mb ? (app->mem_used_mb * 100UL / app->mem_total_mb) : 0;
    snprintf(line, sizeof(line), "RAM: %lu / %lu MB used (%lu%%)  |  Avail: %lu MB",
             app->mem_used_mb, app->mem_total_mb, mem_pct, app->mem_avail_mb);
    draw_text_clipped(st, 62, 786, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "Action: %.118s", app->cmd_status[0] ? app->cmd_status : "Ready");
    draw_text_clipped(st, 62, 828, line, 3, COL_ACCENT, 956);

    /* Card 3: Storage & Network */
    fill_round_rect(st, 36, 896, 1008, 366, 20, COL_CARD);
    stroke_round_rect(st, 36, 896, 1008, 366, 20, 2, COL_BORDER);
    draw_text_clipped(st, 62, 912, "STORAGE & NETWORK", 3, COL_ACCENT, 956);

    if (app->fs_data_tot > 0) {
        snprintf(line, sizeof(line), "Data /var/lib/poco:         %.1f / %.1f GB (%.1f GB free)",
                 app->fs_data_used / 1024.0, app->fs_data_tot / 1024.0,
                 (app->fs_data_tot > app->fs_data_used ? app->fs_data_tot - app->fs_data_used : 0UL) / 1024.0);
    } else {
        snprintf(line, sizeof(line), "Data /var/lib/poco:         not mounted (RAM mode)");
    }
    draw_text_clipped(st, 62, 952, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "Docker /var/lib/docker: %lu / %lu MB (%lu MB free)",
             app->fs_dkr_used, app->fs_dkr_tot,
             app->fs_dkr_tot > app->fs_dkr_used ? app->fs_dkr_tot - app->fs_dkr_used : 0UL);
    draw_text_clipped(st, 62, 994, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "Boot /var/lib/poco:        %lu / %lu MB (%lu MB free)",
             app->fs_cache_used, app->fs_cache_tot,
             app->fs_cache_tot > app->fs_cache_used ? app->fs_cache_tot - app->fs_cache_used : 0UL);
    draw_text_clipped(st, 62, 1036, line, 3, COL_MUTED, 956);

    snprintf(line, sizeof(line), "RAM /run tmpfs:         %lu / %lu MB",
             app->fs_run_used, app->fs_run_tot);
    draw_text_clipped(st, 62, 1078, line, 3, COL_MUTED, 956);

    char usb_ip[32], usb_lbl[48];
    usb0_ip_or_default(usb_ip, sizeof(usb_ip));
    snprintf(usb_lbl, sizeof(usb_lbl), "%s UP", usb_ip);
    snprintf(line, sizeof(line), "Net: %s  |  usb0: %s",
             app->is_connected ? app->connected_ssid
                               : (app->usb_failover ? "USB LAN (Wi-Fi OFF)" : (app->wifi_disabled ? "Wi-Fi OFF" : "Disconnected")),
             app->usb_carrier ? usb_lbl : "NO CARRIER");
    draw_text_clipped(st, 62, 1120, line, 3,
                      (app->is_connected || app->usb_failover) ? COL_GREEN : COL_AMBER, 956);

    const char *lan_ip = effective_lan_ip(app);
    if (lan_ip[0]) {
        snprintf(line, sizeof(line), "Web UI: http://%s  |  http://%s", lan_ip, usb_ip);
    } else {
        snprintf(line, sizeof(line), "Web UI: http://%s", usb_ip);
    }
    draw_text_clipped(st, 62, 1162, line, 3, COL_TEXT, 956);

    snprintf(line, sizeof(line), "Home Asst :8123: %s  |  NetPulse :3000",
             app->ha_port_up ? "LISTENING" : "Not Listening");
    draw_text_clipped(st, 62, 1204, line, 3, app->ha_port_up ? COL_GREEN : COL_MUTED, 956);

    /* Card 4: All Thermal Sensors */
    fill_round_rect(st, 36, 1276, 1008, 792, 20, COL_CARD);
    stroke_round_rect(st, 36, 1276, 1008, 792, 20, 2, COL_BORDER);
    snprintf(line, sizeof(line), "THERMAL SENSORS (%d)", app->therm_count);
    draw_text_clipped(st, 62, 1292, line, 3, COL_ACCENT, 956);

    int show_t = app->therm_count < 36 ? app->therm_count : 36;
    for (int i = 0; i < show_t; i++) {
        int row = i / 2;
        int col = i % 2;
        int sx = col == 0 ? 62 : 554;
        int sy = 1336 + row * 40;
        double deg = app->therms[i].temp_mc / 1000.0;
        uint32_t tcol = deg >= 60.0 ? COL_BTN_RED : (deg >= 45.0 ? COL_AMBER : COL_TEXT);
        snprintf(line, sizeof(line), "%.17s: %.1fC", app->therms[i].name, deg);
        draw_text_clipped(st, sx, sy, line, 3, tcol, 468);
    }

    /* Action Row */
    fill_round_rect(st, RC_P2_REFRESH.x, RC_P2_REFRESH.y, RC_P2_REFRESH.w, RC_P2_REFRESH.h, 18, COL_BTN_BLUE);
    draw_text_centered(st, RC_P2_REFRESH.x, RC_P2_REFRESH.y, RC_P2_REFRESH.w, RC_P2_REFRESH.h, "Refresh", 4, COL_TEXT);

    int cmd_busy = (app->cmd_fd >= 0);
    fill_round_rect(st, RC_P2_NTP.x, RC_P2_NTP.y, RC_P2_NTP.w, RC_P2_NTP.h, 18,
                    cmd_busy ? COL_BTN_GRAY : COL_BTN_GREEN);
    draw_text_centered(st, RC_P2_NTP.x, RC_P2_NTP.y, RC_P2_NTP.w, RC_P2_NTP.h, "Sync NTP", 4, COL_TEXT);

    fill_round_rect(st, RC_P2_OFF.x, RC_P2_OFF.y, RC_P2_OFF.w, RC_P2_OFF.h, 18, COL_KEY_SPEC);
    draw_text_centered(st, RC_P2_OFF.x, RC_P2_OFF.y, RC_P2_OFF.w, RC_P2_OFF.h, "Screen Off", 4, COL_TEXT);
}

static void render_page_docker(struct app_state *app) {
    struct drm_state *st = &app->drm;
    char line[128];

    /* Docker Engine Summary Card */
    fill_round_rect(st, 36, 224, 1008, 188, 20, COL_CARD);
    stroke_round_rect(st, 36, 224, 1008, 188, 20, 2, COL_BORDER);

    int running = 0;
    for (int i = 0; i < app->ctr_count; i++) {
        if (strcmp(app->ctrs[i].state, "running") == 0) running++;
    }
    if (app->docker_up) {
        snprintf(line, sizeof(line), "Docker %s  |  %d running / %d total",
                 app->docker_ver, running, app->ctr_count);
    } else if (app->dkr_fd >= 0) {
        snprintf(line, sizeof(line), "Querying Docker daemon...");
    } else {
        snprintf(line, sizeof(line), "Docker daemon offline or not ready");
    }
    draw_text_clipped(st, 62, 250, line, 3, app->docker_up ? COL_GREEN : COL_AMBER, 956);

    snprintf(line, sizeof(line), "Disk /var/lib/docker: %lu / %lu MB   |   Images: %d",
             app->fs_dkr_used, app->fs_dkr_tot, app->img_count);
    draw_text_clipped(st, 62, 302, line, 3, COL_MUTED, 956);

    snprintf(line, sizeof(line), "%s",
             app->cmd_status[0] ? app->cmd_status : "Tap a container below, then Start / Stop / Restart");
    draw_text_clipped(st, 62, 354, line, 3, COL_ACCENT, 956);

    /* Action Row (4 buttons) */
    int cmd_busy = (app->cmd_fd >= 0);
    int has_sel = (!cmd_busy && app->selected_ctr >= 0 && app->selected_ctr < app->ctr_count);

    fill_round_rect(st, RC_P3_REFRESH.x, RC_P3_REFRESH.y, RC_P3_REFRESH.w, RC_P3_REFRESH.h, 18,
                    (app->dkr_fd >= 0) ? COL_KEY_PRESS : COL_BTN_BLUE);
    draw_text_centered(st, RC_P3_REFRESH.x, RC_P3_REFRESH.y, RC_P3_REFRESH.w, RC_P3_REFRESH.h,
                       (app->dkr_fd >= 0) ? "Poll..." : "Refresh", 3, COL_TEXT);

    fill_round_rect(st, RC_P3_START.x, RC_P3_START.y, RC_P3_START.w, RC_P3_START.h, 18,
                    has_sel ? COL_BTN_GREEN : COL_BTN_GRAY);
    draw_text_centered(st, RC_P3_START.x, RC_P3_START.y, RC_P3_START.w, RC_P3_START.h, "Start", 3, COL_TEXT);

    fill_round_rect(st, RC_P3_STOP.x, RC_P3_STOP.y, RC_P3_STOP.w, RC_P3_STOP.h, 18,
                    has_sel ? COL_BTN_RED : COL_BTN_GRAY);
    draw_text_centered(st, RC_P3_STOP.x, RC_P3_STOP.y, RC_P3_STOP.w, RC_P3_STOP.h, "Stop", 3, COL_TEXT);

    fill_round_rect(st, RC_P3_RESTART.x, RC_P3_RESTART.y, RC_P3_RESTART.w, RC_P3_RESTART.h, 18,
                    has_sel ? COL_KEY_SPEC : COL_BTN_GRAY);
    draw_text_centered(st, RC_P3_RESTART.x, RC_P3_RESTART.y, RC_P3_RESTART.w, RC_P3_RESTART.h, "Restart", 3, COL_TEXT);

    /* Containers Card */
    fill_round_rect(st, 36, 562, 1008, 1068, 20, COL_CARD);
    stroke_round_rect(st, 36, 562, 1008, 1068, 20, 2, COL_BORDER);
    draw_text_clipped(st, 60, 582, "CONTAINERS", 3, COL_MUTED, 400);

    if (app->ctr_count == 0) {
        draw_text_centered(st, 48, 880, 984, 120,
                           app->dkr_fd >= 0 ? "Loading containers..." : "No Docker containers found",
                           4, COL_MUTED);
    } else {
        int show = app->ctr_count < 6 ? app->ctr_count : 6;
        for (int i = 0; i < show; i++) {
            struct ui_rect rr = ctr_row_rect(i);
            int sel = (i == app->selected_ctr);
            int is_up = (strcmp(app->ctrs[i].state, "running") == 0);
            fill_round_rect(st, rr.x, rr.y, rr.w, rr.h, 16, sel ? COL_CARD_SEL : COL_CARD_ALT);
            if (sel) stroke_round_rect(st, rr.x, rr.y, rr.w, rr.h, 16, 3, COL_ACCENT);

            draw_text_clipped(st, rr.x + 22, rr.y + 18, app->ctrs[i].name, 4, COL_TEXT, 560);
            draw_text_clipped(st, rr.x + 620, rr.y + 22,
                              is_up ? "RUNNING" : app->ctrs[i].state, 3,
                              is_up ? COL_GREEN : COL_AMBER, 340);

            draw_text_clipped(st, rr.x + 22, rr.y + 66, app->ctrs[i].image, 3, COL_MUTED, 940);

            if (app->ctrs[i].cpu[0]) {
                snprintf(line, sizeof(line), "%s  |  CPU %s  |  MEM %s",
                         app->ctrs[i].status, app->ctrs[i].cpu, app->ctrs[i].mem);
            } else {
                snprintf(line, sizeof(line), "%s", app->ctrs[i].status);
            }
            draw_text_clipped(st, rr.x + 22, rr.y + 104, line, 3, COL_ACCENT, 940);
        }
    }

    /* Images Card */
    fill_round_rect(st, 36, 1650, 1008, 510, 20, COL_CARD);
    stroke_round_rect(st, 36, 1650, 1008, 510, 20, 2, COL_BORDER);
    snprintf(line, sizeof(line), "PULLED IMAGES (%d)", app->img_count);
    draw_text_clipped(st, 60, 1674, line, 3, COL_MUTED, 600);

    if (app->img_count == 0) {
        draw_text_clipped(st, 62, 1750, "No cached images in /var/lib/docker", 3, COL_MUTED, 940);
    } else {
        int max_i = app->img_count < 6 ? app->img_count : 6;
        for (int i = 0; i < max_i; i++) {
            snprintf(line, sizeof(line), "%-40s  %s", app->imgs[i].repo, app->imgs[i].size);
            draw_text_clipped(st, 62, 1732 + i * 64, app->imgs[i].repo, 3, COL_TEXT, 750);
            draw_text_clipped(st, 830, 1732 + i * 64, app->imgs[i].size, 3, COL_ACCENT, 190);
        }
    }
}

static void format_ctr_title(const struct docker_ctr *c, char *out, size_t out_sz) {
    char up[48];
    if (strcmp(c->name, "homeassistant") == 0) {
        snprintf(up, sizeof(up), "HOME ASSISTANT");
    } else {
        size_t i = 0;
        for (; c->name[i] && i < sizeof(up) - 1; i++) {
            up[i] = (char)toupper((unsigned char)c->name[i]);
        }
        up[i] = '\0';
    }
    int is_run = (strcmp(c->state, "running") == 0);
    if (is_run && c->host_port > 0 && c->port_up) {
        snprintf(out, out_sz, "%s ONLINE (:%d)", up, c->host_port);
    } else if (is_run && c->host_port > 0) {
        snprintf(out, out_sz, "%s STARTING (:%d)", up, c->host_port);
    } else if (is_run) {
        snprintf(out, out_sz, "%s RUNNING", up);
    } else {
        snprintf(out, out_sz, "%s STOPPED", up);
    }
}

static void render_page_containers(struct app_state *app) {
    struct drm_state *st = &app->drm;
    char line[160];

    /* Controls Row */
    int busy = (app->cmd_fd >= 0);
    int has_sel = (!busy && app->selected_ctr >= 0 && app->selected_ctr < app->ctr_count);

    fill_round_rect(st, RC_P4_REFRESH.x, RC_P4_REFRESH.y, RC_P4_REFRESH.w, RC_P4_REFRESH.h, 18,
                    (app->dkr_fd >= 0) ? COL_KEY_PRESS : COL_BTN_BLUE);
    draw_text_centered(st, RC_P4_REFRESH.x, RC_P4_REFRESH.y, RC_P4_REFRESH.w, RC_P4_REFRESH.h,
                       (app->dkr_fd >= 0) ? "Poll..." : "Refresh", 3, COL_TEXT);

    fill_round_rect(st, RC_P4_START.x, RC_P4_START.y, RC_P4_START.w, RC_P4_START.h, 18,
                    has_sel ? COL_BTN_GREEN : COL_BTN_GRAY);
    draw_text_centered(st, RC_P4_START.x, RC_P4_START.y, RC_P4_START.w, RC_P4_START.h, "Start", 3, COL_TEXT);

    fill_round_rect(st, RC_P4_STOP.x, RC_P4_STOP.y, RC_P4_STOP.w, RC_P4_STOP.h, 18,
                    has_sel ? COL_BTN_RED : COL_BTN_GRAY);
    draw_text_centered(st, RC_P4_STOP.x, RC_P4_STOP.y, RC_P4_STOP.w, RC_P4_STOP.h, "Stop", 3, COL_TEXT);

    fill_round_rect(st, RC_P4_RESTART.x, RC_P4_RESTART.y, RC_P4_RESTART.w, RC_P4_RESTART.h, 18,
                    has_sel ? COL_KEY_SPEC : COL_BTN_GRAY);
    draw_text_centered(st, RC_P4_RESTART.x, RC_P4_RESTART.y, RC_P4_RESTART.w, RC_P4_RESTART.h, "Restart", 3, COL_TEXT);

    int total_cp = (app->ctr_count + 3) / 4;
    if (total_cp < 1) total_cp = 1;

    if (app->ctr_count == 0) {
        fill_round_rect(st, 36, 338, 1008, 424, 20, COL_CARD);
        stroke_round_rect(st, 36, 338, 1008, 424, 20, 2, COL_BORDER);
        draw_text_centered(st, 56, 510, 968, 80,
                           app->dkr_fd >= 0 ? "Loading containers..." : "No Docker containers found",
                           4, COL_MUTED);
        return;
    }

    int start = app->ha_page * 4;
    for (int s = 0; s < 4; s++) {
        int idx = start + s;
        if (idx >= app->ctr_count) break;
        const struct docker_ctr *c = &app->ctrs[idx];
        struct ui_rect cr = ctr_card_rect(s);
        int sel = (idx == app->selected_ctr);
        int is_run = (strcmp(c->state, "running") == 0);

        fill_round_rect(st, cr.x, cr.y, cr.w, cr.h, 20, sel ? COL_CARD_SEL : COL_CARD);
        stroke_round_rect(st, cr.x, cr.y, cr.w, cr.h, 20, sel ? 3 : 2, sel ? COL_ACCENT : COL_BORDER);

        char title[80];
        format_ctr_title(c, title, sizeof(title));
        uint32_t tcol = !is_run ? COL_BTN_RED : ((c->host_port > 0 && !c->port_up) ? COL_AMBER : COL_GREEN);
        draw_text_clipped(st, cr.x + 26, cr.y + 28, title, 4, tcol, 956);

        if (c->cpu[0]) {
            snprintf(line, sizeof(line), "Status: %s  |  CPU %s  |  RAM %s", c->status, c->cpu, c->mem);
        } else {
            snprintf(line, sizeof(line), "Status: %s  |  State: %s", c->status, c->state);
        }
        draw_text_clipped(st, cr.x + 26, cr.y + 104, line, 3, COL_TEXT, 956);

        snprintf(line, sizeof(line), "Image: %s", c->image);
        draw_text_clipped(st, cr.x + 26, cr.y + 174, line, 3, COL_MUTED, 956);

        if (c->host_port > 0) {
            const char *lip = effective_lan_ip(app);
            char uip[32];
            usb0_ip_or_default(uip, sizeof(uip));
            if (lip[0]) {
                snprintf(line, sizeof(line), "LAN: http://%s:%d  |  USB: http://%s:%d",
                         lip, c->host_port, uip, c->host_port);
            } else {
                snprintf(line, sizeof(line), "USB: http://%s:%d  |  LAN: connect Wi-Fi",
                         uip, c->host_port);
            }
            draw_text_clipped(st, cr.x + 26, cr.y + 244, line, 3,
                              (is_run && c->port_up) ? COL_GREEN : COL_MUTED, 956);
        } else {
            draw_text_clipped(st, cr.x + 26, cr.y + 244, "Ports: no published host port", 3, COL_MUTED, 956);
        }

        if (strcmp(c->name, "homeassistant") == 0) {
            snprintf(line, sizeof(line), "Config: /var/lib/poco/homeassistant (%s)",
                     app->ha_cfg_size[0] ? app->ha_cfg_size : "-");
        } else if (strcmp(c->name, "netpulse") == 0) {
            snprintf(line, sizeof(line), "Data: /var/lib/poco/netpulse  |  3 OpenWrt routers");
        } else {
            snprintf(line, sizeof(line), "%s",
                     app->cmd_status[0] ? app->cmd_status : "Tap card to select -> Start / Stop / Restart");
        }
        draw_text_clipped(st, cr.x + 26, cr.y + 314, line, 3, COL_ACCENT, 956);
    }

    if (total_cp > 1) {
        fill_round_rect(st, RC_P4_PREV.x, RC_P4_PREV.y, RC_P4_PREV.w, RC_P4_PREV.h, 16,
                        app->ha_page > 0 ? COL_KEY_SPEC : COL_BTN_GRAY);
        draw_text_centered(st, RC_P4_PREV.x, RC_P4_PREV.y, RC_P4_PREV.w, RC_P4_PREV.h, "< Prev", 3, COL_TEXT);

        snprintf(line, sizeof(line), "Page %d/%d", app->ha_page + 1, total_cp);
        draw_text_centered(st, 290, RC_P4_PREV.y, 500, RC_P4_PREV.h, line, 3, COL_MUTED);

        fill_round_rect(st, RC_P4_NEXT.x, RC_P4_NEXT.y, RC_P4_NEXT.w, RC_P4_NEXT.h, 16,
                        (app->ha_page + 1 < total_cp) ? COL_KEY_SPEC : COL_BTN_GRAY);
        draw_text_centered(st, RC_P4_NEXT.x, RC_P4_NEXT.y, RC_P4_NEXT.w, RC_P4_NEXT.h, "Next >", 3, COL_TEXT);
    }
}

static void render_page_power(struct app_state *app) {
    struct drm_state *st = &app->drm;
    draw_text_clipped(st, 60, 245, "POWER", 4, COL_ACCENT, 960);
    if (app->power_confirm) {
        const char *q = (app->power_confirm == 1) ? "Reboot to Android?" :
                        (app->power_confirm == 3) ? "Reboot to Fastboot?" :
                        (app->power_confirm == 4) ? "Power off the phone?" :
                                                    "Restart the phone?";
        draw_text_clipped(st, 60, 350, q, 4, COL_TEXT, 960);
        draw_text_clipped(st, 60, 430, "Unsaved work may be lost.", 3, COL_MUTED, 960);
        fill_round_rect(st, 60, 840, 450, 110, 16, COL_BTN_RED);
        draw_text_centered(st, 60, 840, 450, 110, "Confirm", 4, COL_TEXT);
        fill_round_rect(st, 570, 840, 450, 110, 16, COL_BTN_GRAY);
        draw_text_centered(st, 570, 840, 450, 110, "Cancel", 4, COL_TEXT);
        return;
    }
    fill_round_rect(st, 60, 380, 960, 120, 16, COL_BTN_BLUE);
    draw_text_centered(st, 60, 380, 960, 120, "Reboot to Android", 4, COL_TEXT);
    fill_round_rect(st, 60, 540, 960, 120, 16, COL_BTN_GRAY);
    draw_text_centered(st, 60, 540, 960, 120, "Reboot", 4, COL_TEXT);
    fill_round_rect(st, 60, 700, 960, 120, 16, 0xFFB45309);
    draw_text_centered(st, 60, 700, 960, 120, "Reboot to Fastboot", 4, COL_TEXT);
    fill_round_rect(st, 60, 860, 960, 120, 16, COL_BTN_RED);
    draw_text_centered(st, 60, 860, 960, 120, "Power Off", 4, COL_TEXT);
    draw_text_clipped(st, 60, 1040, "Reboot uses the installed boot image.", 3, COL_MUTED, 960);
}

static void render_ui(struct app_state *app) {
    if (!app->drm.backbuf) return;
    struct drm_state *st = &app->drm;
    st->ui_top_inset = 0;
    fill_rect(st, 0, 0, (int)st->width, (int)st->height, COL_BG);
    st->ui_top_inset = st->height / 40;

    /* Header */
    draw_text_clipped(st, 36, 46, "POCO F1 Linux", 4, COL_TEXT, 470);
    draw_text_clipped(st, 36, 88, "10s display timeout", 3, COL_MUTED, 470);

    /* Battery % Pill (24x7 bypass + 50-66% limit) */
    char bat_txt[24];
    int is_chg = (strcmp(app->bat_status, "Charging") == 0);
    int is_byp = 0;
    int is_full = (strcmp(app->bat_status, "Full") == 0);
    if (app->bat_pct >= 0) {
        if (is_byp) snprintf(bat_txt, sizeof(bat_txt), "%d%% BYP", app->bat_pct);
        else if (is_chg) snprintf(bat_txt, sizeof(bat_txt), "%d%% CHG", app->bat_pct);
        else if (app->charge_limited) snprintf(bat_txt, sizeof(bat_txt), "%d%% LIM", app->bat_pct);
        else if (is_full) snprintf(bat_txt, sizeof(bat_txt), "%d%% FUL", app->bat_pct);
        else snprintf(bat_txt, sizeof(bat_txt), "BAT %d%%", app->bat_pct);
    } else {
        snprintf(bat_txt, sizeof(bat_txt), "BAT --%%");
    }
    uint32_t bat_col = COL_BTN_GRAY;
    if (app->bat_pct >= 0) {
        if (is_byp || is_chg || app->charge_limited || is_full || app->bat_pct >= 50) bat_col = COL_BTN_GREEN;
        else if (app->bat_pct >= 20) bat_col = 0xFFB45309; /* amber-700 */
        else bat_col = COL_BTN_RED;
    }
    fill_round_rect(st, 516, 44, 224, 68, 16, bat_col);
    draw_text_centered(st, 516, 44, 224, 68, bat_txt, 3, COL_TEXT);

    const char *badge_txt = app->is_connected ? "CONNECTED" :
                            (app->usb_failover ? "USB LAN" :
                            (app->wifi_disabled ? "WIFI OFF" :
                            (app->conn_fd >= 0 ? "CONNECTING" :
                            (app->scan_fd >= 0 ? "SCANNING" : "OFFLINE"))));
    uint32_t badge_col = (app->is_connected || app->usb_failover) ? COL_BTN_GREEN :
                         ((app->conn_fd >= 0 || app->scan_fd >= 0) ? COL_BTN_BLUE :
                         (app->wifi_disabled ? 0xFFB45309 : COL_BTN_GRAY));
    fill_round_rect(st, 754, 44, 290, 68, 16, badge_col);
    draw_text_centered(st, 754, 44, 290, 68, badge_txt, 3, COL_TEXT);

    /* 4-Page Navigation Tab Bar */
    static const char *TAB_LABELS[5] = { "Wi-Fi", "Stats", "Docker", "Containers", "Power" };
    for (int t = 0; t < 5; t++) {
        int act = ((int)app->page == t);
        fill_round_rect(st, RC_TABS[t].x, RC_TABS[t].y, RC_TABS[t].w, RC_TABS[t].h, 16,
                        act ? COL_BTN_BLUE : COL_CARD_ALT);
        stroke_round_rect(st, RC_TABS[t].x, RC_TABS[t].y, RC_TABS[t].w, RC_TABS[t].h, 16,
                          act ? 3 : 1, act ? COL_ACCENT : COL_BORDER);
        draw_text_centered(st, RC_TABS[t].x, RC_TABS[t].y, RC_TABS[t].w, RC_TABS[t].h,
                           TAB_LABELS[t], 3, act ? COL_TEXT : COL_MUTED);
    }

    if (app->page == PAGE_OVERVIEW) {
        render_page_overview(app);
    } else if (app->page == PAGE_STATS) {
        render_page_stats(app);
    } else if (app->page == PAGE_DOCKER) {
        render_page_docker(app);
    } else if (app->page == PAGE_POWER) {
        render_page_power(app);
    } else {
        render_page_containers(app);
    }

    char foot[96];
    if (app->bat_pct >= 0) {
        snprintf(foot, sizeof(foot), "10s off | Bat: %d%% %s | Power/2x tap wakes",
                 app->bat_pct, app->bat_status[0] ? app->bat_status : "");
    } else {
        snprintf(foot, sizeof(foot), "Auto screen off in 10s  |  Power or 2x tap wakes");
    }
    draw_text_centered(st, 0, 2208, (int)st->width, 36, foot, 2, COL_MUTED);
}

static void handle_tap(struct app_state *app, int px, int py) {
    const struct drm_state *st = &app->drm;
    if (st->ui_top_inset) {
        if (py < (int)st->ui_top_inset || st->height <= st->ui_top_inset) return;
        py = (int)((int64_t)(py - st->ui_top_inset) * st->height /
                   (st->height - st->ui_top_inset));
    }
    for (int t = 0; t < 5; t++) {
        if (hit_rect(&RC_TABS[t], px, py)) {
            app->page = (enum ui_page)t;
            app->power_confirm = 0;
            app->touch_down = 0;
            if (app->page == PAGE_STATS) {
                refresh_sys_stats(app);
            } else if (app->page == PAGE_DOCKER || app->page == PAGE_HA) {
                refresh_sys_stats(app);
                start_dkr_poll(app);
            }
            app->dirty = 1;
            return;
        }
    }

    if (app->page == PAGE_POWER) {
        if (app->power_confirm) {
            if (hit_rect(&RC_POWER_CANCEL, px, py)) {
                app->power_confirm = 0;
            } else if (hit_rect(&RC_POWER_CONFIRM, px, py) && app->cmd_fd < 0) {
                int action = app->power_confirm;
                app->power_confirm = 0;
                if (action == 3) {
                    sync();
                    syscall(SYS_reboot, 0xfee1dead, 672274793, 0xa1b2c3d4, "bootloader");
                    start_cmd(app, "Rebooting to Fastboot", "sync; /sbin/reboot bootloader 2>&1");
                } else if (action == 4) {
                    start_cmd(app, "Powering off", "sync; /sbin/poweroff 2>&1 || /usr/sbin/poweroff 2>&1");
                } else {
                    int android = (action == 1);
                    start_cmd(app, android ? "Rebooting to Android" : "Rebooting",
                        android ? "/usr/sbin/poco-reboot-android 2>&1" :
                                  "sync; /sbin/reboot 2>&1");
                }
            }
        } else if (hit_rect(&RC_POWER_ANDROID, px, py)) {
            app->power_confirm = 1;
        } else if (hit_rect(&RC_POWER_REBOOT, px, py)) {
            app->power_confirm = 2;
        } else if (hit_rect(&RC_POWER_FASTBOOT, px, py)) {
            app->power_confirm = 3;
        } else if (hit_rect(&RC_POWER_OFF, px, py)) {
            app->power_confirm = 4;
        }
        app->dirty = 1;
        return;
    }

    if (app->page == PAGE_STATS) {
        if (hit_rect(&RC_P2_REFRESH, px, py)) {
            refresh_net_status(app);
            refresh_sys_stats(app);
            app->dirty = 1;
        } else if (hit_rect(&RC_P2_NTP, px, py)) {
            start_cmd(app, "Syncing NTP time",
                      "ntpd -n -q -p time.cloudflare.com -p time.google.com -p pool.ntp.org 2>&1 "
                      "&& touch /tmp/.ntp_synced && date '+OK %Y-%m-%d %H:%M %Z' || echo 'ERR NTP failed'");
        } else if (hit_rect(&RC_P2_OFF, px, py)) {
            set_display(&app->drm, 0);
        }
        return;
    }

    if (app->page == PAGE_DOCKER) {
        if (hit_rect(&RC_P3_REFRESH, px, py)) {
            if (app->cmd_fd < 0) app->cmd_status[0] = '\0';
            start_dkr_poll(app);
            app->dirty = 1;
            return;
        }
        if (app->selected_ctr >= 0 && app->selected_ctr < app->ctr_count && app->cmd_fd < 0) {
            const char *cname = app->ctrs[app->selected_ctr].name;
            char cmd[256];
            if (hit_rect(&RC_P3_START, px, py)) {
                snprintf(cmd, sizeof(cmd), "docker start '%s' 2>&1 && echo 'Started %s'", cname, cname);
                start_cmd(app, "Starting container", cmd);
                return;
            }
            if (hit_rect(&RC_P3_STOP, px, py)) {
                snprintf(cmd, sizeof(cmd), "docker stop -t 5 '%s' 2>&1 && echo 'Stopped %s'", cname, cname);
                start_cmd(app, "Stopping container", cmd);
                return;
            }
            if (hit_rect(&RC_P3_RESTART, px, py)) {
                snprintf(cmd, sizeof(cmd), "docker restart -t 5 '%s' 2>&1 && echo 'Restarted %s'", cname, cname);
                start_cmd(app, "Restarting container", cmd);
                return;
            }
        }
        int show = app->ctr_count < 6 ? app->ctr_count : 6;
        for (int i = 0; i < show; i++) {
            struct ui_rect rr = ctr_row_rect(i);
            if (hit_rect(&rr, px, py)) {
                app->selected_ctr = i;
                app->dirty = 1;
                return;
            }
        }
        return;
    }

    if (app->page == PAGE_HA) {
        int total_cp = (app->ctr_count + 3) / 4;
        if (total_cp < 1) total_cp = 1;
        if (hit_rect(&RC_P4_REFRESH, px, py)) {
            if (app->cmd_fd < 0) app->cmd_status[0] = '\0';
            refresh_sys_stats(app);
            start_dkr_poll(app);
            app->dirty = 1;
            return;
        }
        if (app->selected_ctr >= 0 && app->selected_ctr < app->ctr_count && app->cmd_fd < 0) {
            const char *cname = app->ctrs[app->selected_ctr].name;
            char cmd[256];
            if (hit_rect(&RC_P4_START, px, py)) {
                snprintf(cmd, sizeof(cmd), "docker start '%s' 2>&1 && echo 'Started %s'", cname, cname);
                start_cmd(app, "Starting container", cmd);
                return;
            }
            if (hit_rect(&RC_P4_STOP, px, py)) {
                snprintf(cmd, sizeof(cmd), "docker stop -t 5 '%s' 2>&1 && echo 'Stopped %s'", cname, cname);
                start_cmd(app, "Stopping container", cmd);
                return;
            }
            if (hit_rect(&RC_P4_RESTART, px, py)) {
                snprintf(cmd, sizeof(cmd), "docker restart -t 5 '%s' 2>&1 && echo 'Restarted %s'", cname, cname);
                start_cmd(app, "Restarting container", cmd);
                return;
            }
        }
        if (total_cp > 1 && hit_rect(&RC_P4_PREV, px, py)) {
            if (app->ha_page > 0) {
                app->ha_page--;
                app->dirty = 1;
            }
            return;
        }
        if (total_cp > 1 && hit_rect(&RC_P4_NEXT, px, py)) {
            if (app->ha_page + 1 < total_cp) {
                app->ha_page++;
                app->dirty = 1;
            }
            return;
        }
        int start = app->ha_page * 4;
        for (int s = 0; s < 4; s++) {
            int idx = start + s;
            if (idx >= app->ctr_count) break;
            struct ui_rect cr = ctr_card_rect(s);
            if (hit_rect(&cr, px, py)) {
                app->selected_ctr = idx;
                app->dirty = 1;
                return;
            }
        }
        return;
    }
    if (hit_rect(&RC_BTN_SEARCH, px, py)) {
        start_scan(app);
        return;
    }
    if (hit_rect(&RC_BTN_CONNECT, px, py)) {
        start_connect(app);
        return;
    }
    if (hit_rect(&RC_BTN_THIRD, px, py)) {
        if (app->is_connected || app->conn_fd >= 0) {
            app->user_disconnected = 1;
            do_disconnect(app);
        } else if (app->wifi_disabled) {
            unlink(WIFI_DISABLED_FLAG);
            app->wifi_disabled = 0;
            app->user_disconnected = 0;
            run_sh_wait("/sbin/ip link set wlan0 up 2>/dev/null || true");
            snprintf(app->status_line, sizeof(app->status_line), "Wi-Fi ON - tap Search");
            app->dirty = 1;
        } else {
            stop_scan(app);
            app->wifi_disabled = 1;
            app->user_disconnected = 1;
            FILE *wf = fopen(WIFI_DISABLED_FLAG, "w");
            if (wf) { fputs("1\n", wf); fclose(wf); }
            do_disconnect(app);
            run_sh_wait("/sbin/ip link set wlan0 down 2>/dev/null || true");
            app->ap_count = 0;
            app->ap_page = 0;
            app->selected_ap = -1;
            snprintf(app->status_line, sizeof(app->status_line), "Wi-Fi OFF");
            app->dirty = 1;
        }
        return;
    }
    if (hit_rect(&RC_BTN_SCROFF, px, py)) {
        set_display(&app->drm, 0);
        return;
    }

    int total_pages = (app->ap_count + LIST_ROWS - 1) / LIST_ROWS;
    if (total_pages < 1) total_pages = 1;
    if (hit_rect(&RC_PAGE_PREV, px, py)) {
        if (app->ap_page > 0) {
            app->ap_page--;
            app->dirty = 1;
        }
        return;
    }
    if (hit_rect(&RC_PAGE_NEXT, px, py)) {
        if (app->ap_page + 1 < total_pages) {
            app->ap_page++;
            app->dirty = 1;
        }
        return;
    }

    int start = app->ap_page * LIST_ROWS;
    for (int r = 0; r < LIST_ROWS; r++) {
        int idx = start + r;
        if (idx >= app->ap_count) break;
        struct ui_rect rr = row_rect(r);
        if (hit_rect(&rr, px, py)) {
            app->selected_ap = idx;
            snprintf(app->selected_ssid, sizeof(app->selected_ssid), "%s", app->aps[idx].ssid);
            app->selected_secured = app->aps[idx].secured;
            snprintf(app->status_line, sizeof(app->status_line), "Selected: %s", app->selected_ssid);
            app->dirty = 1;
            return;
        }
    }

    if (hit_rect(&RC_PASS_SHOW, px, py)) {
        app->show_password = !app->show_password;
        app->dirty = 1;
        return;
    }
    if (hit_rect(&RC_PASS_CLEAR, px, py)) {
        app->pass_len = 0;
        app->password[0] = '\0';
        app->dirty = 1;
        return;
    }

    struct key_def keys[K_MAX];
    int nk = build_keyboard(app->layer, keys);
    for (int i = 0; i < nk; i++) {
        if (hit_rect(&keys[i].rc, px, py)) {
            switch (keys[i].action) {
            case 0: /* character */
                if (app->pass_len < MAX_PASS - 1) {
                    app->password[app->pass_len++] = keys[i].ch;
                    app->password[app->pass_len] = '\0';
                }
                break;
            case 1: /* shift */
                app->layer = (app->layer == KBD_LOWER) ? KBD_UPPER : KBD_LOWER;
                break;
            case 2: /* backspace */
                if (app->pass_len > 0) {
                    app->password[--app->pass_len] = '\0';
                }
                break;
            case 3: /* SYM1 */
                app->layer = KBD_SYM1;
                break;
            case 4: /* ABC */
                app->layer = KBD_LOWER;
                break;
            case 5: /* SYM2 */
                app->layer = KBD_SYM2;
                break;
            case 6: /* GO -> Connect */
                start_connect(app);
                break;
            }
            app->dirty = 1;
            return;
        }
    }
}

/* ---------------- Evdev Input Helpers ---------------- */

static int is_touch_device(int fd, struct input_absinfo *ax, struct input_absinfo *ay) {
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), ax) == 0 &&
        ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), ay) == 0 &&
        ax->maximum > ax->minimum && ay->maximum > ay->minimum) {
        return 1;
    }
    return 0;
}

static int scale_coord(int raw, const struct input_absinfo *abs, uint32_t dim) {
    if (abs->maximum <= abs->minimum || dim == 0) return raw;
    long v = (long)(raw - abs->minimum) * (long)(dim - 1) / (long)(abs->maximum - abs->minimum);
    if (v < 0) v = 0;
    if (v >= (long)dim) v = (long)dim - 1;
    return (int)v;
}

/* ---------------- Embedded Web Dashboard (Port 8080) ---------------- */

struct strbuf {
    char *data;
    size_t len;
    size_t cap;
};

static void sb_append(struct strbuf *sb, const char *s, size_t n) {
    if (!s || n == 0) return;
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2 : 8192;
        while (ncap < sb->len + n + 1) ncap *= 2;
        char *nb = realloc(sb->data, ncap);
        if (!nb) return;
        sb->data = nb;
        sb->cap = ncap;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_printf(struct strbuf *sb, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n < sizeof(tmp)) {
        sb_append(sb, tmp, (size_t)n);
    } else {
        char *big = malloc((size_t)n + 1);
        if (!big) return;
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        sb_append(sb, big, (size_t)n);
        free(big);
    }
}

static void sb_json_str(struct strbuf *sb, const char *s) {
    sb_append(sb, "\"", 1);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            if (c == '"' || c == '\\') {
                char esc[2] = { '\\', (char)c };
                sb_append(sb, esc, 2);
            } else if (c == '\n') {
                sb_append(sb, "\\n", 2);
            } else if (c == '\r') {
                sb_append(sb, "\\r", 2);
            } else if (c == '\t') {
                sb_append(sb, "\\t", 2);
            } else if (c < 0x20) {
                char u[7];
                snprintf(u, sizeof(u), "\\u%04x", (unsigned int)c);
                sb_append(sb, u, 6);
            } else {
                sb_append(sb, (const char *)&c, 1);
            }
        }
    }
    sb_append(sb, "\"", 1);
}

static int is_safe_ident(const char *s, size_t max_len) {
    if (!s || !s[0]) return 0;
    size_t n = strlen(s);
    if (n == 0 || n > max_len) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return 0;
    }
    return 1;
}

static int is_safe_docker_ref(const char *s, size_t max_len) {
    if (!s || !s[0] || s[0] == '-') return 0;
    size_t n = strlen(s);
    if (n == 0 || n > max_len) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.' ||
              c == '/' || c == ':' || c == '@')) return 0;
    }
    return 1;
}

static void url_decode_in(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '+') {
            *w++ = ' ';
            r++;
        } else if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) {
            unsigned int v = 0;
            sscanf(r + 1, "%2x", &v);
            *w++ = (char)v;
            r += 3;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

static void form_get_param(const char *body, const char *key, char *out, size_t out_sz) {
    out[0] = '\0';
    if (!body || !key || !out_sz) return;
    size_t klen = strlen(key);
    const char *p = body;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t vlen = len - klen - 1;
            if (vlen >= out_sz) vlen = out_sz - 1;
            memcpy(out, p + klen + 1, vlen);
            out[vlen] = '\0';
            url_decode_in(out);
            return;
        }
        if (!amp) break;
        p = amp + 1;
    }
}

#define sb_cstr(sb, s) sb_append((sb), (s), strlen(s))

static void build_state_json(struct app_state *app, struct strbuf *sb) {
    refresh_net_status(app);
    refresh_sys_stats(app);

    struct saved_wifi saved[MAX_SAVED_WIFI];
    int sn = load_saved_wifi(saved, MAX_SAVED_WIFI);

    const char *bat_mode = "Discharging (Unplugged)";
    if (app->bat_status[0]) bat_mode = app->bat_status;

    sb_cstr(sb, "{");
    sb_printf(sb, "\"screen_on\":%d,\"active_tab\":%d,", app->drm.is_on ? 1 : 0, (int)app->page);
    sb_printf(sb, "\"scan_busy\":%d,\"conn_busy\":%d,\"dkr_busy\":%d,\"cmd_busy\":%d,",
              app->scan_fd >= 0, app->conn_fd >= 0, app->dkr_fd >= 0, app->cmd_fd >= 0);

    sb_cstr(sb, "\"status_line\":"); sb_json_str(sb, app->status_line);
    sb_cstr(sb, ",\"cmd_status\":"); sb_json_str(sb, app->cmd_status);

    /* Wi-Fi */
    sb_printf(sb, ",\"wifi\":{\"connected\":%d,\"disabled\":%d,\"usb_carrier\":%d,\"failover\":%d,\"ssid\":",
              app->is_connected ? 1 : 0, app->wifi_disabled ? 1 : 0,
              app->usb_carrier ? 1 : 0, app->usb_failover ? 1 : 0);
    sb_json_str(sb, app->connected_ssid);
    sb_cstr(sb, ",\"ip\":"); sb_json_str(sb, app->wlan_ip);
    sb_cstr(sb, ",\"lan_ip\":"); sb_json_str(sb, effective_lan_ip(app));
    char usb_ip[32];
    usb0_ip_or_default(usb_ip, sizeof(usb_ip));
    sb_cstr(sb, ",\"usb_ip\":"); sb_json_str(sb, usb_ip);
    sb_cstr(sb, ",\"saved\":[");
    for (int i = 0; i < sn; i++) {
        if (i > 0) sb_cstr(sb, ",");
        sb_json_str(sb, saved[i].ssid);
    }
    sb_cstr(sb, "],\"aps\":[");
    for (int i = 0; i < app->ap_count; i++) {
        if (i > 0) sb_cstr(sb, ",");
        sb_cstr(sb, "{\"ssid\":"); sb_json_str(sb, app->aps[i].ssid);
        sb_printf(sb, ",\"rssi\":%d,\"freq\":%d,\"secured\":%d}",
                  app->aps[i].rssi, app->aps[i].freq, app->aps[i].secured);
    }
    sb_cstr(sb, "]}");

    /* Battery */
    sb_printf(sb, ",\"bat\":{\"pct\":%d,\"status\":", app->bat_pct);
    sb_json_str(sb, app->bat_status);
    sb_cstr(sb, ",\"mode\":"); sb_json_str(sb, bat_mode);
    sb_printf(sb, ",\"mv\":%d,\"ma\":%d,\"avg_ma\":%d,\"temp_c\":%.1f,"
                  "\"usb_online\":%d,\"slate\":%d,\"full_cap\":%d,\"rechg\":%d,\"siop\":%d,"
                  "\"min\":%d,\"max\":%d}",
              app->bat_mv, app->bat_ma, app->bat_avg_ma, app->bat_temp_dc / 10.0,
              app->usb_online, app->bat_slate, app->bat_full_cap, app->bat_rechg, app->bat_siop,
              CHG_LIMIT_MIN, CHG_LIMIT_MAX);

    /* System & Storage */
    sb_cstr(sb, ",\"sys\":{\"host\":"); sb_json_str(sb, app->host_name);
    sb_cstr(sb, ",\"web_user\":"); sb_json_str(sb, app->web_user);
    sb_cstr(sb, ",\"kernel\":"); sb_json_str(sb, app->kern_rel);
    sb_cstr(sb, ",\"time\":"); sb_json_str(sb, app->time_str);
    sb_cstr(sb, ",\"load\":"); sb_json_str(sb, app->load_str);
    sb_printf(sb, ",\"uptime_s\":%ld,\"cores\":%d,"
                  "\"mem_used\":%lu,\"mem_tot\":%lu,\"mem_avail\":%lu,"
                  "\"fs_data_used\":%lu,\"fs_data_tot\":%lu,"
                  "\"fs_dkr_used\":%lu,\"fs_dkr_tot\":%lu,"
                  "\"fs_cache_used\":%lu,\"fs_cache_tot\":%lu,"
                  "\"fs_run_used\":%lu,\"fs_run_tot\":%lu,"
                  "\"fs_root_used\":%lu,\"fs_root_tot\":%lu,",
              app->uptime_s, app->cpu_cores,
              app->mem_used_mb, app->mem_total_mb, app->mem_avail_mb,
              app->fs_data_used, app->fs_data_tot,
              app->fs_dkr_used, app->fs_dkr_tot,
              app->fs_cache_used, app->fs_cache_tot,
              app->fs_run_used, app->fs_run_tot,
              app->fs_root_used, app->fs_root_tot);
    sb_cstr(sb, "\"therms\":[");
    for (int i = 0; i < app->therm_count; i++) {
        if (i > 0) sb_cstr(sb, ",");
        sb_cstr(sb, "{\"name\":"); sb_json_str(sb, app->therms[i].name);
        sb_printf(sb, ",\"c\":%.1f}", app->therms[i].temp_mc / 1000.0);
    }
    sb_cstr(sb, "]}");

    /* Docker */
    sb_printf(sb, ",\"docker\":{\"up\":%d,\"ver\":", app->docker_up);
    sb_json_str(sb, app->docker_ver);
    sb_cstr(sb, ",\"ctrs\":[");
    for (int i = 0; i < app->ctr_count; i++) {
        if (i > 0) sb_cstr(sb, ",");
        sb_cstr(sb, "{\"name\":"); sb_json_str(sb, app->ctrs[i].name);
        sb_cstr(sb, ",\"state\":"); sb_json_str(sb, app->ctrs[i].state);
        sb_cstr(sb, ",\"status\":"); sb_json_str(sb, app->ctrs[i].status);
        sb_cstr(sb, ",\"image\":"); sb_json_str(sb, app->ctrs[i].image);
        sb_cstr(sb, ",\"cpu\":"); sb_json_str(sb, app->ctrs[i].cpu);
        sb_cstr(sb, ",\"mem\":"); sb_json_str(sb, app->ctrs[i].mem);
        sb_printf(sb, ",\"port\":%d,\"port_up\":%d}", app->ctrs[i].host_port, app->ctrs[i].port_up);
    }
    sb_cstr(sb, "],\"imgs\":[");
    for (int i = 0; i < app->img_count; i++) {
        if (i > 0) sb_cstr(sb, ",");
        sb_cstr(sb, "{\"repo\":"); sb_json_str(sb, app->imgs[i].repo);
        sb_cstr(sb, ",\"id\":"); sb_json_str(sb, app->imgs[i].id);
        sb_cstr(sb, ",\"size\":"); sb_json_str(sb, app->imgs[i].size);
        sb_cstr(sb, "}");
    }
    sb_cstr(sb, "]}");

    /* Home Assistant */
    sb_printf(sb, ",\"ha\":{\"present\":%d,\"running\":%d,\"port_up\":%d,"
                  "\"has_token\":%d,\"token_err\":%d,\"status\":",
              app->ha_present, app->ha_running, app->ha_port_up,
              app->ha_has_token, app->ha_token_err);
    sb_json_str(sb, app->ha_status);
    sb_cstr(sb, ",\"cpu\":"); sb_json_str(sb, app->ha_cpu);
    sb_cstr(sb, ",\"mem\":"); sb_json_str(sb, app->ha_mem);
    sb_cstr(sb, ",\"cfg_size\":"); sb_json_str(sb, app->ha_cfg_size);
    sb_cstr(sb, ",\"ents\":[");
    for (int i = 0; i < app->ha_ent_count; i++) {
        const struct ha_entity *e = &app->ha_ents[i];
        if (i > 0) sb_cstr(sb, ",");
        sb_cstr(sb, "{\"id\":"); sb_json_str(sb, e->entity_id);
        sb_cstr(sb, ",\"name\":"); sb_json_str(sb, e->name);
        sb_cstr(sb, ",\"domain\":"); sb_json_str(sb, e->domain);
        sb_cstr(sb, ",\"state\":"); sb_json_str(sb, e->state);
        int ent_on = (strcmp(e->state, "on") == 0 || strcmp(e->state, "open") == 0 ||
                      strcmp(e->state, "playing") == 0 || strcmp(e->state, "home") == 0);
        sb_printf(sb, ",\"is_on\":%d,\"ctrl\":%d}", ent_on, e->controllable);
    }
    sb_cstr(sb, "]}}");
}

static const char WEB_HTML[] =
"<!doctype html><html lang='en'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>POCO F1 Linux 4-Page Dashboard</title><style>"
":root{--bg:#0b111e;--card:#151f32;--alt:#1c2942;--bdr:#2b3a55;--acc:#38bdf8;"
"--grn:#4ade80;--amb:#fbbf24;--red:#ef4444;--txt:#f1f5f9;--mut:#94a3b8}"
"*{box-sizing:border-box}body{margin:0;font-family:system-ui,-apple-system,sans-serif;"
"background:var(--bg);color:var(--txt);padding:14px;max-width:960px;margin:auto}"
".hdr{display:flex;flex-wrap:wrap;justify-content:space-between;align-items:center;gap:10px;margin-bottom:12px}"
".title h1{margin:0;font-size:20px}.title small{color:var(--mut)}"
".badges{display:flex;flex-wrap:wrap;gap:8px;align-items:center}"
".pill{padding:6px 12px;border-radius:10px;font-weight:700;font-size:13px;background:var(--alt);border:1px solid var(--bdr)}"
".pill.grn{background:#14532d;color:#bbf7d0;border-color:#22c55e}"
".pill.amb{background:#78350f;color:#fde68a;border-color:#f59e0b}"
".pill.blu{background:#1e3a8a;color:#bfdbfe;border-color:#3b82f6}"
".tabs{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;margin-bottom:14px}"
".tab{padding:11px 6px;border-radius:12px;border:1px solid var(--bdr);background:var(--alt);"
"color:var(--mut);font-weight:700;font-size:14px;cursor:pointer;text-align:center}"
".tab.act{background:#2563eb;color:#fff;border-color:var(--acc)}"
".subtabs{display:flex;gap:8px;margin-bottom:12px}.subtabs .tab{flex:1;padding:8px 10px;font-size:13px}"
".fld{display:block;width:100%;margin:4px 0 10px}"
".card{background:var(--card);border:1px solid var(--bdr);border-radius:14px;padding:14px;margin-bottom:12px}"
".card h2{margin:0 0 10px 0;font-size:15px;color:var(--acc);letter-spacing:.3px}"
".kv{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:6px 14px;font-size:14px}"
".row{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-top:10px}"
"button,a.btn{padding:9px 14px;border-radius:10px;border:none;font-weight:700;font-size:13px;"
"cursor:pointer;color:#fff;background:#334155;text-decoration:none;display:inline-block}"
"button.blu,a.btn.blu{background:#2563eb}button.grn{background:#16a34a}button.red{background:#dc2626}"
"button:disabled{opacity:.45;cursor:not-allowed}"
"input{background:var(--bg);color:var(--txt);border:1px solid var(--bdr);border-radius:10px;padding:9px 12px;font-size:14px}"
".list{display:flex;flex-direction:column;gap:8px}"
".item{display:flex;justify-content:space-between;align-items:center;gap:10px;padding:10px 12px;"
"border-radius:10px;background:var(--alt);border:1px solid var(--bdr)}"
".item.sel{border-color:var(--acc);background:#1d3557}"
".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(210px,1fr));gap:10px}"
".tile{background:var(--alt);border:1px solid var(--bdr);border-radius:12px;padding:12px;cursor:pointer}"
".tile.on{border-color:var(--grn);background:#16302b}"
".mut{color:var(--mut);font-size:13px}.grn-t{color:var(--grn)}.amb-t{color:var(--amb)}.red-t{color:var(--red)}"
"</style></head><body>"
"<div id='loginBox' style='display:none;max-width:420px;margin:48px auto'>"
"<div class='card' style='padding:20px'><h2 style='margin-bottom:4px'>POCO F1 LINUX DASHBOARD</h2>"
"<div class='mut' style='margin-bottom:14px'>Sign in to view stats and controls</div>"
"<form onsubmit='doLogin();return false'>"
"<label class='mut'>Username</label>"
"<input id='luser' class='fld' autocomplete='username' placeholder='Username'>"
"<label class='mut'>Password</label>"
"<input id='lpass' class='fld' type='password' autocomplete='current-password' placeholder='Password'>"
"<div id='lerr' class='red-t mut' style='min-height:18px;margin-bottom:8px'></div>"
"<button id='lbtn' class='blu' type='submit' style='width:100%'>Sign In</button>"
"</form></div>"
"<div id='loginLinks' style='display:flex;flex-wrap:wrap;gap:8px;justify-content:center;margin-top:12px'></div></div>"
"<div id='appBox' style='display:none'>"
"<div class='hdr'><div class='title'><h1>POCO F1 Linux Dashboard</h1>"
"<small id='sub'>POCO F1</small></div>"
"<div class='badges'><span id='batp' class='pill'>BAT --%</span>"
"<span id='wifip' class='pill'>OFFLINE</span>"
"<button id='scrbtn' onclick='act(\"screen_toggle\")'>Screen</button>"
"<button onclick='doLogout()'>Logout</button></div></div>"
"<div class='tabs'>"
"<button class='tab' onclick='setTab(0)' id='t0'>1 Wi-Fi</button>"
"<button class='tab' onclick='setTab(1)' id='t1'>2 Stats</button>"
"<button class='tab' onclick='setTab(2)' id='t2'>3 Docker</button>"
"<button class='tab' onclick='setTab(3)' id='t3'>4 Containers</button></div>"
"<div id='p0' class='page'></div>"
"<div id='p1' class='page' style='display:none'>"
"<div class='subtabs'>"
"<button class='tab act' id='st0' onclick='setStatsSub(0)'>Stats &amp; Sensors</button>"
"<button class='tab' id='st1' onclick='setStatsSub(1)'>Change Password</button></div>"
"<div id='p1s'></div>"
"<div id='p1p' style='display:none'><div class='card' style='max-width:480px'>"
"<h2>CHANGE DASHBOARD PASSWORD</h2>"
"<form onsubmit='doChgPass();return false'>"
"<label class='mut'>Current Password</label>"
"<input id='cpcur' class='fld' type='password' autocomplete='current-password' placeholder='Current password'>"
"<label class='mut'>Username</label>"
"<input id='cpuser' class='fld' autocomplete='username' placeholder='Username'>"
"<label class='mut'>New Password</label>"
"<input id='cpnew' class='fld' type='password' autocomplete='new-password' placeholder='New password (min 4 chars)'>"
"<label class='mut'>Confirm New Password</label>"
"<input id='cpconf' class='fld' type='password' autocomplete='new-password' placeholder='Confirm new password'>"
"<div id='cpmsg' class='mut' style='min-height:18px;margin-bottom:8px'></div>"
"<button id='cpbtn' class='grn' type='submit'>Save Password</button>"
"</form></div></div></div>"
"<div id='p2' class='page' style='display:none'></div><div id='p3' class='page' style='display:none'></div>"
"</div>"
"<script>"
"let curTab=parseInt(localStorage.getItem('poco_tab')||'1',10);if(isNaN(curTab)||curTab<0||curTab>3)curTab=1;"
"let statsSub=parseInt(localStorage.getItem('poco_stat_sub')||'0',10);if(statsSub!==1)statsSub=0;"
"let selSsid='';let lastD=null;let authed=false;let cpInit=false;"
"function esc(s){return String(s==null?'':s).replace(/[&<>\"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',\"'\":'&#39;'}[c]))}"
"function showLogin(msg){authed=false;document.getElementById('appBox').style.display='none';document.getElementById('loginBox').style.display='block';if(msg!=null)document.getElementById('lerr').textContent=msg;loadPubServices();}"
"async function loadPubServices(){const el=document.getElementById('loginLinks');if(!el)return;"
"try{const r=await fetch('/api/services');if(!r.ok)return;const j=await r.json();"
"const lan=j.lan_ip||(location.hostname&&location.hostname!=='172.16.42.1'&&location.hostname!=='10.42.0.2'?location.hostname:'');"
"const host=lan||location.hostname||'172.16.42.1';"
"const sv=(j.svcs&&j.svcs.length)?j.svcs:[];"
"if(!sv.length&&!authed){setTimeout(loadPubServices,1200);return;}"
"el.innerHTML=sv.map(s=>{const n=s.name==='homeassistant'?'Home Assistant':(s.name==='netpulse'?'NetPulse':s.name);"
"const tag=lan?('Open (LAN :'+s.port+')'):('Open (:'+s.port+')');"
"return `<a class='btn blu' style='flex:1 1 130px;text-align:center;padding:10px 12px' href='http://${esc(host)}:${s.port}'><div>${esc(n)}</div><div style='font-size:11px;font-weight:500;opacity:.9'>${tag}</div></a>`;"
"}).join('');}catch(e){}}"
"function showApp(){authed=true;document.getElementById('loginBox').style.display='none';document.getElementById('appBox').style.display='block';document.getElementById('lerr').textContent='';}"
"function setStatsSub(s){statsSub=s;localStorage.setItem('poco_stat_sub',s);"
"document.getElementById('st0').className='tab'+(s===0?' act':'');"
"document.getElementById('st1').className='tab'+(s===1?' act':'');"
"document.getElementById('p1s').style.display=s===0?'block':'none';"
"document.getElementById('p1p').style.display=s===1?'block':'none';"
"if(s===0&&lastD)render(lastD);}"
"function setTab(t){curTab=t;localStorage.setItem('poco_tab',t);"
"for(let i=0;i<4;i++){document.getElementById('t'+i).className='tab'+(i===t?' act':'');"
"document.getElementById('p'+i).style.display=i===t?'block':'none'}if(lastD)render(lastD)}"
"async function act(a,extra){"
"const p=new URLSearchParams(Object.assign({act:a},extra||{}));"
"const r=await fetch('/api/action',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:p});"
"if(r.status===401){showLogin('Session expired');return;}"
"setTimeout(()=>poll(true),250)}"
"async function doLogin(){const u=document.getElementById('luser').value.trim(),p=document.getElementById('lpass').value;"
"const btn=document.getElementById('lbtn'),err=document.getElementById('lerr');err.textContent='';btn.disabled=true;"
"try{const r=await fetch('/api/login',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams({user:u,pass:p})});"
"const j=await r.json();if(r.ok&&j.ok){document.getElementById('lpass').value='';cpInit=false;showApp();setTab(curTab);setStatsSub(statsSub);await poll(true);}"
"else{err.textContent=j.err||'Invalid credentials';}}catch(e){err.textContent='Connection error';}finally{btn.disabled=false;}}"
"async function doLogout(){try{await fetch('/api/logout',{method:'POST'});}catch(e){}lastD=null;cpInit=false;showLogin('');}"
"async function doChgPass(){const cur_pass=document.getElementById('cpcur').value,new_user=document.getElementById('cpuser').value.trim(),"
"new_pass=document.getElementById('cpnew').value,conf_pass=document.getElementById('cpconf').value;"
"const msg=document.getElementById('cpmsg'),btn=document.getElementById('cpbtn');msg.className='mut';msg.textContent='Saving...';btn.disabled=true;"
"try{const r=await fetch('/api/password',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams({cur_pass,new_user,new_pass,conf_pass})});"
"if(r.status===401){showLogin('Session expired');return;}const j=await r.json();"
"if(r.ok&&j.ok){msg.className='grn-t';msg.textContent='Saved! Updated login for '+(j.user||new_user);document.getElementById('cpcur').value='';document.getElementById('cpnew').value='';document.getElementById('cpconf').value='';poll(true);}"
"else{msg.className='red-t';msg.textContent=j.err||'Update failed';}}catch(e){msg.className='red-t';msg.textContent='Connection error';}finally{btn.disabled=false;}}"
"function pickAp(s){selSsid=s;const el=document.getElementById('wssid');if(el)el.value=s;if(lastD)render(lastD)}"
"function connWifi(){const s=document.getElementById('wssid').value.trim();"
"const p=document.getElementById('wpass').value;if(!s)return;act('wifi_connect',{ssid:s,pass:p})}"
"function render(d){lastD=d;"
"const bp=document.getElementById('batp');bp.textContent=d.bat.pct+'% '+(d.bat.status==='Not charging'?'BYP':(d.bat.status==='Charging'?'CHG':'BAT'));"
"bp.className='pill '+(d.bat.status==='Not charging'||d.bat.status==='Charging'?'grn':'amb');"
"const wp=document.getElementById('wifip');wp.textContent=d.wifi.connected?('CONNECTED '+d.wifi.ssid):(d.wifi.failover?('USB LAN '+(d.wifi.lan_ip||'192.168.1.5')):(d.wifi.disabled?'WIFI OFF':(d.conn_busy?'CONNECTING':'OFFLINE')));"
"wp.className='pill '+(d.wifi.connected||d.wifi.failover?'grn':(d.wifi.disabled?'amb':(d.conn_busy?'blu':'')));"
"document.getElementById('scrbtn').textContent='Screen: '+(d.screen_on?'ON':'OFF');"
"document.getElementById('sub').textContent=d.sys.host+' | '+d.sys.time+'';"
"if(!selSsid&&d.wifi.ssid)selSsid=d.wifi.ssid;"
"if(curTab===0){"
"let aps=d.wifi.aps.map(a=>`<div class='item ${selSsid===a.ssid?'sel':''}' onclick='pickAp(${JSON.stringify(a.ssid)})'>`+"
"`<div><b>${esc(a.ssid)}</b><div class='mut'>${a.freq>=5000?'5 GHz':'2.4 GHz'} · ${a.secured?'WPA/PSK':'OPEN'}</div></div>`+"
"`<span class='${a.rssi>-60?'grn-t':(a.rssi>-78?'amb-t':'mut')}'>${a.rssi} dBm</span></div>`).join('');"
"if(!aps)aps=\"<div class='mut'>No scan results cached yet. Click Search Wi-Fi.</div>\";"
"document.getElementById('p0').innerHTML="
"`<div class='card'><h2>WI-FI & USB NETWORK</h2><div class='kv'>"
"<div><b>Wi-Fi Status:</b> ${d.wifi.connected?('Connected ('+esc(d.wifi.ssid)+')'):(d.wifi.disabled?(d.wifi.failover?'OFF (USB LAN Active)':'OFF'):'Disconnected')}</div>"
"<div><b>LAN IP (${d.wifi.connected?'wlan0':'usb0'}):</b> ${esc(d.wifi.lan_ip||(d.wifi.connected?d.wifi.ip:'no IP'))}</div>"
"<div><b>usb0 Link:</b> <span class='${d.wifi.usb_carrier?'grn-t':'amb-t'}'>${d.wifi.usb_carrier?('UP · '+esc(d.wifi.usb_ip||'usb0')):'NO CARRIER (charge-only or unplugged)'}</span></div>"
"<div><b>Saved (last 2):</b> ${esc((d.wifi.saved||[]).join(', ')||'none')}</div>"
"</div><div class='mut' style='margin-top:8px'>${esc(d.status_line)}</div>"
"<div class='row'><button class='blu' onclick='act(\"wifi_scan\")' ${d.scan_busy||d.wifi.disabled?'disabled':''}>${d.scan_busy?'Scanning...':'Search Wi-Fi'}</button>"
"<button class='grn' onclick='act(\"wifi_auto\")' ${d.conn_busy?'disabled':''}>Auto-Connect Saved</button>"
"<button class='red' onclick='act(\"wifi_disconn\")' ${!d.wifi.connected&&!d.conn_busy?'disabled':''}>Disconnect</button>"
"${d.wifi.disabled?`<button class='grn' onclick='act(\"wifi_on\")' ${d.conn_busy?'disabled':''}>Turn On Wi-Fi</button>`:`<button class='red' onclick='act(\"wifi_off\")' ${d.conn_busy?'disabled':''}>Turn Off Wi-Fi (USB Mode)</button>`}"
"</div></div>"
"<div class='card'><h2>CONNECT NETWORK</h2><div class='row'>"
"<input id='wssid' placeholder='SSID' value='${esc(selSsid)}' style='flex:1;min-width:150px'>"
"<input id='wpass' type='password' placeholder='Password (blank if saved)' style='flex:1;min-width:180px'>"
"<button class='grn' onclick='connWifi()' ${d.conn_busy?'disabled':''}>${d.conn_busy?'Wait...':'Connect'}</button></div></div>"
"<div class='card'><h2>NEARBY NETWORKS (${d.wifi.aps.length})</h2><div class='list'>${aps}</div></div>`"
"}else if(curTab===1){"
"const s=d.sys,b=d.bat;"
"if(!cpInit&&s.web_user){document.getElementById('cpuser').value=s.web_user;cpInit=true;}"
"if(statsSub===0){document.getElementById('p1s').innerHTML="
"`<div class='card'><h2>BATTERY STATUS</h2><div class='kv'>"
"<div><b>Level:</b> ${b.pct}% (${esc(b.status)})</div><div><b>Mode:</b> <span class='grn-t'>${esc(b.mode)}</span></div>"
"<div><b>Voltage / Current:</b> ${b.mv} mV | ${b.ma} mA (avg ${b.avg_ma} mA)</div>"
"<div><b>Temp / USB:</b> ${b.temp_c.toFixed(1)} °C | USB ${b.usb_online?'ONLINE':'OFFLINE'}</div>"
"<div><b>Window:</b> ${b.min}-${b.max}%</div>"
"<div><b>Charge limit:</b> ${b.slate?'ON (100mA bypass)':'OFF (charging)'} | ${b.min}-${b.max}%</div></div></div>"
"<div class='card'><h2>SYSTEM & HARDWARE</h2><div class='kv'>"
"<div><b>Host / Kernel:</b> ${esc(s.host)} / ${esc(s.kernel)}</div>"
"<div><b>Time:</b> ${esc(s.time)}</div>"
"<div><b>Uptime:</b> ${Math.floor(s.uptime_s/3600)}h ${Math.floor((s.uptime_s%3600)/60)}m</div>"
"<div><b>CPU / Load:</b> ${s.cores} cores | ${esc(s.load)}</div>"
"<div><b>RAM:</b> ${s.mem_used} / ${s.mem_tot} MB (${s.mem_avail} MB free)</div>"
"<div><b>Last Action:</b> <span class='mut'>${esc(d.cmd_status||'Ready')}</span></div></div>"
"<div class='row'><button class='grn' onclick='act(\"ntp_sync\")' ${d.cmd_busy?'disabled':''}>Sync NTP</button>"
"<button onclick='act(\"dkr_refresh\")'>Refresh</button></div></div>"
"<div class='card'><h2>STORAGE & NETWORK</h2><div class='kv'>"
"<div><b>Data /var/lib/poco:</b> ${s.fs_data_tot?(s.fs_data_used/1024).toFixed(2)+' / '+(s.fs_data_tot/1024).toFixed(2)+' GB':'not mounted'}</div>"
"<div><b>Docker /var/lib/docker:</b> ${(s.fs_dkr_used/1024).toFixed(2)} / ${(s.fs_dkr_tot/1024).toFixed(2)} GB</div>"
"<div><b>Boot /var/lib/poco:</b> ${s.fs_cache_used} / ${s.fs_cache_tot} MB</div>"
"<div><b>RAM /run tmpfs:</b> ${s.fs_run_used} / ${s.fs_run_tot} MB</div>"
"<div><b>Network Mode:</b> ${d.wifi.connected?('Wi-Fi wlan0 ('+esc(d.wifi.ssid)+' '+esc(d.wifi.ip)+')'):(d.wifi.failover?('USB LAN ('+esc(d.wifi.lan_ip)+' via usb0)'):(d.wifi.disabled?'Wi-Fi OFF':'Disconnected'))}</div>"
"<div><b>USB (usb0):</b> ${esc(d.wifi.usb_ip||'usb0')} (${d.wifi.usb_carrier?'LINK UP':'NO CARRIER'})</div>"
"<div><b>Services:</b> HA :8123 (${d.ha.port_up?'UP':'DOWN'}) | NetPulse <a class='btn blu' style='padding:2px 8px;font-size:12px' href='http://${esc(d.wifi.lan_ip||d.wifi.ip||location.hostname||'192.168.1.5')}:3000' target='_blank'>:3000</a> | Web :80</div></div></div>"
"<div class='card'><h2>THERMAL SENSORS (${(s.therms||[]).length})</h2><div class='kv'>"
"${(s.therms||[]).map(t=>`<div><b>${esc(t.name)}:</b> <span class='${t.c>=60?'red-t':(t.c>=45?'amb-t':'grn-t')}'>${t.c.toFixed(1)} °C</span></div>`).join('')||'<div class=mut>No sensors</div>'}"
"</div></div>`}"
"}else if(curTab===2){"
"const k=d.docker;"
"let ctrs=k.ctrs.map(c=>`<div class='item'><div><b>${esc(c.name)}</b> <span class='${c.state==='running'?'grn-t':'amb-t'}'>[${esc(c.state)}]</span>"
"<div class='mut'>${esc(c.image)} · ${esc(c.status)} ${c.cpu?('· CPU '+esc(c.cpu)+' · MEM '+esc(c.mem)):''}</div></div>"
"<div class='row' style='margin:0'><button class='grn' onclick='act(\"dkr_start\",{name:${JSON.stringify(c.name)}})' ${d.cmd_busy?'disabled':''}>Start</button>"
"<button class='red' onclick='act(\"dkr_stop\",{name:${JSON.stringify(c.name)}})' ${d.cmd_busy?'disabled':''}>Stop</button>"
"<button class='blu' onclick='act(\"dkr_restart\",{name:${JSON.stringify(c.name)}})' ${d.cmd_busy?'disabled':''}>Restart</button></div></div>`).join('');"
"if(!ctrs)ctrs=\"<div class='mut'>No Docker containers found.</div>\";"
"let imgs=k.imgs.map(i=>`<div class='item'><div><b>${esc(i.repo)}</b>"
"${i.id?`<div class='mut'>ID: ${esc(i.id)}</div>`:''}</div>"
"<div class='row' style='margin:0'><span class='mut'>${esc(i.size)}</span>"
"<button class='red' onclick='act(\"dkr_rmi\",{ref:${JSON.stringify(i.repo.startsWith('<none>')&&i.id?i.id:i.repo)}})' ${d.cmd_busy?'disabled':''}>Delete</button>"
"</div></div>`).join('');"
"document.getElementById('p2').innerHTML="
"`<div class='card'><h2>DOCKER ENGINE</h2><div class='kv'>"
"<div><b>Engine:</b> ${k.up?esc(k.ver):'Offline'}</div>"
"<div><b>Disk /var/lib/docker:</b> ${d.sys.fs_dkr_used} / ${d.sys.fs_dkr_tot} MB</div>"
"<div><b>Action:</b> ${esc(d.cmd_status||'Ready')}</div></div>"
"<div class='row'><button class='blu' onclick='act(\"dkr_refresh\")'>Refresh</button></div></div>"
"<div class='card'><h2>CONTAINERS (${k.ctrs.length})</h2><div class='list'>${ctrs}</div></div>"
"<div class='card'><h2>PULLED IMAGES (${k.imgs.length})</h2><div class='list'>${imgs||'<div class=mut>None</div>'}</div></div>`"
"}else{"
"const k=d.docker,h=d.ha;"
"let cards=k.ctrs.map(c=>{"
"const up=c.name==='homeassistant'?'HOME ASSISTANT':c.name.toUpperCase();"
"const run=c.state==='running';"
"const hdr=run?(c.port?(c.port_up?`${up} ONLINE (:${c.port})`:`${up} STARTING (:${c.port})`):`${up} RUNNING`):`${up} STOPPED`;"
"const lanHost=d.wifi.lan_ip||d.wifi.ip||'192.168.1.5';"
"const lanUrl=c.port?('http://'+lanHost+':'+c.port):'';"
"const usbUrl=(c.port&&d.wifi.usb_ip&&location.hostname===d.wifi.usb_ip)?('http://'+d.wifi.usb_ip+':'+c.port):'';"
"let cfg='';"
"if(c.name==='homeassistant')cfg=`<div><b>Config (/var/lib/poco/homeassistant):</b> ${esc(h.cfg_size||'-')}</div>`;"
"else if(c.name==='netpulse')cfg=`<div><b>Data (/var/lib/poco/netpulse):</b> OpenWrt Monitor</div>`;"
"const actBtns=run"
"?`<button class='red' onclick='act(\"dkr_stop\",{name:${JSON.stringify(c.name)}})' ${d.cmd_busy?'disabled':''}>Stop</button>"
"<button class='blu' onclick='act(\"dkr_restart\",{name:${JSON.stringify(c.name)}})' ${d.cmd_busy?'disabled':''}>Restart</button>`"
":`<button class='grn' onclick='act(\"dkr_start\",{name:${JSON.stringify(c.name)}})' ${d.cmd_busy?'disabled':''}>Start</button>`;"
"return `<div class='card'><h2 class='${run?(c.port&&!c.port_up?'amb-t':'grn-t'):'red-t'}'>${esc(hdr)}</h2><div class='kv'>"
"<div><b>Status:</b> ${esc(c.status)}</div><div><b>CPU / RAM:</b> ${esc(c.cpu||'-')} | ${esc(c.mem||'-')}</div>"
"<div><b>Image:</b> ${esc(c.image)}</div>${cfg}</div>"
"<div class='row'>${lanUrl?`<a class='btn blu' href='${lanUrl}' target='_blank'>Open (${esc(lanHost)}:${c.port})</a>`:''}"
"${usbUrl?`<a class='btn blu' href='${usbUrl}' target='_blank'>Open (USB :${c.port})</a>`:''}"
"<button onclick='act(\"dkr_refresh\")'>Refresh</button>"
"<button class='blu' onclick='act(\"dkr_update\",{name:${JSON.stringify(c.name)}})' ${d.cmd_busy?'disabled':''}>Update</button>"
"${actBtns}"
"</div></div>`;"
"}).join('');"
"if(!cards)cards=\"<div class='card'><div class='mut'>No Docker containers found.</div></div>\";"
"document.getElementById('p3').innerHTML=`<div class='card' style='padding:10px 14px'><div class='kv'>"
"<div><b>Action:</b> <span class='${d.cmd_busy?'amb-t':'mut'}'>${esc(d.cmd_status||'Ready')}</span></div></div></div>`+cards;"
"}}"
"async function poll(force){if(!authed&&!force)return;try{const r=await fetch('/api/state');if(r.status===401){showLogin('');return;}if(r.ok){showApp();render(await r.json());}}catch(e){}}"
"setTab(curTab);setStatsSub(statsSub);poll(true);setInterval(()=>poll(false),2500);</script></body></html>";

/* ---------------- Web Dashboard Auth (SHA-256 + Session Cookie) ---------------- */

struct sha256_ctx {
    uint32_t h[8];
    uint64_t total_len;
    uint8_t buf[64];
    size_t buf_len;
};

static uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32 - n));
}

static void sha256_transform(struct sha256_ctx *c, const uint8_t b[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
               ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], bb = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & bb) ^ (a & cc) ^ (bb & cc);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = bb; bb = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += bb; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_init(struct sha256_ctx *c) {
    c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u; c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu; c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
    c->total_len = 0;
    c->buf_len = 0;
}

static void sha256_update(struct sha256_ctx *c, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    c->total_len += (uint64_t)len;
    while (len > 0) {
        size_t take = 64 - c->buf_len;
        if (take > len) take = len;
        memcpy(c->buf + c->buf_len, p, take);
        c->buf_len += take;
        p += take;
        len -= take;
        if (c->buf_len == 64) {
            sha256_transform(c, c->buf);
            c->buf_len = 0;
        }
    }
}

static void sha256_final(struct sha256_ctx *c, uint8_t out[32]) {
    uint64_t bits = c->total_len * 8ULL;
    c->buf[c->buf_len++] = 0x80;
    if (c->buf_len > 56) {
        while (c->buf_len < 64) c->buf[c->buf_len++] = 0;
        sha256_transform(c, c->buf);
        c->buf_len = 0;
    }
    while (c->buf_len < 56) c->buf[c->buf_len++] = 0;
    for (int i = 0; i < 8; i++) c->buf[56 + i] = (uint8_t)(bits >> ((7 - i) * 8));
    sha256_transform(c, c->buf);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->h[i]);
    }
}

static void rand_hex(char *out, size_t n_bytes) {
    static const char hx[] = "0123456789abcdef";
    uint8_t buf[64];
    if (n_bytes > sizeof(buf)) n_bytes = sizeof(buf);
    size_t got = 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        while (got < n_bytes) {
            ssize_t r = read(fd, buf + got, n_bytes - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        close(fd);
    }
    if (got < n_bytes) {
        uint64_t s = now_ms() ^ ((uint64_t)getpid() << 16) ^ 0x9e3779b97f4a7c15ULL;
        for (size_t i = got; i < n_bytes; i++) {
            s ^= s >> 12; s ^= s << 25; s ^= s >> 27;
            buf[i] = (uint8_t)((s * 0x2545F4914F6CDD1DULL) >> 56);
        }
    }
    for (size_t i = 0; i < n_bytes; i++) {
        out[i * 2] = hx[(buf[i] >> 4) & 0xf];
        out[i * 2 + 1] = hx[buf[i] & 0xf];
    }
    out[n_bytes * 2] = '\0';
}

static void hash_password(const char *salt, const char *pass, char out_hex[65]) {
    static const char hx[] = "0123456789abcdef";
    struct sha256_ctx ctx;
    uint8_t dig[32];
    sha256_init(&ctx);
    sha256_update(&ctx, salt, strlen(salt));
    sha256_update(&ctx, ":", 1);
    sha256_update(&ctx, pass, strlen(pass));
    sha256_final(&ctx, dig);
    for (int r = 0; r < 2048; r++) {
        sha256_init(&ctx);
        sha256_update(&ctx, dig, sizeof(dig));
        sha256_final(&ctx, dig);
    }
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2] = hx[(dig[i] >> 4) & 0xf];
        out_hex[i * 2 + 1] = hx[dig[i] & 0xf];
    }
    out_hex[64] = '\0';
}

static int ct_eq_hex64(const char *a, const char *b) {
    if (strlen(a) != 64 || strlen(b) != 64) return 0;
    unsigned char diff = 0;
    for (int i = 0; i < 64; i++) diff |= (unsigned char)a[i] ^ (unsigned char)b[i];
    return diff == 0;
}

static int verify_web_password(const struct app_state *app, const char *pass) {
    char cand[65];
    hash_password(app->web_salt, pass ? pass : "", cand);
    int ok = ct_eq_hex64(cand, app->web_hash);
    memset(cand, 0, sizeof(cand));
    return ok;
}

static int write_auth_atomic(const char *path, const struct app_state *app) {
    char tmp[256], body[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int len = snprintf(body, sizeof(body), "user=%s\nsalt=%s\nhash=%s\n",
                       app->web_user, app->web_salt, app->web_hash);
    if (len <= 0 || len >= (int)sizeof(body)) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    ssize_t w = write(fd, body, (size_t)len);
    int ok = (w == (ssize_t)len && fsync(fd) == 0);
    fchmod(fd, 0600);
    close(fd);
    memset(body, 0, sizeof(body));
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    chmod(path, 0600);
    return 0;
}

static int save_web_auth(const struct app_state *app) {
    if (write_auth_atomic(WEB_AUTH_FILE, app) == 0) {
        if (access(WEB_AUTH_FALLBACK, F_OK) == 0) write_auth_atomic(WEB_AUTH_FALLBACK, app);
        return 0;
    }
    return write_auth_atomic(WEB_AUTH_FALLBACK, app);
}

static int load_web_auth_from(const char *path, struct app_state *app) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    char u[32] = {0}, s[33] = {0}, h[65] = {0};
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (strncmp(line, "user=", 5) == 0) snprintf(u, sizeof(u), "%.31s", line + 5);
        else if (strncmp(line, "salt=", 5) == 0) snprintf(s, sizeof(s), "%.32s", line + 5);
        else if (strncmp(line, "hash=", 5) == 0) snprintf(h, sizeof(h), "%.64s", line + 5);
    }
    fclose(f);
    if (!is_safe_ident(u, sizeof(u) - 1) || strlen(s) < 16 || strlen(h) != 64) return -1;
    for (int i = 0; i < 64; i++) {
        if (!isxdigit((unsigned char)h[i])) return -1;
    }
    snprintf(app->web_user, sizeof(app->web_user), "%s", u);
    snprintf(app->web_salt, sizeof(app->web_salt), "%s", s);
    snprintf(app->web_hash, sizeof(app->web_hash), "%s", h);
    return 0;
}

static void load_or_init_web_auth(struct app_state *app) {
    if (load_web_auth_from(WEB_AUTH_FILE, app) == 0) return;
    if (load_web_auth_from(WEB_AUTH_FALLBACK, app) == 0) return;
    snprintf(app->web_user, sizeof(app->web_user), "admin");
    rand_hex(app->web_salt, 16);
    char initial[33];
    rand_hex(initial, 16);
    hash_password(app->web_salt, initial, app->web_hash);
    if (save_web_auth(app) == 0) {
        int fd = open("/var/lib/poco/initial-web-password", O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            dprintf(fd, "%s\n", initial);
            close(fd);
        }
    }
    memset(initial, 0, sizeof(initial));
}

static int web_extract_sid(const char *hdr_start, const char *hdr_end, char sid_out[65]) {
    sid_out[0] = '\0';
    const char *p = strchr(hdr_start, '\n');
    while (p && p < hdr_end) {
        const char *ln = p + 1;
        const char *eol = memchr(ln, '\n', (size_t)(hdr_end - ln));
        size_t llen = eol ? (size_t)(eol - ln) : (size_t)(hdr_end - ln);
        if (llen > 7 && strncasecmp(ln, "Cookie:", 7) == 0) {
            const char *v = ln + 7;
            const char *vend = ln + llen;
            while (v < vend) {
                while (v < vend && (*v == ' ' || *v == '\t' || *v == ';')) v++;
                if ((size_t)(vend - v) >= 9 && strncmp(v, "poco_sid=", 9) == 0) {
                    v += 9;
                    size_t k = 0;
                    while (v + k < vend && k < 64 && isxdigit((unsigned char)v[k])) k++;
                    if (k == 64 && (v + k == vend || v[k] == ';' || v[k] == '\r' ||
                                    v[k] == '\n' || v[k] == ' ')) {
                        memcpy(sid_out, v, 64);
                        sid_out[64] = '\0';
                        return 1;
                    }
                }
                const char *sc = memchr(v, ';', (size_t)(vend - v));
                if (!sc) break;
                v = sc + 1;
            }
        }
        if (!eol) break;
        p = eol;
    }
    return 0;
}

static int web_find_session(struct app_state *app, const char *hdr_start, const char *hdr_end, uint64_t tnow) {
    char sid[65];
    if (!web_extract_sid(hdr_start, hdr_end, sid)) return -1;
    for (int i = 0; i < MAX_WEB_SESSIONS; i++) {
        if (app->web_sessions[i].sid[0] != '\0' && tnow < app->web_sessions[i].exp_ms) {
            if (ct_eq_hex64(sid, app->web_sessions[i].sid)) {
                app->web_sessions[i].exp_ms = tnow + WEB_SESSION_TTL_MS;
                return i;
            }
        }
    }
    return -1;
}

static void web_issue_session(struct app_state *app, uint64_t tnow, char sid_out[65]) {
    int slot = -1;
    uint64_t oldest_exp = UINT64_MAX;
    int oldest_idx = 0;
    for (int i = 0; i < MAX_WEB_SESSIONS; i++) {
        if (app->web_sessions[i].sid[0] == '\0' || tnow >= app->web_sessions[i].exp_ms) {
            slot = i;
            break;
        }
        if (app->web_sessions[i].exp_ms < oldest_exp) {
            oldest_exp = app->web_sessions[i].exp_ms;
            oldest_idx = i;
        }
    }
    if (slot < 0) slot = oldest_idx;
    rand_hex(sid_out, 32);
    memcpy(app->web_sessions[slot].sid, sid_out, 65);
    app->web_sessions[slot].exp_ms = tnow + WEB_SESSION_TTL_MS;
}

static int web_listen_init(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void web_close_client(struct web_client *c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->rx_len = 0;
    free(c->tx);
    c->tx = NULL;
    c->tx_len = 0;
    c->tx_off = 0;
}

static void web_send_resp_ex(struct web_client *c, const char *status, const char *ctype,
                             const char *extra_hdr, const char *body, size_t body_len) {
    char hdr[640];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                        "%sCache-Control: no-store\r\nConnection: close\r\n\r\n",
                        status, ctype, body_len, extra_hdr ? extra_hdr : "");
    if (hlen < 0) hlen = 0;
    if ((size_t)hlen >= sizeof(hdr)) hlen = (int)sizeof(hdr) - 1;
    c->tx = malloc((size_t)hlen + body_len + 1);
    if (!c->tx) { web_close_client(c); return; }
    memcpy(c->tx, hdr, (size_t)hlen);
    if (body && body_len > 0) memcpy(c->tx + hlen, body, body_len);
    c->tx_len = (size_t)hlen + body_len;
    c->tx_off = 0;
}

static void web_send_resp(struct web_client *c, const char *status, const char *ctype,
                          const char *body, size_t body_len) {
    web_send_resp_ex(c, status, ctype, "", body, body_len);
}

static void web_send_str(struct web_client *c, const char *status, const char *ctype, const char *s) {
    web_send_resp_ex(c, status, ctype, "", s, strlen(s));
}

static void handle_web_request(struct app_state *app, struct web_client *c, uint64_t tnow) {
    c->rx[c->rx_len] = '\0';
    char *hdr_end = strstr(c->rx, "\r\n\r\n");
    if (!hdr_end) return;

    char method[16] = {0}, path[256] = {0};
    sscanf(c->rx, "%15s %255s", method, path);
    char *q = strchr(path, '?');
    if (q) *q = '\0';

    const char *body = hdr_end + 4;
    if (strcmp(method, "GET") == 0 && (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)) {
        web_send_resp(c, "200 OK", "text/html; charset=utf-8", WEB_HTML, sizeof(WEB_HTML) - 1);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/login") == 0) {
        if (app->web_lock_until_ms > tnow) {
            web_send_str(c, "429 Too Many Requests", "application/json",
                         "{\"ok\":0,\"err\":\"Too many failed attempts, wait 15s\"}");
            return;
        }
        char user[32] = {0}, pass[128] = {0};
        form_get_param(body, "user", user, sizeof(user));
        form_get_param(body, "pass", pass, sizeof(pass));
        int ok = (strcmp(user, app->web_user) == 0 && verify_web_password(app, pass));
        memset(pass, 0, sizeof(pass));
        if (!ok) {
            app->web_fail_count++;
            if (app->web_fail_count >= 5) app->web_lock_until_ms = tnow + 15000ULL;
            web_send_str(c, "401 Unauthorized", "application/json",
                         "{\"ok\":0,\"err\":\"Invalid username or password\"}");
            return;
        }
        app->web_fail_count = 0;
        app->web_lock_until_ms = 0;
        char sid[65], cookie[160], resp[96];
        web_issue_session(app, tnow, sid);
        snprintf(cookie, sizeof(cookie),
                 "Set-Cookie: poco_sid=%s; Path=/; HttpOnly; SameSite=Lax\r\n", sid);
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":1,\"user\":\"%s\"}", app->web_user);
        web_send_resp_ex(c, "200 OK", "application/json", cookie, resp, (size_t)rlen);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/logout") == 0) {
        int sidx = web_find_session(app, c->rx, hdr_end, tnow);
        if (sidx >= 0) memset(&app->web_sessions[sidx], 0, sizeof(app->web_sessions[sidx]));
        web_send_resp_ex(c, "200 OK", "application/json",
                         "Set-Cookie: poco_sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax\r\n",
                         "{\"ok\":1}", 8);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/usb_mode") == 0) {
        refresh_net_status(app);
        int failover = (!app->is_connected && app->usb_failover && app->usb_carrier) ? 1 : 0;
        char buf[192];
        int blen = snprintf(buf, sizeof(buf),
                            "{\"failover\":%d,\"wlan_up\":%d,\"wifi_disabled\":%d,\"usb_carrier\":%d,\"lan_ip\":\"%s\"}",
                            failover, app->is_connected ? 1 : 0, app->wifi_disabled ? 1 : 0,
                            app->usb_carrier ? 1 : 0, app->lan_ip_saved);
        web_send_resp(c, "200 OK", "application/json", buf, (size_t)blen);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/services") == 0) {
        refresh_net_status(app);
        if (app->dkr_fd < 0 && (tnow - app->last_dkr_poll_ms >= 5000ULL)) {
            app->last_dkr_poll_ms = tnow;
            start_dkr_poll(app);
        }
        struct strbuf sb = {0};
        sb_cstr(&sb, "{\"lan_ip\":");
        sb_json_str(&sb, effective_lan_ip(app));
        sb_cstr(&sb, ",\"svcs\":[");
        int first = 1;
        for (int i = 0; i < app->ctr_count; i++) {
            if (app->ctrs[i].host_port <= 0) continue;
            if (!first) sb_cstr(&sb, ",");
            first = 0;
            sb_cstr(&sb, "{\"name\":");
            sb_json_str(&sb, app->ctrs[i].name);
            sb_cstr(&sb, ",\"state\":");
            sb_json_str(&sb, app->ctrs[i].state);
            sb_printf(&sb, ",\"port\":%d,\"up\":%d}", app->ctrs[i].host_port, app->ctrs[i].port_up);
        }
        sb_cstr(&sb, "]}");
        if (sb.data) {
            web_send_resp(c, "200 OK", "application/json; charset=utf-8", sb.data, sb.len);
            free(sb.data);
        } else {
            web_send_str(c, "500 Internal Server Error", "text/plain", "oom");
        }
        return;
    }

    int authed_slot = web_find_session(app, c->rx, hdr_end, tnow);
    if (strncmp(path, "/api/", 5) == 0 && authed_slot < 0) {
        web_send_str(c, "401 Unauthorized", "application/json",
                     "{\"ok\":0,\"err\":\"auth_required\"}");
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/password") == 0) {
        char cur_pass[128] = {0}, new_user[32] = {0}, new_pass[128] = {0}, conf_pass[128] = {0};
        form_get_param(body, "cur_pass", cur_pass, sizeof(cur_pass));
        form_get_param(body, "new_user", new_user, sizeof(new_user));
        form_get_param(body, "new_pass", new_pass, sizeof(new_pass));
        form_get_param(body, "conf_pass", conf_pass, sizeof(conf_pass));
        int cur_ok = verify_web_password(app, cur_pass);
        memset(cur_pass, 0, sizeof(cur_pass));
        if (!cur_ok) {
            memset(new_pass, 0, sizeof(new_pass));
            memset(conf_pass, 0, sizeof(conf_pass));
            web_send_str(c, "403 Forbidden", "application/json",
                         "{\"ok\":0,\"err\":\"Current password is incorrect\"}");
            return;
        }
        if (new_user[0] != '\0' && !is_safe_ident(new_user, sizeof(new_user) - 1)) {
            memset(new_pass, 0, sizeof(new_pass));
            memset(conf_pass, 0, sizeof(conf_pass));
            web_send_str(c, "400 Bad Request", "application/json",
                         "{\"ok\":0,\"err\":\"Username: use A-Za-z0-9_.- only\"}");
            return;
        }
        if (strlen(new_pass) < 4 || strlen(new_pass) > 64) {
            memset(new_pass, 0, sizeof(new_pass));
            memset(conf_pass, 0, sizeof(conf_pass));
            web_send_str(c, "400 Bad Request", "application/json",
                         "{\"ok\":0,\"err\":\"New password must be 4-64 characters\"}");
            return;
        }
        if (strcmp(new_pass, conf_pass) != 0) {
            memset(new_pass, 0, sizeof(new_pass));
            memset(conf_pass, 0, sizeof(conf_pass));
            web_send_str(c, "400 Bad Request", "application/json",
                         "{\"ok\":0,\"err\":\"New passwords do not match\"}");
            return;
        }
        if (new_user[0] != '\0') snprintf(app->web_user, sizeof(app->web_user), "%s", new_user);
        rand_hex(app->web_salt, 16);
        hash_password(app->web_salt, new_pass, app->web_hash);
        memset(new_pass, 0, sizeof(new_pass));
        memset(conf_pass, 0, sizeof(conf_pass));
        if (save_web_auth(app) != 0) {
            web_send_str(c, "500 Internal Server Error", "application/json",
                         "{\"ok\":0,\"err\":\"Failed to save credentials\"}");
            return;
        }
        for (int i = 0; i < MAX_WEB_SESSIONS; i++) {
            if (i != authed_slot) memset(&app->web_sessions[i], 0, sizeof(app->web_sessions[i]));
        }
        char resp[96];
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":1,\"user\":\"%s\"}", app->web_user);
        web_send_resp(c, "200 OK", "application/json", resp, (size_t)rlen);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/state") == 0) {
        app->last_web_poll_ms = tnow;
        if (app->dkr_fd < 0 && (tnow - app->last_dkr_poll_ms >= 3500ULL)) {
            app->last_dkr_poll_ms = tnow;
            start_dkr_poll(app);
        }
        struct strbuf sb = {0};
        build_state_json(app, &sb);
        if (sb.data) {
            web_send_resp(c, "200 OK", "application/json; charset=utf-8", sb.data, sb.len);
            free(sb.data);
        } else {
            web_send_resp(c, "500 Internal Server Error", "text/plain", "oom", 3);
        }
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/action") == 0) {
        char act[32] = {0};
        form_get_param(body, "act", act, sizeof(act));

        if (strcmp(act, "wifi_scan") == 0) {
            start_scan(app);
        } else if (strcmp(act, "wifi_disconn") == 0) {
            app->user_disconnected = 1;
            do_disconnect(app);
        } else if (strcmp(act, "wifi_off") == 0) {
            set_wifi_radio(app, 0, 1);
        } else if (strcmp(act, "wifi_on") == 0) {
            set_wifi_radio(app, 1, 0);
            start_autoconnect(app);
        } else if (strcmp(act, "wifi_auto") == 0) {
            app->user_disconnected = 0;
            start_autoconnect(app);
        } else if (strcmp(act, "wifi_connect") == 0) {
            char ssid[MAX_SSID] = {0}, pass[MAX_PASS] = {0};
            form_get_param(body, "ssid", ssid, sizeof(ssid));
            form_get_param(body, "pass", pass, sizeof(pass));
            if (ssid[0] != '\0') {
                snprintf(app->selected_ssid, sizeof(app->selected_ssid), "%s", ssid);
                snprintf(app->password, sizeof(app->password), "%s", pass);
                app->pass_len = (int)strlen(app->password);
                app->selected_secured = (app->pass_len > 0) ? 1 : 0;
                for (int i = 0; i < app->ap_count; i++) {
                    if (strcmp(app->aps[i].ssid, ssid) == 0) {
                        app->selected_ap = i;
                        app->selected_secured = app->aps[i].secured;
                        break;
                    }
                }
                start_connect(app);
            }
        } else if (strcmp(act, "screen_toggle") == 0) {
            if (app->drm.is_on) {
                set_display(&app->drm, 0);
            } else {
                refresh_net_status(app);
                refresh_sys_stats(app);
                render_ui(app);
                set_display(&app->drm, 1);
                app->last_activity_ms = tnow;
            }
        } else if (strcmp(act, "ntp_sync") == 0) {
            start_cmd(app, "Syncing NTP time",
                      "ntpd -n -q -p time.cloudflare.com -p time.google.com -p pool.ntp.org 2>&1 "
                      "&& touch /tmp/.ntp_synced && date '+OK %Y-%m-%d %H:%M %Z' || echo 'ERR NTP failed'");
        } else if (strcmp(act, "dkr_refresh") == 0) {
            if (app->cmd_fd < 0) app->cmd_status[0] = '\0';
            start_dkr_poll(app);
        } else if ((strcmp(act, "dkr_start") == 0 || strcmp(act, "dkr_stop") == 0 ||
                    strcmp(act, "dkr_restart") == 0 || strcmp(act, "dkr_update") == 0) && app->cmd_fd < 0) {
            char cname[64] = {0};
            form_get_param(body, "name", cname, sizeof(cname));
            if (is_safe_ident(cname, sizeof(cname) - 1)) {
                char cmd[320];
                if (strcmp(act, "dkr_start") == 0) {
                    snprintf(cmd, sizeof(cmd), "docker start '%s' 2>&1 && echo 'Started %s'", cname, cname);
                    start_cmd(app, "Starting container", cmd);
                } else if (strcmp(act, "dkr_stop") == 0) {
                    snprintf(cmd, sizeof(cmd), "docker stop -t 5 '%s' 2>&1 && echo 'Stopped %s'", cname, cname);
                    start_cmd(app, "Stopping container", cmd);
                } else if (strcmp(act, "dkr_restart") == 0) {
                    snprintf(cmd, sizeof(cmd), "docker restart -t 5 '%s' 2>&1 && echo 'Restarted %s'", cname, cname);
                    start_cmd(app, "Restarting container", cmd);
                } else {
                    char lbl[96];
                    snprintf(lbl, sizeof(lbl), "Updating %s", cname);
                    snprintf(cmd, sizeof(cmd),
                             "IMG=$(docker inspect --format '{{.Config.Image}}' '%s' 2>/dev/null); "
                             "[ -n \"$IMG\" ] || { echo 'Container %s not found'; exit 1; }; "
                             "case \"$IMG\" in netpulse:*) echo \"Local ARM64 build ($IMG)\";; *) docker pull \"$IMG\" 2>&1;; esac",
                             cname, cname);
                    start_cmd(app, lbl, cmd);
                }
            }
        } else if (strcmp(act, "dkr_rmi") == 0 && app->cmd_fd < 0) {
            char iref[128] = {0};
            form_get_param(body, "ref", iref, sizeof(iref));
            if (is_safe_docker_ref(iref, sizeof(iref) - 1)) {
                char cmd[256];
                snprintf(cmd, sizeof(cmd), "docker rmi -- '%s' 2>&1", iref);
                start_cmd(app, "Deleting image", cmd);
            }
        } else if (strcmp(act, "ha_restart") == 0 && app->cmd_fd < 0) {
            start_cmd(app, "Restarting Home Assistant",
                      "docker restart -t 10 homeassistant 2>&1 && echo 'Home Assistant restarted'");
        } else if (strcmp(act, "ha_start") == 0 && app->cmd_fd < 0) {
            start_cmd(app, "Starting Home Assistant",
                      "docker start homeassistant 2>&1 && echo 'Home Assistant started'");
        } else if (strcmp(act, "ha_toggle") == 0 && app->cmd_fd < 0) {
            char eid[96] = {0}, dom[32] = {0};
            form_get_param(body, "entity_id", eid, sizeof(eid));
            form_get_param(body, "domain", dom, sizeof(dom));
            if (is_safe_ident(eid, sizeof(eid) - 1) && is_safe_ident(dom, sizeof(dom) - 1)) {
                char cmd[512];
                snprintf(cmd, sizeof(cmd),
                         "TOK=$(tr -d '\\r\\n ' </var/lib/poco/ha_token 2>/dev/null || "
                         "tr -d '\\r\\n ' </var/lib/poco/ha_token 2>/dev/null || "
                         "tr -d '\\r\\n ' </var/lib/poco/homeassistant/ui_token 2>/dev/null || "
                         "tr -d '\\r\\n ' </var/lib/poco/homeassistant/ui_token 2>/dev/null); "
                         "curl -sf --max-time 4 -X POST -H \"Authorization: Bearer $TOK\" "
                         "-H 'Content-Type: application/json' -d '{\"entity_id\":\"%s\"}' "
                         "http://127.0.0.1:8123/api/services/%s/toggle >/dev/null && echo 'Toggled %s'",
                         eid, dom, eid);
                start_cmd(app, "Toggling device", cmd);
            }
        }
        web_send_resp(c, "200 OK", "application/json", "{\"ok\":1}", 8);
        return;
    }

    web_send_resp(c, "404 Not Found", "text/plain", "Not Found", 9);
}

static void web_accept_fd(int lfd, struct web_client *web_clients, uint64_t tnow) {
    if (lfd < 0) return;
    for (;;) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) break;
        fcntl(cfd, F_SETFL, O_NONBLOCK);
        fcntl(cfd, F_SETFD, FD_CLOEXEC);
        int slot = -1;
        for (int i = 0; i < MAX_WEB_CLIENTS; i++) {
            if (web_clients[i].fd < 0) { slot = i; break; }
        }
        if (slot < 0) {
            close(cfd);
        } else {
            web_clients[slot].fd = cfd;
            web_clients[slot].rx_len = 0;
            web_clients[slot].tx = NULL;
            web_clients[slot].tx_len = 0;
            web_clients[slot].tx_off = 0;
            web_clients[slot].accept_ms = tnow;
        }
    }
}

/* ---------------- Main Event Loop ---------------- */

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stderr, NULL, _IOLBF, 0);
    
    tzset();
    struct app_state app;
    memset(&app, 0, sizeof(app));
    app.idle_timeout_ms = 10000;
    app.scan_fd = -1;
    app.conn_fd = -1;
    app.dkr_fd = -1;
    app.cmd_fd = -1;
    app.touch_fd = -1;
    app.web_listen_fd = -1;
    app.web_alt_fd = -1;
    app.selected_ap = -1;
    app.selected_ctr = -1;
    app.active_slot = -1;
    app.bat_pct = -1;
    app.page = PAGE_OVERVIEW;
    load_last_lan_ip(&app);
    snprintf(app.status_line, sizeof(app.status_line), "Ready - tap Search to scan Wi-Fi");

    if (init_drm(&app.drm) < 0) {
        fprintf(stderr, "DRM unavailable, starting web dashboard only\n");
        memset(&app.drm, 0, sizeof(app.drm));
        app.drm.fd = -1;
    }

    int start_off = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--off") == 0) {
            set_display(&app.drm, 0);
            return 0;
        } else if (strcmp(argv[i], "--on") == 0) {
            render_ui(&app);
            set_display(&app.drm, 1);
            return 0;
        } else if (strcmp(argv[i], "--start-off") == 0) {
            start_off = 1;
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s > 0) app.idle_timeout_ms = (uint64_t)s * 1000ULL;
        }
    }

    refresh_net_status(&app);
    render_ui(&app);
    set_display(&app.drm, 1);
    app.last_activity_ms = now_ms();
    app.last_net_poll_ms = app.last_activity_ms;
    if (start_off) {
        usleep(100000);
        set_display(&app.drm, 0);
    }

    int ev_fds[16];
    int n_ev = 0;
    for (int i = 0; app.drm.backbuf && i < 16; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            if (app.touch_fd < 0 && is_touch_device(fd, &app.abs_x, &app.abs_y)) {
                app.touch_fd = fd;
                fprintf(stderr, "poco_display: touchscreen %s X=%d..%d Y=%d..%d\n",
                        path, app.abs_x.minimum, app.abs_x.maximum,
                        app.abs_y.minimum, app.abs_y.maximum);
            }
            ev_fds[n_ev++] = fd;
        }
    }

    if (access(WIFI_DISABLED_FLAG, F_OK) == 0) {
        int usb_ready = 0;
        int alpine_usb = is_alpine_usb_subnet();
        for (int i = 0; alpine_usb && i < 6; i++) {
            if (read_usb0_carrier() &&
                run_sh_wait("ping -c 1 -W 1 -I usb0 10.42.0.1 >/dev/null 2>&1") == 0) {
                usb_ready = 1;
                break;
            }
            sleep(1);
        }
        if (usb_ready) {
            set_wifi_radio(&app, 0, 0);
        } else {
            unlink(WIFI_DISABLED_FLAG);
            start_autoconnect(&app);
        }
    } else {
        start_autoconnect(&app);
    }
    start_dkr_poll(&app);
    load_or_init_web_auth(&app);

    struct web_client web_clients[MAX_WEB_CLIENTS];
    for (int i = 0; i < MAX_WEB_CLIENTS; i++) {
        memset(&web_clients[i], 0, sizeof(web_clients[i]));
        web_clients[i].fd = -1;
    }
    app.web_listen_fd = web_listen_init(WEB_PORT);
    app.web_alt_fd = web_listen_init(WEB_ALT_PORT);
    if (app.web_listen_fd >= 0 || app.web_alt_fd >= 0) {
        fprintf(stderr, "poco_display: web dashboard on :%d (alt :%d)\n", WEB_PORT, WEB_ALT_PORT);
    }

    while (1) {
        struct pollfd pfds[48];
        int nfds = 0;

        for (int i = 0; i < n_ev; i++) {
            pfds[nfds].fd = ev_fds[i];
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        int scan_pidx = -1, conn_pidx = -1, dkr_pidx = -1, cmd_pidx = -1, web_lidx = -1, web_aidx = -1;
        int web_pidx[MAX_WEB_CLIENTS];
        for (int i = 0; i < MAX_WEB_CLIENTS; i++) web_pidx[i] = -1;

        if (app.scan_fd >= 0) {
            scan_pidx = nfds;
            pfds[nfds].fd = app.scan_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        if (app.conn_fd >= 0) {
            conn_pidx = nfds;
            pfds[nfds].fd = app.conn_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        if (app.dkr_fd >= 0) {
            dkr_pidx = nfds;
            pfds[nfds].fd = app.dkr_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        if (app.cmd_fd >= 0) {
            cmd_pidx = nfds;
            pfds[nfds].fd = app.cmd_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        if (app.web_listen_fd >= 0) {
            web_lidx = nfds;
            pfds[nfds].fd = app.web_listen_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        if (app.web_alt_fd >= 0) {
            web_aidx = nfds;
            pfds[nfds].fd = app.web_alt_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        for (int i = 0; i < MAX_WEB_CLIENTS; i++) {
            if (web_clients[i].fd >= 0) {
                web_pidx[i] = nfds;
                pfds[nfds].fd = web_clients[i].fd;
                pfds[nfds].events = web_clients[i].tx ? POLLOUT : POLLIN;
                nfds++;
            }
        }

        int wait_ms = 500;
        if (!app.drm.is_on && app.scan_fd < 0 && app.conn_fd < 0 && app.dkr_fd < 0 && app.cmd_fd < 0) {
            /* Wake periodically while screen is off to enforce 50-66% battery charge limit */
            wait_ms = 15000;
        } else if (app.drm.is_on) {
            uint64_t elapsed = now_ms() - app.last_activity_ms;
            if (elapsed >= app.idle_timeout_ms) {
                wait_ms = 0;
            } else {
                uint64_t rem = app.idle_timeout_ms - elapsed;
                wait_ms = rem < 500 ? (int)rem : 500;
            }
        }

        int r = poll(pfds, nfds, wait_ms);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }

        uint64_t tnow = now_ms();

        /* Input events */
        for (int i = 0; i < n_ev; i++) {
            if (!(pfds[i].revents & POLLIN)) continue;

            int fd = pfds[i].fd;
            int is_ts = (fd == app.touch_fd);
            struct input_event ev;
            while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type == EV_KEY && ev.value == 1 &&
                    (ev.code == KEY_POWER || (ev.code == KEY_WAKEUP && !app.drm.is_on))) {
                    if (ev.code == KEY_POWER && app.drm.is_on) {
                        app.touch_down = 0;
                        app.active_slot = -1;
                        app.dirty = 0;
                        set_display(&app.drm, 0);
                    } else if (!app.drm.is_on) {
                        refresh_net_status(&app);
                        refresh_sys_stats(&app);
                        if (app.page == PAGE_DOCKER || app.page == PAGE_HA) {
                            start_dkr_poll(&app);
                        }
                        render_ui(&app);
                        set_display(&app.drm, 1);
                        app.last_activity_ms = now_ms();
                        app.dirty = 0;
                    }
                } else if (is_ts && !app.drm.is_on && uses_soft_dt2w()) {
                    int wake_release = 0;
                    if (ev.type == EV_ABS) {
                        if (ev.code == ABS_MT_SLOT) {
                            app.cur_slot = ev.value;
                        } else if (ev.code == ABS_MT_TRACKING_ID) {
                            if (ev.value >= 0 && app.active_slot < 0) {
                                app.active_slot = app.cur_slot;
                                app.touch_down = 1;
                            } else if (ev.value < 0 && app.cur_slot == app.active_slot) {
                                app.touch_down = 0;
                                app.active_slot = -1;
                                wake_release = 1;
                            }
                        } else if (ev.code == ABS_MT_POSITION_X &&
                                   (app.active_slot < 0 || app.cur_slot == app.active_slot)) {
                            app.raw_x = ev.value;
                            app.tap_x = scale_coord(app.raw_x, &app.abs_x, app.drm.width);
                        } else if (ev.code == ABS_MT_POSITION_Y &&
                                   (app.active_slot < 0 || app.cur_slot == app.active_slot)) {
                            app.raw_y = ev.value;
                            app.tap_y = scale_coord(app.raw_y, &app.abs_y, app.drm.height);
                        }
                    } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
                        if (ev.value == 1) {
                            app.touch_down = 1;
                            app.tap_x = scale_coord(app.raw_x, &app.abs_x, app.drm.width);
                            app.tap_y = scale_coord(app.raw_y, &app.abs_y, app.drm.height);
                        } else if (ev.value == 0 && app.touch_down) {
                            app.touch_down = 0;
                            app.active_slot = -1;
                            wake_release = 1;
                        }
                    }
                    if (wake_release) {
                        uint64_t wt = now_ms();
                        int dx = app.tap_x - app.last_wake_tap_x;
                        int dy = app.tap_y - app.last_wake_tap_y;
                        if (app.last_wake_tap_ms != 0 &&
                            (wt - app.last_wake_tap_ms) <= 500 &&
                            (dx * dx + dy * dy) <= (220 * 220)) {
                            app.last_wake_tap_ms = 0;
                            refresh_net_status(&app);
                            refresh_sys_stats(&app);
                            if (app.page == PAGE_DOCKER || app.page == PAGE_HA) {
                                start_dkr_poll(&app);
                            }
                            render_ui(&app);
                            set_display(&app.drm, 1);
                            app.last_activity_ms = now_ms();
                            app.dirty = 0;
                        } else {
                            app.last_wake_tap_ms = wt;
                            app.last_wake_tap_x = app.tap_x;
                            app.last_wake_tap_y = app.tap_y;
                        }
                    }
                } else if (is_ts && app.drm.is_on) {
                    if (ev.type == EV_ABS) {
                        if (ev.code == ABS_MT_SLOT) {
                            app.cur_slot = ev.value;
                        } else if (ev.code == ABS_MT_TRACKING_ID) {
                            if (ev.value >= 0 && app.active_slot < 0) {
                                app.active_slot = app.cur_slot;
                                app.touch_down = 1;
                                app.dirty = 1;
                            } else if (ev.value < 0 && app.cur_slot == app.active_slot) {
                                int tx = app.tap_x, ty = app.tap_y;
                                app.touch_down = 0;
                                app.active_slot = -1;
                                app.dirty = 1;
                                handle_tap(&app, tx, ty);
                            }
                        } else if (ev.code == ABS_MT_POSITION_X &&
                                   (app.active_slot < 0 || app.cur_slot == app.active_slot)) {
                            app.raw_x = ev.value;
                            app.tap_x = scale_coord(app.raw_x, &app.abs_x, app.drm.width);
                            if (app.touch_down) app.dirty = 1;
                        } else if (ev.code == ABS_MT_POSITION_Y &&
                                   (app.active_slot < 0 || app.cur_slot == app.active_slot)) {
                            app.raw_y = ev.value;
                            app.tap_y = scale_coord(app.raw_y, &app.abs_y, app.drm.height);
                            if (app.touch_down) app.dirty = 1;
                        }
                    } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
                        if (ev.value == 1) {
                            app.touch_down = 1;
                            app.tap_x = scale_coord(app.raw_x, &app.abs_x, app.drm.width);
                            app.tap_y = scale_coord(app.raw_y, &app.abs_y, app.drm.height);
                            app.dirty = 1;
                        } else if (ev.value == 0 && app.touch_down) {
                            int tx = app.tap_x, ty = app.tap_y;
                            app.touch_down = 0;
                            app.active_slot = -1;
                            handle_tap(&app, tx, ty);
                        }
                    } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                        app.last_activity_ms = now_ms();
                    }
                }
            }
        }

        /* Scan pipe data */
        if (scan_pidx >= 0 && (pfds[scan_pidx].revents & (POLLIN | POLLHUP))) {
            char tmp[4096];
            ssize_t n;
            while ((n = read(app.scan_fd, tmp, sizeof(tmp))) > 0) {
                if (app.scan_len + (size_t)n + 1 > app.scan_cap) {
                    size_t ncap = app.scan_cap * 2 + (size_t)n + 1;
                    char *nb = realloc(app.scan_buf, ncap);
                    if (nb) {
                        app.scan_buf = nb;
                        app.scan_cap = ncap;
                    }
                }
                if (app.scan_len + (size_t)n + 1 <= app.scan_cap) {
                    memcpy(app.scan_buf + app.scan_len, tmp, (size_t)n);
                    app.scan_len += (size_t)n;
                }
            }
            if (n == 0 || (pfds[scan_pidx].revents & POLLHUP)) {
                close(app.scan_fd);
                app.scan_fd = -1;
                if (app.scan_pid > 0) {
                    waitpid(app.scan_pid, NULL, 0);
                    app.scan_pid = 0;
                }
                if (app.scan_buf) {
                    app.scan_buf[app.scan_len] = '\0';
                    parse_iw_scan(&app, app.scan_buf);
                }
                app.dirty = 1;
            }
        }

        /* Connect pipe data */
        if (conn_pidx >= 0 && (pfds[conn_pidx].revents & (POLLIN | POLLHUP))) {
            ssize_t n = 0;
            while (app.conn_len < sizeof(app.conn_buf) - 1 &&
                   (n = read(app.conn_fd, app.conn_buf + app.conn_len,
                             sizeof(app.conn_buf) - 1 - app.conn_len)) > 0) {
                app.conn_len += (size_t)n;
            }
            if (n == 0 || (pfds[conn_pidx].revents & POLLHUP)) {
                close(app.conn_fd);
                app.conn_fd = -1;
                if (app.conn_pid > 0) {
                    waitpid(app.conn_pid, NULL, 0);
                    app.conn_pid = 0;
                }
                app.conn_buf[app.conn_len] = '\0';
                char *nl = strchr(app.conn_buf, '\n');
                if (nl) *nl = '\0';
                if (strncmp(app.conn_buf, "OK ", 3) == 0) {
                    char *tab = strchr(app.conn_buf + 3, '\t');
                    if (tab) {
                        *tab = '\0';
                        if (tab[1] != '\0') {
                            snprintf(app.connected_ssid, sizeof(app.connected_ssid), "%s", tab + 1);
                            snprintf(app.connecting_ssid, sizeof(app.connecting_ssid), "%s", tab + 1);
                        }
                    } else {
                        snprintf(app.connected_ssid, sizeof(app.connected_ssid), "%s", app.connecting_ssid);
                    }
                    snprintf(app.status_line, sizeof(app.status_line), "Connected %.64s (%.44s)",
                             app.connected_ssid[0] ? app.connected_ssid : "wlan0", app.conn_buf + 3);
                    stop_scan(&app);
                    if ((!app.ntp_synced || time(NULL) < 1700000000L) &&
                        access("/tmp/.ntp_synced", F_OK) != 0 && app.cmd_fd < 0) {
                        start_cmd(&app, "Syncing NTP time",
                                  "ntpd -n -q -p time.cloudflare.com -p time.google.com -p pool.ntp.org 2>&1 "
                                  "&& touch /tmp/.ntp_synced && date '+OK %Y-%m-%d %H:%M %Z' || true");
                    }
                } else if (strncmp(app.conn_buf, "ERR ", 4) == 0) {
                    app.connecting_ssid[0] = '\0';
                    snprintf(app.status_line, sizeof(app.status_line), "%.120s", app.conn_buf + 4);
                } else {
                    snprintf(app.status_line, sizeof(app.status_line), "Connect finished");
                }
                refresh_net_status(&app);
                app.dirty = 1;
            }
        }

        /* Docker / HA poll pipe data */
        if (dkr_pidx >= 0 && (pfds[dkr_pidx].revents & (POLLIN | POLLHUP))) {
            char tmp[4096];
            ssize_t n;
            while ((n = read(app.dkr_fd, tmp, sizeof(tmp))) > 0) {
                if (app.dkr_len + (size_t)n + 1 > app.dkr_cap) {
                    size_t ncap = app.dkr_cap * 2 + (size_t)n + 1;
                    char *nb = realloc(app.dkr_buf, ncap);
                    if (nb) {
                        app.dkr_buf = nb;
                        app.dkr_cap = ncap;
                    }
                }
                if (app.dkr_len + (size_t)n + 1 <= app.dkr_cap) {
                    memcpy(app.dkr_buf + app.dkr_len, tmp, (size_t)n);
                    app.dkr_len += (size_t)n;
                }
            }
            if (n == 0 || (pfds[dkr_pidx].revents & POLLHUP)) {
                close(app.dkr_fd);
                app.dkr_fd = -1;
                if (app.dkr_pid > 0) {
                    waitpid(app.dkr_pid, NULL, 0);
                    app.dkr_pid = 0;
                }
                if (app.dkr_buf) {
                    app.dkr_buf[app.dkr_len] = '\0';
                    parse_dkr_poll(&app, app.dkr_buf);
                }
                app.dirty = 1;
            }
        }

        /* Async action command pipe data */
        if (cmd_pidx >= 0 && (pfds[cmd_pidx].revents & (POLLIN | POLLHUP))) {
            ssize_t n = 0;
            char tmp[512];
            while ((n = read(app.cmd_fd, tmp, sizeof(tmp))) > 0) {
                size_t cap = sizeof(app.cmd_buf) - 1;
                if ((size_t)n >= cap) {
                    memcpy(app.cmd_buf, tmp + (size_t)n - cap, cap);
                    app.cmd_len = cap;
                } else {
                    if (app.cmd_len + (size_t)n > cap) {
                        size_t drop = app.cmd_len + (size_t)n - cap;
                        memmove(app.cmd_buf, app.cmd_buf + drop, app.cmd_len - drop);
                        app.cmd_len -= drop;
                    }
                    memcpy(app.cmd_buf + app.cmd_len, tmp, (size_t)n);
                    app.cmd_len += (size_t)n;
                }
            }
            if (n == 0 || (pfds[cmd_pidx].revents & POLLHUP)) {
                close(app.cmd_fd);
                app.cmd_fd = -1;
                if (app.cmd_pid > 0) {
                    waitpid(app.cmd_pid, NULL, 0);
                    app.cmd_pid = 0;
                }
                app.cmd_buf[app.cmd_len] = '\0';
                /* Keep last non-empty line for status display */
                char *last = app.cmd_buf;
                char *p = app.cmd_buf;
                while (*p) {
                    if (*p == '\n' || *p == '\r') {
                        *p = '\0';
                        if (p[1] && p[1] != '\n' && p[1] != '\r') last = p + 1;
                    }
                    p++;
                }
                if (last[0]) snprintf(app.cmd_status, sizeof(app.cmd_status), "%.127s", last);
                refresh_net_status(&app);
                refresh_sys_stats(&app);
                start_dkr_poll(&app);
                app.dirty = 1;
            }
        }

        /* Web Dashboard HTTP Server I/O */
        if (web_lidx >= 0 && (pfds[web_lidx].revents & POLLIN)) {
            web_accept_fd(app.web_listen_fd, web_clients, tnow);
        }
        if (web_aidx >= 0 && (pfds[web_aidx].revents & POLLIN)) {
            web_accept_fd(app.web_alt_fd, web_clients, tnow);
        }
        for (int i = 0; i < MAX_WEB_CLIENTS; i++) {
            int pidx = web_pidx[i];
            if (pidx < 0) continue;
            struct web_client *wc = &web_clients[i];
            if (pfds[pidx].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                if (!wc->tx || (pfds[pidx].revents & (POLLERR | POLLNVAL))) {
                    web_close_client(wc);
                    continue;
                }
            }
            if (!wc->tx && (pfds[pidx].revents & POLLIN)) {
                ssize_t nr = read(wc->fd, wc->rx + wc->rx_len, sizeof(wc->rx) - 1 - wc->rx_len);
                if (nr <= 0) {
                    if (nr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    } else {
                        web_close_client(wc);
                        continue;
                    }
                } else {
                    wc->rx_len += (size_t)nr;
                    wc->rx[wc->rx_len] = '\0';
                    char *he = strstr(wc->rx, "\r\n\r\n");
                    if (he) {
                        size_t clen = 0;
                        char *cl = strcasestr(wc->rx, "\nContent-Length:");
                        if (cl && cl < he) clen = (size_t)atol(cl + 16);
                        size_t need = (size_t)(he + 4 - wc->rx) + clen;
                        if (wc->rx_len >= need || need >= sizeof(wc->rx)) {
                            handle_web_request(&app, wc, tnow);
                        }
                    } else if (wc->rx_len >= sizeof(wc->rx) - 1) {
                        web_send_resp(wc, "413 Too Large", "text/plain", "Too Large", 9);
                    }
                }
            }
            if (wc->tx && wc->fd >= 0 && (pfds[pidx].revents & POLLOUT)) {
                ssize_t nw = write(wc->fd, wc->tx + wc->tx_off, wc->tx_len - wc->tx_off);
                if (nw > 0) {
                    wc->tx_off += (size_t)nw;
                    if (wc->tx_off >= wc->tx_len) {
                        web_close_client(wc);
                    }
                } else if (nw < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    web_close_client(wc);
                }
            }
            if (wc->fd >= 0 && (tnow - wc->accept_ms >= 5000ULL)) {
                web_close_client(wc);
            }
        }

        /* Re-render, background battery charge limit (50-66%), & 10s display timeout */
        uint64_t poll_interval = app.drm.is_on ? 2000ULL : 15000ULL;
        if (tnow - app.last_net_poll_ms >= poll_interval) {
            app.last_net_poll_ms = tnow;
            refresh_net_status(&app);
            if (!app.is_connected && !app.user_disconnected && !app.wifi_disabled && !app.drm.is_on &&
                app.conn_fd < 0 && app.scan_fd < 0 &&
                (tnow - app.last_auto_retry_ms >= 60000ULL)) {
                app.last_auto_retry_ms = tnow;
                start_autoconnect(&app);
            }
        }
        if (app.drm.is_on && (app.page == PAGE_DOCKER || app.page == PAGE_HA) &&
            tnow - app.last_dkr_poll_ms >= 5000ULL) {
            app.last_dkr_poll_ms = tnow;
            start_dkr_poll(&app);
        }
        if (app.drm.is_on) {
            if (app.dirty) {
                render_ui(&app);
                present_fb(&app.drm);
                app.dirty = 0;
            }
            if (now_ms() - app.last_activity_ms >= app.idle_timeout_ms) {
                app.touch_down = 0;
                app.active_slot = -1;
                set_display(&app.drm, 0);
            }
        }
    }

    return 0;
}
