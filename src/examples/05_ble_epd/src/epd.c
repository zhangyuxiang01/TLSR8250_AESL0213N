#include "epd.h"
#include "drivers.h"
#include "app_config.h"

/*
 * ZK_TESR21S_V2.1 (AESL0213C-TLSR8250) HINK-E0213A170 (UC8151 / epd_type 0x6c)
 * Verified pinout:
 *   EPD_PWR  = PB1 (active HIGH: 1 = ON, 0 = OFF)
 *   EPD_CS   = PD2
 *   EPD_DC   = PD3
 *   EPD_RST  = PA1
 *   EPD_CLK  = PD7
 *   EPD_MOSI = PB7
 *   EPD_BUSY = PA0 (active-LOW: 0 = busy, 1 = idle)
 */

#define EPD_PWR   GPIO_PB1
#define EPD_CS    GPIO_PD2
#define EPD_DC    GPIO_PD3
#define EPD_RST   GPIO_PA1
#define EPD_CLK   GPIO_PD7
#define EPD_MOSI  GPIO_PB7
#define EPD_BUSY  GPIO_PA0

#define EPD_REFRESH_TIMEOUT_MS 25000

static volatile int s_refreshing = 0;
static u32 s_refresh_start_tick = 0;
static u32 s_refresh_low_since = 0;
static int s_partial = 0;

static void epd_pin_out(GPIO_PinTypeDef pin, int val) {
    gpio_set_func(pin, AS_GPIO);
    gpio_set_output_en(pin, 1);
    gpio_set_input_en(pin, 0);
    gpio_write(pin, val);
}

static void epd_pin_in(GPIO_PinTypeDef pin) {
    gpio_set_func(pin, AS_GPIO);
    gpio_set_output_en(pin, 0);
    gpio_set_input_en(pin, 1);
}

void epd_init_pins_idle(void) {
    /* Cut power and pull all SPI lines LOW to prevent phantom current leakage */
    epd_pin_out(EPD_PWR,  0);
    epd_pin_out(EPD_CS,   0);
    epd_pin_out(EPD_DC,   0);
    epd_pin_out(EPD_RST,  0);
    epd_pin_out(EPD_CLK,  0);
    epd_pin_out(EPD_MOSI, 0);
    epd_pin_out(EPD_BUSY, 0);
}

static void spi_write_byte(u8 b) {
    for (int i = 0; i < 8; i++) {
        gpio_write(EPD_CLK, 0);
        gpio_write(EPD_MOSI, (b & 0x80) ? 1 : 0);
        gpio_write(EPD_CLK, 1);
        b <<= 1;
    }
    gpio_write(EPD_CLK, 0);
}

static void epd_cmd(u8 cmd) {
    gpio_write(EPD_DC, 0);
    gpio_write(EPD_CS, 0);
    spi_write_byte(cmd);
    gpio_write(EPD_CS, 1);
}

static void epd_data(u8 d) {
    gpio_write(EPD_DC, 1);
    gpio_write(EPD_CS, 0);
    spi_write_byte(d);
    gpio_write(EPD_CS, 1);
}

static void epd_wait_busy_sync(u32 timeout_ms) {
    u32 start = clock_time();
    u32 limit = timeout_ms * CLOCK_SYS_CLOCK_1MS;
    while (!gpio_read(EPD_BUSY)) {
#if (MODULE_WATCHDOG_ENABLE)
        wd_clear();
#endif
        if ((u32)(clock_time() - start) >= limit) {
            break;
        }
        sleep_us(2000);
    }
}

int epd_is_busy(void) {
    return s_refreshing;
}

/*
 * 这块板实际是 SSD1680 类控制器（不是 HINK 的 UC8151）：
 *   - BUSY 高 = 忙，低 = 空闲；三色全刷时 BUSY 会分段释放
 *   - 显存 0x24(黑白) / 0x26(红)，各 4000B，每行 16B
 *   - 玻璃在控制器 X 上偏 6 列，面板列 p 对应逻辑列 c = 121-p
 */
