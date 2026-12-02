/*
 * 06_calendar —— 2.13" 三色墨水屏月历（裸机版）
 *
 * 版式/农历/字体来自 AS-D/tlsr8250_calendar_tag，改为不依赖 BLE SDK：
 *   - 时间起点 = 编译时的 BUILD_EPOCH（UTC 秒），上电后按系统定时器走时；
 *   - 开机画一次当月月历；
 *   - 之后每分钟查一次，跨天（按 CFG_TZ_HOURS 时区）重画一次。
 *
 * 时间没有 RTC 备份，断电重上电会回到编译时刻；要准就重新编译或用
 * 07_clock 里的对时方案。
 */
#include "common.h"
#include "gfx.h"
#include "calendar.h"
#include "epd_bare.h"

#ifndef BUILD_EPOCH
#define BUILD_EPOCH 1764547200u   /* 2026-12-01 00:00:00 UTC 兜底 */
#endif

#define LED_RED GPIO_PB4
#define LED_GRN GPIO_PB5

extern void display_present(void);

static unsigned int now_epoch(void) {
    /* 系统定时器 16MHz，1 秒 = 16,000,000 tick */
    static unsigned int t0;
    static int inited;
    if (!inited) {
        t0 = REG_ADDR32(0x740);
        inited = 1;
        return BUILD_EPOCH;
    }
    return BUILD_EPOCH + (REG_ADDR32(0x740) - t0) / 16000000u;
}

static void led_init(void) {
    BM_SET(reg_gpio_func(LED_RED), LED_RED & 0xff);
    BM_SET(reg_gpio_func(LED_GRN), LED_GRN & 0xff);
    gpio_write(LED_RED, 1);
    gpio_write(LED_GRN, 1);
    gpio_set_output_en(LED_RED, 1);
    gpio_set_output_en(LED_GRN, 1);
}

static void draw_and_show(unsigned int epoch) {
    EPD_InitGpio();
    EPD_Reset();
    EPD_Init();

    calendar_draw(epoch);
    display_present();

    EPD_DeInit();
}

_attribute_ram_code_ int main(void) {
    reg_irq_en = 0;
    REG_ADDR32(0x60) = 0xff000000;
    REG_ADDR16(0x64) = 0xffff;
    REG_ADDR8(0x622) = 0;   /* 关看门狗 */

    led_init();

    unsigned int epoch = now_epoch();
    draw_and_show(epoch);

    unsigned int last_day = (epoch + (unsigned int)(CFG_TZ_HOURS * 3600)) / 86400u;

    while (1) {
        /* 粗粒度轮询：每 ~30s 一次，够跨天判断，也不费电 */
        for (volatile int i = 0; i < 3000000; i++) {
            __asm__ volatile("tnop");
        }
        epoch = now_epoch();
        unsigned int day = (epoch + (unsigned int)(CFG_TZ_HOURS * 3600)) / 86400u;
        if (day != last_day) {
            last_day = day;
            draw_and_show(epoch);
        }
    }
}
