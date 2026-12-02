/*
 * 09/10/11 —— 多款竖屏版面（同一份代码，编译时 -DFACE=n 切换）
 *
 *   FACE 1  大字时间：顶部日期/星期，中间超大 HH:MM，底部农历 + 倒计时
 *   FACE 2  倒计时：  标题 / 超大天数 / 目标日期
 *   FACE 3  便签：    黑底标题条 + 多行文字（备忘、停车电话都能用）
 *
 * 竖屏 122×250（玻璃裁掉 6 列，有效 x=6..121，中心 64）
 */
#include "common.h"
#include "gfx.h"
#include "u8g2_font.h"
#include "font_u8g2.h"
#include "lunar.h"
#include "epd_bare.h"
#include "app_cfg.h"
#include "cjk14.h"
#include "content.h"

#ifndef BUILD_EPOCH
#define BUILD_EPOCH 1764547200u
#endif

#ifndef FACE
#define FACE 1
#endif

#ifndef CLOCK_REFRESH_MIN
#define CLOCK_REFRESH_MIN 5
#endif

/* reg_tmr0_tick 的实际频率。
 * 本工程没有调用 SDK 的 clock_init()，芯片跑的是复位默认时钟，
 * 实测约 2MHz（不是标称 16MHz），所以走时除数要按实测值来。
 * 想微调：.\build.ps1 -Target facebig -TickHz 2030000 */
#ifndef CLOCK_TICK_HZ
#define CLOCK_TICK_HZ 2000000u
#endif

/* 倒计时目标：默认 2027-01-01 元旦 */
#ifndef CD_YEAR
#define CD_YEAR 2027
#endif
#ifndef CD_MONTH
#define CD_MONTH 1
#endif
#ifndef CD_DAY
#define CD_DAY 1
#endif
#define CD_TITLE "元旦"

#define LED_RED GPIO_PB4
#define LED_GRN GPIO_PB5

extern void display_present(void);

static u8g2_font_t s_font;

/* 横屏版面（FACE 7）：按 250×122 坐标画，落点时旋转 90°，
 * lpx(x,y) = gfx_px(121-y, x)，与 06_calendar / 08_clock_land 一致 */
static int s_land = 0;

static void lpx(int x, int y, int color) {
    if (x < 0 || x >= 250 || y < 0 || y >= 122) return;
    gfx_px(121 - y, x, color);
}