static void epd_stream_rows(const u8 *plane, int invert_bits, int y0, int y1);

static void epd_stream_plane(const u8 *plane, int invert_bits) {
    epd_stream_rows(plane, invert_bits, 0, EPD_HEIGHT - 1);
}

static void epd_stream_rows(const u8 *plane, int invert_bits, int y0, int y1) {
    u8 row_out[EPD_WIDTH / 8];
    gpio_write(EPD_DC, 1);
    gpio_write(EPD_CS, 0);
    for (int y = y0; y <= y1; y++) {
        const u8 *src = plane + y * (EPD_WIDTH / 8);
        memset(row_out, 0, sizeof(row_out));
        for (int p = 0; p < EPD_WIDTH; p++) {
            int c = 121 - p;
            if (c < 0 || c >= EPD_WIDTH) continue;
            if (src[c >> 3] & (0x80u >> (c & 7))) {
                row_out[p >> 3] |= (u8)(0x80u >> (p & 7));
            }
        }
        for (int b = 0; b < (EPD_WIDTH / 8); b++) {
            spi_write_byte(invert_bits ? (u8)(~row_out[b]) : row_out[b]);
        }
        if ((y & 0x0F) == 0) {
#if (MODULE_WATCHDOG_ENABLE)
            wd_clear();
#endif
        }
    }
    gpio_write(EPD_CS, 1);
}

int epd_start_refresh(const u8 *bw_plane, const u8 *red_plane) {
    if (s_refreshing) return -1;

    epd_pin_out(EPD_PWR,  0);
    epd_pin_out(EPD_CS,   1);
    epd_pin_out(EPD_DC,   1);
    epd_pin_out(EPD_RST,  1);
    epd_pin_out(EPD_CLK,  0);
    epd_pin_out(EPD_MOSI, 0);
    epd_pin_in(EPD_BUSY);

    /* 上电 + 硬件复位 */
    gpio_write(EPD_PWR, 1);
    sleep_us(20000);
    gpio_write(EPD_RST, 0);
    sleep_us(10000);
    gpio_write(EPD_RST, 1);
    sleep_us(10000);

    /* SSD1680 初始化 */
    epd_cmd(0x12);
    sleep_us(10000);
    epd_cmd(0x01); epd_data(0xF9); epd_data(0x00); epd_data(0x00);
    epd_cmd(0x11); epd_data(0x01);
    epd_cmd(0x44); epd_data(0x00); epd_data(0x0F);
    epd_cmd(0x45); epd_data(0xF9); epd_data(0x00); epd_data(0x00); epd_data(0x00);
    epd_cmd(0x3C); epd_data(0x05);
    epd_cmd(0x18); epd_data(0x80);

    /* 黑白平面（0x24，面板 0=黑，所以取反） */
    epd_cmd(0x4E); epd_data(0x00);
    epd_cmd(0x4F); epd_data(0xF9); epd_data(0x00);
    epd_cmd(0x24);
    epd_stream_plane(bw_plane, 1);

    /* 红色平面（0x26，1=红） */
    epd_cmd(0x4E); epd_data(0x00);
    epd_cmd(0x4F); epd_data(0xF9); epd_data(0x00);
    epd_cmd(0x26);
    epd_stream_plane(red_plane, 0);

    /* 触发全刷 */
    epd_cmd(0x22); epd_data(0xF7);
    epd_cmd(0x20);
    sleep_us(10000);

    s_refresh_start_tick = clock_time();
    s_refresh_low_since = 0;
    s_refreshing = 1;
    s_partial = 0;
    return 0;
}

