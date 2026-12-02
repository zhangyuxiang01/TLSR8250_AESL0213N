/*
 * 08_clock_land —— 2.13" 三色墨水屏：横向大数字时钟（裸机版）
 *
 * 屏竖着装，画面横着看：逻辑坐标 250x122，
 * lpx(x,y) = gfx_px(121-y, x)，与 06_calendar 的旋转方式一致。
 *
 * 版式：
 *   上：HH:MM 超大 7 段数字（4 位 × 46px，总宽 214）
 *   下：日期（黑） + 星期（红） + 农历（黑）同一行
 *
 * 时间基准 BUILD_EPOCH + reg_system_tick/16MHz；
 * 三色全刷较慢，默认每 CLOCK_REFRESH_MIN 分钟整屏重画一次。
 */
#include "common.h"
#include "gfx.h"
#include "u8g2_font.h"
#include "font_u8g2.h"
#include "lunar.h"
#include "epd_bare.h"
#include "app_cfg.h"

#ifndef BUILD_EPOCH
#define BUILD_EPOCH 1764547200u
#endif

#ifndef CLOCK_REFRESH_MIN
#define CLOCK_REFRESH_MIN 5
#endif

#define LED_RED GPIO_PB4
#define LED_GRN GPIO_PB5

#define LW 250
#define LH 122

static u8g2_font_t s_font;

extern void display_present(void);

/* ---------------- 逻辑坐标（横屏 -> 显存） ---------------- */
static void lpx(int x, int y, int color) {
    if (x < 0 || x >= LW || y < 0 || y >= LH) return;
    gfx_px(121 - y, x, color);
}

static void lrect(int x, int y, int w, int h, int color) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) lpx(x + i, y + j, color);
}

/* ---------------- 字体 ---------------- */
static void px_cb(u8g2_font_t *u, int16_t x, int16_t y, int16_t len, uint8_t dir, uint16_t color) {
    (void)u;
    if (dir != 0 || len <= 0) return;
    for (int i = 0; i < len; i++) lpx(x + i, y, (int)color);
}

static void font_set(const uint8_t *font) {
    s_font.draw_hv_line = px_cb;
    u8g2_SetFont(&s_font, font);
    u8g2_SetFontMode(&s_font, 1);
    u8g2_SetFontDirection(&s_font, 0);
}