/* ---------------- 字体 ---------------- */
static void px_cb(u8g2_font_t *u, int16_t x, int16_t y, int16_t len, uint8_t dir, uint16_t color) {
    (void)u;
    if (dir != 0 || len <= 0) return;
    if (s_land) {
        for (int i = 0; i < len; i++) lpx(x + i, y, (int)color);
    } else {
        for (int i = 0; i < len; i++) gfx_px(x + i, y, (int)color);
    }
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

/* ---------- 14×14 汉字点阵（u8g2 子集字库没收录的字走这里） ---------- */
static void rect(int x, int y, int w, int h, int color);

static int cjk_find(uint16_t u) {
    for (int i = 0; i < cjk14_count; i++) {
        if (cjk14_uni[i] == u) return i;
    }
    return -1;
}

/* 以左上角 (x,y) 画一个字 */
static void cjk_glyph(int idx, int x, int y, int color) {
    const unsigned char *g = cjk14_bits[idx];
    for (int r = 0; r < 14; r++) {
        unsigned v = ((unsigned)g[r * 2] << 8) | g[r * 2 + 1];
        if (!v) continue;
        for (int c = 0; c < 14; c++) {
            if (v & (0x8000u >> c)) rect(x + c, y + r, 1, 1, color);
        }
    }
}

static int cjk_w(const char *s) {
    const char *p = s;
    int w = 0;
    while (*p) {
        uint16_t e = utf8_next(&p);
        if (!e) break;
        w += (e < 0x80) ? 7 : 14;
    }
    return w;
}

static void cjk_text(const char *s, int x, int y, int color) {
    const char *p = s;
    uint16_t e;
    int pen = x;
    while ((e = utf8_next(&p)) != 0) {
        if (e < 0x80) { pen += 7; continue; }
        int idx = cjk_find(e);
        if (idx >= 0) cjk_glyph(idx, pen, y, color);
        pen += 14;
    }
}

static void cjk_center(const char *s, int cx, int y, int color) {
    cjk_text(s, cx - cjk_w(s) / 2, y, color);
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

static unsigned long long s_ticks;
static unsigned int s_tick_last;

static void timer0_start(void) {
    reg_tmr_ctrl &= ~FLD_TMR0_MODE;
    reg_tmr0_tick = 0;
    reg_tmr_sta = FLD_TMR_STA_TMR0;
    reg_tmr_ctrl |= FLD_TMR0_EN;
    s_tick_last = 0;
    s_ticks = 0;
}

/* reg_tmr0_tick 是 32 位、按 tick 频率回绕（2MHz 时约 36 分钟一圈）。
 * 直接把 tick 除以频率会让时间每圈倒退一次，这里用 64 位累加，回绕只丢不到一个 tick。 */
static void tick_poll(void) {
    unsigned int t = reg_tmr0_tick;
    s_ticks += (unsigned int)(t - s_tick_last);
    s_tick_last = t;
}

static unsigned int now_epoch(void) {
    tick_poll();
    return BUILD_EPOCH + (unsigned int)(s_ticks / CLOCK_TICK_HZ);
}

/* ---------------- 7 段 ---------------- */
static const uint8_t SEG[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};

static void rect(int x, int y, int w, int h, int color) {
    if (w <= 0 || h <= 0) return;
    if (s_land) {
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) lpx(x + i, y + j, color);
    } else {
        gfx_fill(x, y, w, h, color);
    }
}

static void seg_digit(int x, int y, int w, int h, int t, int d, int color) {
    uint8_t m = SEG[d % 10];
    int hh = h / 2;

    if (m & 0x01) rect(x + t, y, w - 2 * t, t, color);
    if (m & 0x02) rect(x + w - t, y + t, t, hh - t, color);
    if (m & 0x04) rect(x + w - t, y + hh, t, hh - t, color);
    if (m & 0x08) rect(x + t, y + h - t, w - 2 * t, t, color);
    if (m & 0x10) rect(x, y + hh, t, hh - t, color);
    if (m & 0x20) rect(x, y + t, t, hh - t, color);
    if (m & 0x40) rect(x + t, y + hh - t / 2, w - 2 * t, t, color);
}

static int dw_for(int d, int w, int w1) { return (d == 1) ? w1 : w; }

/* ---------------- 农历/节气文本 ---------------- */
static void lunar_text(int y, int m, int d, char *out) {
    static const char *const lm[12] = {"正月", "二月", "三月", "四月", "五月", "六月",
                                       "七月", "八月", "九月", "十月", "冬月", "腊月"};
    static const char *const lday[30] = {
        "初一", "初二", "初三", "初四", "初五", "初六", "初七", "初八", "初九", "初十",
        "十一", "十二", "十三", "十四", "十五", "十六", "十七", "十八", "十九", "二十",
        "廿一", "廿二", "廿三", "廿四", "廿五", "廿六", "廿七", "廿八", "廿九", "三十"
    };
    lunar_date_t ld;
    int n = 0;
    lunar_from_solar(y, m, d, &ld);
    if (ld.month <= 0) { out[0] = 0; return; }
    if (ld.is_leap) { out[n++] = (char)0xE9; out[n++] = (char)0x97; out[n++] = (char)0xB0; }
    const char *p = lm[(ld.month - 1) % 12];
    while (*p) out[n++] = *p++;
    p = lday[(ld.day - 1) % 30];
    while (*p) out[n++] = *p++;
    out[n] = 0;
}

static const char *wk_name(long days) {
    static const char *const wk[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    return wk[(int)((days + 4) % 7)];
}

/* ---------------- FACE 1：大字时间 ---------------- */
static void draw_face1(int y, int m, int d, long days, int hh, int mm) {
    char buf[32];
    s_land = 1;

    /* 顶部：日期 + 星期（横屏 250×122） */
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
    font_set(u8g2_font_wqy9_t_lunar);
    text_at(buf, 8, 12, GFX_BLACK);
    text_at(wk_name(days), 250 - 8 - text_w(wk_name(days)), 12, GFX_RED);

    /* 中间：超大时间 */
    int dw = 40, dw1 = 16, dh = 56, t = 7, gap = 6, col = 10, top = 28;
    int w0 = dw_for(hh / 10, dw, dw1), w1 = dw_for(hh % 10, dw, dw1);
    int w2 = dw_for(mm / 10, dw, dw1), w3 = dw_for(mm % 10, dw, dw1);
    int total = w0 + w1 + w2 + w3 + 3 * gap + col;
    int x = (250 - total) / 2;

    seg_digit(x, top, w0, dh, t, hh / 10, GFX_BLACK);
    x += w0 + gap;
    seg_digit(x, top, w1, dh, t, hh % 10, GFX_BLACK);
    x += w1 + gap;
    rect(x + col / 2 - 2, top + dh / 4, 4, 5, GFX_BLACK);
    rect(x + col / 2 - 2, top + dh / 2 + 4, 4, 5, GFX_BLACK);
    x += col + gap;
    seg_digit(x, top, w2, dh, t, mm / 10, GFX_BLACK);
    x += w2 + gap;
    seg_digit(x, top, w3, dh, t, mm % 10, GFX_BLACK);

    /* 底部：农历（左） + 距元旦天数（右） */
    lunar_text(y, m, d, buf);
    font_set(u8g2_font_wqy12_t_lunar);
    text_at(buf, 8, 106, GFX_BLACK);

    long target = lunar_days_from_civil(2027, 1, 1);
    int left = (int)(target - days);
    if (left > 0) {
        char c[24];
        int n = 0;
        const char *p = "距元旦";
        while (*p) c[n++] = *p++;
        char num[8];
        int k = 0;
        if (left >= 1000) num[k++] = (char)('0' + (left / 1000) % 10);
        if (left >= 100) num[k++] = (char)('0' + (left / 100) % 10);
        if (left >= 10) num[k++] = (char)('0' + (left / 10) % 10);
        num[k++] = (char)('0' + left % 10);
        for (int i = 0; i < k; i++) c[n++] = num[i];
        p = "天";
        while (*p) c[n++] = *p++;
        c[n] = 0;
        font_set(u8g2_font_wqy12_t_lunar);
        text_at(c, 250 - 8 - text_w(c), 106, GFX_RED);
    }
}

/* ---------------- FACE 2：倒计时 ---------------- */
static void draw_face2(int y, int m, int d, long days) {
    (void)y; (void)m; (void)d;
    char buf[32];

    long target = lunar_days_from_civil(CD_YEAR, CD_MONTH, CD_DAY);
    int left = (int)(target - days);
    if (left < 0) left = 0;

    font_set(u8g2_font_wqy12_t_lunar);
    text_center("距离", 64, 40, GFX_BLACK);
    text_center(CD_TITLE, 64, 62, GFX_RED);

    /* 三位大数字 */
    int dw = 34, dh = 120, t = 10, gap = 6, top = 78;
    int h = left / 100, te = (left / 10) % 10, o = left % 10;
    int x = 64 - (3 * dw + 2 * gap) / 2;
    seg_digit(x, top, dw, dh, t, h, GFX_BLACK);
    seg_digit(x + dw + gap, top, dw, dh, t, te, GFX_BLACK);
    seg_digit(x + 2 * (dw + gap), top, dw, dh, t, o, GFX_BLACK);

    font_set(u8g2_font_wqy9_t_lunar);
    text_center("天", 64, 228, GFX_BLACK);
}

/* ---------------- FACE 3：便签 ---------------- */
static void draw_face3(void) {
    /* 黑底标题条 */
    rect(0, 0, 128, 34, GFX_BLACK);
    font_set(u8g2_font_wqy12_t_lunar);
    text_center("备忘录", 64, 26, GFX_WHITE);

    static const char *const lines[] = {
        "1 会前 10 分钟到场",
        "2 带上会议资料",
        "3 手机调静音",
        "4 停车电话 13800000000",
    };
    font_set(u8g2_font_wqy9_t_lunar);
    for (int i = 0; i < 4; i++) {
        text_at(lines[i], 8, 70 + i * 30, GFX_BLACK);
    }
    rect(8, 74, 112, 1, GFX_RED);
}

/* ---------------- FACE 4：课程表（竖屏，旧版保留） ---------------- */
static void draw_face4(void) {
    rect(0, 0, 128, 30, GFX_BLACK);
    font_set(u8g2_font_wqy12_t_lunar);
    text_center("课程表", 64, 23, GFX_WHITE);

    static const char *const wk[5] = {"一", "二", "三", "四", "五"};
    const int x0 = 8, cw = 22, top = 30, rh = 30;

    font_set(u8g2_font_wqy9_t_lunar);
    for (int i = 0; i < 5; i++) {
        text_center(wk[i], x0 + i * cw + cw / 2, top + 17, GFX_RED);
    }
    rect(x0, top + 22, cw * 5, 1, GFX_BLACK);

    for (int r = 0; r < 6; r++) {
        int ry = top + 22 + rh * r;
        for (int c = 0; c < 5; c++) {
            const char *s = SCHED_TXT[r][c];
            if (s && s[0]) {
                text_center(s, x0 + c * cw + cw / 2, ry + 20, GFX_BLACK);
            }
        }
        rect(x0, ry + rh, cw * 5, 1, GFX_BLACK);
    }
    for (int c = 1; c < 5; c++) {
        rect(x0 + c * cw, top + 22, 1, rh * 6, GFX_BLACK);
    }
}

/* ---------------- FACE 5：停车牌（横屏 250×122） ---------------- */
static void draw_face5(void) {
    s_land = 1;

    /* 顶部黑条 */
    rect(0, 0, 250, 18, GFX_BLACK);
    cjk_text(PARK_TITLE, 6, 2, GFX_WHITE);
    cjk_text(PARK_SUB, 244 - cjk_w(PARK_SUB), 2, GFX_WHITE);

    /* 左栏：挪车电话（主体） */
    cjk_text(PARK_LABEL, 8, 26, GFX_BLACK);
    font_set(u8g2_font_helvB14_tn);
    text_at(PARK_PHONE, 8, 68, GFX_BLACK);
    rect(8, 76, 130, 2, GFX_RED);
    cjk_text(PARK_L1, 8, 88, GFX_BLACK);

    /* 右栏：两条提示 */
    rect(144, 26, 2, 82, GFX_RED);
    cjk_text(PARK_L2, 154, 38, GFX_RED);
    cjk_text(PARK_L3, 154, 72, GFX_BLACK);
}

/* ---------------- FACE 6：月历（横屏 250×122） ---------------- */
static int dim(int y, int m) {
    static const int dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2) {
        int leap = ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0)) ? 1 : 0;
        return 28 + leap;
    }
    return dm[(m - 1 + 12) % 12];
}