int epd_start_partial(const u8 *bw_plane, const u8 *red_plane, int y0, int y1) {
    if (s_refreshing) return -1;
    if (y0 < 0) y0 = 0;
    if (y1 >= EPD_HEIGHT) y1 = EPD_HEIGHT - 1;

    /* 面板保持供电、RAM 不清：只重写窗口内的行 */
    gpio_write(EPD_PWR, 1);
    epd_pin_out(EPD_CS, 1);
    epd_pin_out(EPD_DC, 1);
    epd_pin_out(EPD_CLK, 0);
    epd_pin_out(EPD_MOSI, 0);
    epd_pin_in(EPD_BUSY);

    /* 局部刷新必须先关掉“深睡/掉电”留下的状态：显式给 display update control 1
     * 和 border 波形，否则控制器会忽略后面的窗口命令（表现为屏一点不动）。 */
    epd_cmd(0x21); epd_data(0x00); epd_data(0x80);
    epd_cmd(0x3C); epd_data(0x80);
    epd_cmd(0x11); epd_data(0x01);

    epd_cmd(0x44); epd_data(0x00); epd_data(0x0F);
    epd_cmd(0x45); epd_data((u8)(y0 & 0xFF)); epd_data((u8)(y0 >> 8));
                   epd_data((u8)(y1 & 0xFF)); epd_data((u8)(y1 >> 8));

    epd_cmd(0x4E); epd_data(0x00);
    epd_cmd(0x4F); epd_data((u8)(y0 & 0xFF)); epd_data((u8)(y0 >> 8));
    epd_cmd(0x24);
    epd_stream_rows(bw_plane, 1, y0, y1);

    epd_cmd(0x4E); epd_data(0x00);
    epd_cmd(0x4F); epd_data((u8)(y0 & 0xFF)); epd_data((u8)(y0 >> 8));
    epd_cmd(0x26);
    epd_stream_rows(red_plane, 0, y0, y1);

    epd_cmd(0x22); epd_data(0xFF);   /* 2 = 局部刷新，LUT 取 OTP */
    epd_cmd(0x20);
    sleep_us(5000);

    s_refresh_start_tick = clock_time();
    s_refresh_low_since = 0;
    s_refreshing = 1;
    s_partial = 1;
    return 0;
}

int epd_poll(void) {
    if (!s_refreshing) return 0;

    u32 elapsed_ms = (u32)(clock_time() - s_refresh_start_tick) / CLOCK_SYS_CLOCK_1MS;
    int timed_out = (elapsed_ms >= (u32)EPD_REFRESH_TIMEOUT_MS);
    /* 三色屏全刷时 BUSY 会分段释放，早期出现 2s 以上的“空闲”假象；
     * 必须再加一道最短耗时保护，否则会在真正刷完前就断电，屏完全不变。*/
    u32 min_ms = s_partial ? 500u : 12000u;
    int stable = 0;
    u32 need_ms = s_partial ? 300u : 1500u;

    int early_fail = 0;
    if (!timed_out) {
        if (gpio_read(EPD_BUSY)) {
            s_refresh_low_since = 0;          /* 高 = 忙 */
            /* 局部刷新 4 秒还没结束，基本可以判定这块三色屏不支持该波形，
             * 立刻放弃，让上层改走整屏刷新，别把屏晾在忙状态里 25 秒。*/
            if (s_partial && elapsed_ms >= 4000u) early_fail = 1;
        } else {
            if (!s_refresh_low_since) s_refresh_low_since = clock_time();
            if ((u32)(clock_time() - s_refresh_low_since) >= need_ms * CLOCK_SYS_CLOCK_1MS
                && elapsed_ms >= min_ms) stable = 1;
        }
        if (!stable && !early_fail) return 0;
    }

    if (s_partial) {
        /* 局部刷新：面板维持供电、RAM 保留，不做深睡。
         * 失败（超时/提前放弃）时不深睡，方便上层马上补一次整屏。*/
        int bad = (timed_out || early_fail);
        s_refreshing = 0;
        s_partial = 0;
        s_refresh_low_since = 0;
        return bad ? -1 : 1;
    }

    /* 深睡并断电 */
    epd_cmd(0x10); epd_data(0x01);
    sleep_us(2000);
    epd_init_pins_idle();
    s_refreshing = 0;
    s_refresh_low_since = 0;
    return timed_out ? -1 : 1;
}