static uint16_t utf8_next(const char **ps) {
    const unsigned char *s = (const unsigned char *)*ps;
    uint16_t e;
    if (*s == 0) return 0;
    if ((*s & 0x80) == 0) { e = *s; s += 1; }
    else if ((*s & 0xE0) == 0xC0) { e = (uint16_t)(((*s & 0x1F) << 6) | (s[1] & 0x3F)); s += 2; }
    else { e = (uint16_t)(((*s & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F)); s += 3; }
    *ps = (const char *)s;
    return e;
}

static int text_w(const char *s) {
    const char *p = s;
    uint16_t e;
    int w = 0;
    while ((e = utf8_next(&p)) != 0) {
        int8_t d = u8g2_GetGlyphWidth(&s_font, e);
        w += (d > 0) ? d : s_font.font_info.max_char_width;
    }
    return w;
}

static void text_at(const char *s, int x, int baseline, int color) {
    const char *p = s;
    uint16_t e;
    int pen = x;
    u8g2_SetForegroundColor(&s_font, (uint16_t)color);
    while ((e = utf8_next(&p)) != 0) pen += u8g2_DrawGlyph(&s_font, (int16_t)pen, (int16_t)baseline, e);
}

static void text_center(const char *s, int cx, int baseline, int color) {
    text_at(s, cx - text_w(s) / 2, baseline, color);
}

/* ---------------- 时间 ---------------- */
static void civil_from_days(long z, int *py, int *pm, int *pd) {
    z += 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = (long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp + (mp < 10 ? 3 : -9);
    *py = (int)(y + (m <= 2));
    *pm = (int)m;
    *pd = (int)d;
}

/* Timer0 SYSCLK 模式计数，16 MHz；不要依赖 reg_system_tick 的启动时序 */
static void timer0_start(void) {
    reg_tmr_ctrl &= ~FLD_TMR0_MODE;
    reg_tmr0_tick = 0;
    reg_tmr_sta = FLD_TMR_STA_TMR0;
    reg_tmr_ctrl |= FLD_TMR0_EN;
}

static unsigned int now_epoch(void) {
    return BUILD_EPOCH + reg_tmr0_tick / 16000000u;
}

/* ---------------- 7 段 ---------------- */
static const uint8_t SEG[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};

static void seg_digit(int x, int y, int w, int h, int t, int d, int color) {
    uint8_t m = SEG[d % 10];
    int hh = h / 2;

    if (m & 0x01) lrect(x + t, y, w - 2 * t, t, color);
    if (m & 0x02) lrect(x + w - t, y + t, t, hh - t, color);
    if (m & 0x04) lrect(x + w - t, y + hh, t, hh - t, color);
    if (m & 0x08) lrect(x + t, y + h - t, w - 2 * t, t, color);
    if (m & 0x10) lrect(x, y + hh, t, hh - t, color);
    if (m & 0x20) lrect(x, y + t, t, hh - t, color);
    if (m & 0x40) lrect(x + t, y + hh - t / 2, w - 2 * t, t, color);
}

/* ---------------- 画面 ---------------- */
#define DW 46
#define DW1 20          /* “1”用窄格，避免比例失真、整体看着偏一边 */
#define DH 68
#define DT 8
#define DGAP 6
#define DCOL 12
#define DTOP 6

static int dw_for(int d) { return (d == 1) ? DW1 : DW; }

static void draw_all(unsigned int t) {
    unsigned int local = t + (unsigned int)(CFG_TZ_HOURS * 3600);
    long days = (long)(local / 86400u);
    int sec = (int)(local % 86400u);
    int hh = sec / 3600, mm = (sec / 60) % 60;
    int y, m, d;

    civil_from_days(days, &y, &m, &d);

    gfx_clear(GFX_WHITE);

    int d0 = hh / 10, d1 = hh % 10, d2 = mm / 10, d3 = mm % 10;
    int w0 = dw_for(d0), w1 = dw_for(d1), w2 = dw_for(d2), w3 = dw_for(d3);
    int total = w0 + w1 + w2 + w3 + 3 * DGAP + DCOL;
    int x = (LW - total) / 2;

    seg_digit(x, DTOP, w0, DH, DT, d0, GFX_BLACK);
    x += w0 + DGAP;
    seg_digit(x, DTOP, w1, DH, DT, d1, GFX_BLACK);
    x += w1 + DGAP;
    int cx = x + DCOL / 2;
    lrect(cx - 3, DTOP + DH / 3, 6, 6, GFX_BLACK);
    lrect(cx - 3, DTOP + 2 * DH / 3 - 6, 6, 6, GFX_BLACK);
    x += DCOL + DGAP;
    seg_digit(x, DTOP, w2, DH, DT, d2, GFX_BLACK);
    x += w2 + DGAP;
    seg_digit(x, DTOP, w3, DH, DT, d3, GFX_BLACK);

    /* 底部一行：日期 / 星期 / 农历 */
    char buf[16];
    buf[0] = (char)('0' + (y / 1000) % 10);
    buf[1] = (char)('0' + (y / 100) % 10);
    buf[2] = (char)('0' + (y / 10) % 10);
    buf[3] = (char)('0' + y % 10);
    buf[4] = '-';
    buf[5] = (char)('0' + m / 10);
    buf[6] = (char)('0' + m % 10);
    buf[7] = '-';
    buf[8] = (char)('0' + d / 10);
    buf[9] = (char)('0' + d % 10);
    buf[10] = 0;

    font_set(u8g2_font_helvB14_tn);
    text_center(buf, 62, 108, GFX_BLACK);

    static const char *const wk[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    font_set(u8g2_font_wqy12_t_lunar);
    text_center(wk[(int)((days + 4) % 7)], 150, 108, GFX_RED);

    lunar_date_t ld;
    lunar_from_solar(y, m, d, &ld);
    if (ld.month > 0) {
        static const char *const lm[12] = {"正月", "二月", "三月", "四月", "五月", "六月",
                                           "七月", "八月", "九月", "十月", "冬月", "腊月"};
        static const char *const lday[30] = {
            "初一", "初二", "初三", "初四", "初五", "初六", "初七", "初八", "初九", "初十",
            "十一", "十二", "十三", "十四", "十五", "十六", "十七", "十八", "十九", "二十",
            "廿一", "廿二", "廿三", "廿四", "廿五", "廿六", "廿七", "廿八", "廿九", "三十"
        };
        char lbuf[32];
        int n = 0;
        if (ld.is_leap) { lbuf[n++] = (char)0xE9; lbuf[n++] = (char)0x97; lbuf[n++] = (char)0xB0; }
        const char *p = lm[(ld.month - 1) % 12];
        while (*p) lbuf[n++] = *p++;
        p = lday[(ld.day - 1) % 30];
        while (*p) lbuf[n++] = *p++;
        lbuf[n] = 0;
        font_set(u8g2_font_wqy9_t_lunar);
        text_center(lbuf, 215, 108, GFX_BLACK);
    }

    display_present();
}

static void led_init(void) {
    BM_SET(reg_gpio_func(LED_RED), LED_RED & 0xff);
    BM_SET(reg_gpio_func(LED_GRN), LED_GRN & 0xff);
    gpio_write(LED_RED, 1);
    gpio_write(LED_GRN, 1);
    gpio_set_output_en(LED_RED, 1);
    gpio_set_output_en(LED_GRN, 1);
}

static void wait_ms(int ms) {
    unsigned int t0 = reg_tmr0_tick;
    while ((reg_tmr0_tick - t0) < (unsigned int)ms * 16000u) { }
}

_attribute_ram_code_ int main(void) {
    reg_irq_en = 0;
    REG_ADDR32(0x60) = 0xff000000;
    REG_ADDR16(0x64) = 0xffff;
    REG_ADDR8(0x622) = 0;

    led_init();
    timer0_start();

    unsigned int t = now_epoch();
    unsigned int next = t + (unsigned int)(CLOCK_REFRESH_MIN * 60);
    next -= next % (unsigned int)(CLOCK_REFRESH_MIN * 60);

    while (1) {
        EPD_InitGpio();
        EPD_Reset();
        EPD_Init();
        draw_all(t);
        EPD_DeInit();

        unsigned int hb = t / 2u;
        while (1) {
            wait_ms(200);
            t = now_epoch();
            if (t / 2u != hb) {          /* 绿灯心跳，证明定时器在走 */
                hb = t / 2u;
                gpio_write(LED_GRN, gpio_read(LED_GRN) ? 0 : 1);
            }
            if (t >= next) {
                next = t + (unsigned int)(CLOCK_REFRESH_MIN * 60);
                next -= next % (unsigned int)(CLOCK_REFRESH_MIN * 60);
                break;
            }
        }
    }
}