static void put_num(char *p, int v, int digits) {
    for (int i = digits - 1; i >= 0; i--) {
        p[i] = (char)('0' + v % 10);
        v /= 10;
    }
}

static void draw_face6(int y, int m, int d, long days) {
    char buf[32];
    s_land = 1;

    /* 顶部：2026年12月（左） + 农历（右） */
    put_num(buf, y, 4);
    buf[4] = 0;
    font_set(u8g2_font_wqy12_t_lunar);
    text_at(buf, 8, 13, GFX_BLACK);
    int hx = 8 + text_w(buf);
    text_at("年", hx, 13, GFX_BLACK); hx += text_w("年");
    put_num(buf, m, 2);
    buf[2] = 0;
    text_at(buf, hx, 13, GFX_RED);  hx += text_w(buf);
    text_at("月", hx, 13, GFX_RED);

    lunar_text(y, m, d, buf);
    text_at(buf, 250 - 8 - text_w(buf), 13, GFX_BLACK);
    rect(0, 17, 250, 1, GFX_BLACK);

    /* 星期表头 */
    static const char *const wk[7] = {"日", "一", "二", "三", "四", "五", "六"};
    const int cw = 35, by = 34, rh = 14;
    font_set(u8g2_font_wqy9_t_lunar);
    for (int i = 0; i < 7; i++) {
        text_center(wk[i], i * cw + cw / 2, 31, (i == 0 || i == 6) ? GFX_RED : GFX_BLACK);
    }

    long first = lunar_days_from_civil(y, m, 1);
    int wd = (int)((first + 4) % 7);          /* 0 = 周日 */
    int nd = dim(y, m);
    for (int day = 1; day <= nd; day++) {
        int idx = wd + day - 1;
        int col = idx % 7, row = idx / 7;
        int cx = col * cw + cw / 2;
        int ty = by + row * rh + 11;

        put_num(buf, day, 1 + (day >= 10));
        buf[1 + (day >= 10)] = 0;
        if (day == d) {
            rect(cx - 8, ty - 11, 17, 13, GFX_RED);
            text_center(buf, cx, ty, GFX_WHITE);
        } else {
            int color = (col == 0 || col == 6) ? GFX_RED : GFX_BLACK;
            text_center(buf, cx, ty, color);
        }
    }
}