/* ---------------- Built-in Low-Battery Screen Renderer ---------------- */
static void fb_set_px(u8 *bw, u8 *red, int x, int y, int color) {
    /* color: 0=white, 1=black, 2=red; OEPL bit polarity: bw 1=black, red 1=red */
    if (x < 0 || x >= EPD_VISIBLE_W || y < 0 || y >= EPD_HEIGHT) return;
    int byte_i = y * (EPD_WIDTH / 8) + (x >> 3);
    u8 mask = (u8)(0x80u >> (x & 7));
    if (color == 1) {
        bw[byte_i]  |= mask;
        red[byte_i] &= (u8)(~mask);
    } else if (color == 2) {
        bw[byte_i]  &= (u8)(~mask);
        red[byte_i] |= mask;
    } else {
        bw[byte_i]  &= (u8)(~mask);
        red[byte_i] &= (u8)(~mask);
    }
}

static void fb_fill_rect(u8 *bw, u8 *red, int x, int y, int w, int h, int color) {
    for (int yy = y; yy < y + h; yy++) {
        for (int xx = x; xx < x + w; xx++) {
            fb_set_px(bw, red, xx, yy, color);
        }
    }
}

/* Minimal 5x7 uppercase + digit glyph table (row-major, 5 bits MSB-first per row) */
static const u8 *lookup_5x7(char ch) {
    static const u8 G_0[7] = {0x70,0x88,0x98,0xA8,0xC8,0x88,0x70};
    static const u8 G_1[7] = {0x20,0x60,0x20,0x20,0x20,0x20,0x70};
    static const u8 G_2[7] = {0x70,0x88,0x08,0x10,0x20,0x40,0xF8};
    static const u8 G_3[7] = {0xF0,0x08,0x08,0x70,0x08,0x08,0xF0};
    static const u8 G_4[7] = {0x10,0x30,0x50,0x90,0xF8,0x10,0x10};
    static const u8 G_5[7] = {0xF8,0x80,0xF0,0x08,0x08,0x88,0x70};
    static const u8 G_6[7] = {0x30,0x40,0x80,0xF0,0x88,0x88,0x70};
    static const u8 G_7[7] = {0xF8,0x08,0x10,0x20,0x40,0x40,0x40};
    static const u8 G_8[7] = {0x70,0x88,0x88,0x70,0x88,0x88,0x70};
    static const u8 G_9[7] = {0x70,0x88,0x88,0x78,0x08,0x10,0x60};
    static const u8 G_A[7] = {0x70,0x88,0x88,0xF8,0x88,0x88,0x88};
    static const u8 G_B[7] = {0xF0,0x88,0x88,0xF0,0x88,0x88,0xF0};
    static const u8 G_C[7] = {0x70,0x88,0x80,0x80,0x80,0x88,0x70};
    static const u8 G_E[7] = {0xF8,0x80,0x80,0xF0,0x80,0x80,0xF8};
    static const u8 G_L[7] = {0x80,0x80,0x80,0x80,0x80,0x80,0xF8};
    static const u8 G_O[7] = {0x70,0x88,0x88,0x88,0x88,0x88,0x70};
    static const u8 G_P[7] = {0xF0,0x88,0x88,0xF0,0x80,0x80,0x80};
    static const u8 G_R[7] = {0xF0,0x88,0x88,0xF0,0xA0,0x90,0x88};
    static const u8 G_T[7] = {0xF8,0x20,0x20,0x20,0x20,0x20,0x20};
    static const u8 G_V[7] = {0x88,0x88,0x88,0x88,0x88,0x50,0x20};
    static const u8 G_W[7] = {0x88,0x88,0x88,0xA8,0xA8,0xD8,0x88};
    static const u8 G_Y[7] = {0x88,0x88,0x50,0x20,0x20,0x20,0x20};
    static const u8 G_DOT[7] = {0x00,0x00,0x00,0x00,0x00,0x60,0x60};
    static const u8 G_SP[7]  = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};

    switch (ch) {
        case '0': return G_0; case '1': return G_1; case '2': return G_2;
        case '3': return G_3; case '4': return G_4; case '5': return G_5;
        case '6': return G_6; case '7': return G_7; case '8': return G_8;
        case '9': return G_9; case 'A': return G_A; case 'B': return G_B;
        case 'C': return G_C; case 'E': return G_E; case 'L': return G_L;
        case 'O': return G_O; case 'P': return G_P; case 'R': return G_R;
        case 'T': return G_T; case 'V': return G_V; case 'W': return G_W;
        case 'Y': return G_Y; case '.': return G_DOT;
        default:  return G_SP;
    }
}

