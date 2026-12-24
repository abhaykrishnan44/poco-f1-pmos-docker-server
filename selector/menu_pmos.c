#define main dashboard_main
#include "poco_display.c"
#undef main

struct input_source {
    int fd, touch, down, dirty, x, y;
    struct input_absinfo ax, ay;
};

static void draw_pmos_menu(struct drm_state *st, int seconds) {
    char line[80];
    int w = st->width, h = st->height;
    int scale = w >= 800 ? 4 : 2;
    memset(st->backbuf, 0, st->size);
    fill_rect(st, 0, 0, w, h, COL_BG);
    draw_text_centered(st, 0, h * 9 / 100, w, h * 10 / 100, "POCO Boot Manager", scale + 1, COL_TEXT);
    int x = w / 10, bw = w * 8 / 10, bh = h * 11 / 100;
    fill_round_rect(st, x, h * 34 / 100, bw, bh, 18, COL_BTN_GREEN);
    draw_text_centered(st, x, h * 34 / 100, bw, bh, "postmarketOS", scale, COL_TEXT);
    fill_round_rect(st, x, h * 51 / 100, bw, bh, 18, COL_BTN_BLUE);
    draw_text_centered(st, x, h * 51 / 100, bw, bh, "Android", scale, COL_TEXT);
    snprintf(line, sizeof(line), "postmarketOS starts in %d", seconds);
    draw_text_centered(st, 0, h * 70 / 100, w, h * 7 / 100, line, scale - 1, COL_MUTED);
    fill_rect(st, x, h * 79 / 100, bw, h / 100, COL_CARD_ALT);
    fill_rect(st, x, h * 79 / 100, bw * seconds / 5, h / 100, COL_ACCENT);
    draw_text_centered(st, 0, h * 84 / 100, w, h * 7 / 100, "VolUp: postmarketOS  VolDn: Android", scale - 1, COL_MUTED);
    present_fb(st);
}

int main(void) {
    struct drm_state st;
    struct input_source src[64];
    int count = 0;
    for (int i = 0; i < 64; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct input_source in = { .fd = fd };
        in.touch = is_touch_device(fd, &in.ax, &in.ay);
        src[count++] = in;
    }
    int display = 0;
    for (int attempt = 0; attempt < 5; attempt++) {
        if (init_drm(&st) == 0) {
            draw_pmos_menu(&st, 5);
            set_display(&st, 1);
            display = 1;
            break;
        }
        sleep(1);
    }
    if (!display) return 0;
    uint64_t start = now_ms();
    int last = -1;
    while (now_ms() - start < 5000) {
        int remaining = 5 - (int)((now_ms() - start) / 1000);
        if (remaining != last) {
            draw_pmos_menu(&st, remaining);
            last = remaining;
        }
        struct pollfd p[64];
        for (int i = 0; i < count; i++) {
            p[i].fd = src[i].fd;
            p[i].events = POLLIN;
            p[i].revents = 0;
        }
        if (poll(p, count, 50) <= 0) continue;
        for (int i = 0; i < count; i++) if (p[i].revents & POLLIN) {
            struct input_event ev;
            while (read(src[i].fd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type == EV_KEY && ev.value == 1) {
                    if (ev.code == KEY_VOLUMEUP) return 0;
                    if (ev.code == KEY_VOLUMEDOWN) return 10;
                }
                if (!src[i].touch) continue;
                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_MT_TRACKING_ID) {
                        if (ev.value >= 0) {
                            src[i].down = 1;
                            src[i].dirty = 0;
                        } else if (src[i].down && src[i].dirty) {
                            int y = scale_coord(src[i].y, &src[i].ay, 1000);
                            int x = scale_coord(src[i].x, &src[i].ax, 1000);
                            src[i].down = 0;
                            if (x >= 100 && x <= 900 && y >= 340 && y <= 450) return 0;
                            if (x >= 100 && x <= 900 && y >= 510 && y <= 620) return 10;
                        } else {
                            src[i].down = 0;
                        }
                    } else if (ev.code == ABS_MT_POSITION_X) {
                        src[i].x = ev.value;
                        src[i].dirty |= 1;
                    } else if (ev.code == ABS_MT_POSITION_Y) {
                        src[i].y = ev.value;
                        src[i].dirty |= 2;
                    }
                }
            }
        }
    }
    return 0;
}