/* ---------------- FACE 7：课程表（横屏 250×122） ---------------- */
static void draw_face7(void) {
    s_land = 1;
    const int x0 = 14, cw = 47, top = 15, rh = 15;

    /* 标题条：黑底白字，高度刚好一个 14px 字 */
    rect(0, 0, 250, 14, GFX_BLACK);
    cjk_text("课程表", 4, 0, GFX_WHITE);
    cjk_text("周一至周五", 250 - 4 - 5 * 14, 0, GFX_WHITE);

    /* 表头：一~五 */
    static const char *const wk[5] = {"一", "二", "三", "四", "五"};
    for (int i = 0; i < 5; i++) {
        cjk_center(wk[i], x0 + i * cw + cw / 2, top, GFX_RED);
    }

    /* 网格：6 行均分剩余 93px（15/16 交替） */
    rect(0, top - 1, 250, 1, GFX_BLACK);
    rect(0, top + 14, 250, 1, GFX_BLACK);
    for (int c = 0; c <= 5; c++) rect(x0 + c * cw, top, 1, 122 - top, GFX_BLACK);
    for (int r = 1; r <= 6; r++) rect(0, top + 14 + (r * 93) / 6, 250, 1, GFX_BLACK);

    /* 节次（左侧窄栏，用 9px 数字）+ 科目 */
    for (int r = 0; r < 6; r++) {
        char nb[2] = {(char)('1' + r), 0};
        int ry = top + 14 + (r * 93) / 6;
        font_set(u8g2_font_wqy9_t_lunar);
        text_center(nb, x0 / 2, ry + 12, GFX_BLACK);
        for (int c = 0; c < 5; c++) {
            const char *t = SCHED_TXT[r][c];
            if (t && t[0]) cjk_center(t, x0 + c * cw + cw / 2, ry + 1, GFX_BLACK);
        }
    }
}