static void fb_draw_str_center(u8 *bw, u8 *red, const char *s, int y, int scale, int color) {
    int len = 0;
    while (s[len]) len++;
    int char_w = 6 * scale;
    int total_w = len * char_w - scale;
    int ox = (EPD_VISIBLE_W - total_w) / 2;
    for (int i = 0; i < len; i++) {
        const u8 *g = lookup_5x7(s[i]);
        for (int r = 0; r < 7; r++) {
            for (int c = 0; c < 5; c++) {
                if (g[r] & (0x80u >> c)) {
                    fb_fill_rect(bw, red, ox + i * char_w + c * scale, y + r * scale, scale, scale, color);
                }
            }
        }
    }
}

void epd_render_low_battery(u8 *bw_plane, u8 *red_plane, u16 mv) {
    memset(bw_plane, 0, EPD_PLANE_BYTES);
    memset(red_plane, 0, EPD_PLANE_BYTES);

    /* Outer red border */
    fb_fill_rect(bw_plane, red_plane, 4, 4, EPD_VISIBLE_W - 8, 3, 2);
    fb_fill_rect(bw_plane, red_plane, 4, EPD_HEIGHT - 7, EPD_VISIBLE_W - 8, 3, 2);
    fb_fill_rect(bw_plane, red_plane, 4, 4, 3, EPD_HEIGHT - 8, 2);
    fb_fill_rect(bw_plane, red_plane, EPD_VISIBLE_W - 7, 4, 3, EPD_HEIGHT - 8, 2);

    /* Large vertical battery icon centered at top-middle */
    int bx = 37, by = 34, bw = 48, bh = 74;
    /* Positive terminal cap */
    fb_fill_rect(bw_plane, red_plane, bx + 14, by - 8, 20, 8, 1);
    /* Battery outline (4px thick) */
    fb_fill_rect(bw_plane, red_plane, bx, by, bw, 4, 1);
    fb_fill_rect(bw_plane, red_plane, bx, by + bh - 4, bw, 4, 1);
    fb_fill_rect(bw_plane, red_plane, bx, by, 4, bh, 1);
    fb_fill_rect(bw_plane, red_plane, bx + bw - 4, by, 4, bh, 1);
    /* Red low-level bar at bottom + red exclamation mark inside */
    fb_fill_rect(bw_plane, red_plane, bx + 8, by + bh - 16, bw - 16, 8, 2);
    fb_fill_rect(bw_plane, red_plane, bx + 21, by + 14, 6, 24, 2);
    fb_fill_rect(bw_plane, red_plane, bx + 21, by + 44, 6, 6, 2);

    /* Text: LOW / BATTERY / voltage / CR2450 */
    fb_draw_str_center(bw_plane, red_plane, "LOW", 126, 2, 2);
    fb_draw_str_center(bw_plane, red_plane, "BATTERY", 148, 2, 2);

    /* Format voltage "X.XXV" */
    char vstr[6] = "0.00V";
    u16 v = mv;
    vstr[0] = (char)('0' + (v / 1000) % 10);
    vstr[2] = (char)('0' + (v / 100) % 10);
    vstr[3] = (char)('0' + (v / 10) % 10);
    fb_draw_str_center(bw_plane, red_plane, vstr, 180, 2, 1);

    fb_fill_rect(bw_plane, red_plane, 16, 204, EPD_VISIBLE_W - 32, 2, 1);
    fb_draw_str_center(bw_plane, red_plane, "REPLACE", 214, 1, 1);
    fb_draw_str_center(bw_plane, red_plane, "CR2450", 226, 1, 1);
}