static void led_init(void) {
    BM_SET(reg_gpio_func(LED_RED), LED_RED & 0xff);
    BM_SET(reg_gpio_func(LED_GRN), LED_GRN & 0xff);
    gpio_write(LED_RED, 1);
    gpio_write(LED_GRN, 1);
    gpio_set_output_en(LED_RED, 1);
    gpio_set_output_en(LED_GRN, 1);
}

static void draw_all(unsigned int t) {
    unsigned int local = t + (unsigned int)(CFG_TZ_HOURS * 3600);
    long days = (long)(local / 86400u);
    int sec = (int)(local % 86400u);
    int y, m, d;

    civil_from_days(days, &y, &m, &d);
    gfx_clear(GFX_WHITE);

#if FACE == 1
    draw_face1(y, m, d, days, sec / 3600, (sec / 60) % 60);
#elif FACE == 2
    draw_face2(y, m, d, days);
#elif FACE == 4
    (void)sec;
    draw_face4();
#elif FACE == 5
    (void)sec;
    draw_face5();
#elif FACE == 6
    (void)sec;
    draw_face6(y, m, d, days);
#elif FACE == 7
    (void)sec;
    draw_face7();
#else
    (void)sec;
    draw_face3();
#endif

    display_present();
}

static void wait_ms(int ms) {
    unsigned int t0 = reg_tmr0_tick;
    while ((reg_tmr0_tick - t0) < (unsigned int)ms * (CLOCK_TICK_HZ / 1000u)) { }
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
            if (t / 2u != hb) {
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
