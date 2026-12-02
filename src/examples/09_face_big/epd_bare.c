/*
 * SSD1680 2.13" 三色屏裸机驱动（06_calendar 用）
 * 引脚与初始化流程来自 AS-D/tlsr8250_calendar_tag 的 epd_ssd1680.c，
 * 改为直接操作寄存器，不依赖 Telink SDK 的 gpio/timer 模块。
 */
#include "common.h"
#include "analog.h"
#include "epd_bare.h"

#define EPD_PWR   GPIO_PB1
#define EPD_CS    GPIO_PD2
#define EPD_DC    GPIO_PD3
#define EPD_RST   GPIO_PA1
#define EPD_CLK   GPIO_PD7
#define EPD_MOSI  GPIO_PB7
#define EPD_BUSY  GPIO_PA0

#define PLANE_BYTES (128 * 250 / 8)

static int g_busy_ticks;

/* 系统时钟已切到 16MHz 晶振，BUSY 判定必须按真实毫秒算：
 * 用 reg_tmr0_tick（16MHz）而不是 delay_ms 计数循环，
 * 否则循环计数在不同时钟下含义不同，三色屏分段释放 BUSY 时会提前断电，
 * 表现就是"屏上画面一直不变"。 */
static unsigned int tick_now(void) { return REG_ADDR32(0x630); }

static void wait_busy_ms(int min_ms, int low_ms, int timeout_ms) {
    unsigned int t0 = tick_now();
    unsigned int last_busy = 0;
    g_busy_ticks = 0;
    for (;;) {
        unsigned int el = (tick_now() - t0) / 16000u;   /* 16MHz -> ms */
        if (el >= (unsigned int)timeout_ms) break;
        if (EPD_ReadBusyRaw()) {
            last_busy = el;
        } else if (el >= (unsigned int)min_ms && (el - last_busy) >= (unsigned int)low_ms) {
            break;
        }
        g_busy_ticks++;
    }
}

static void delay_us(u32 us) {
    volatile u32 n = us * 3;
    while (n--) {
        __asm__ volatile("tnop");
    }
}

static void delay_ms(u32 ms) {
    while (ms--) {
        delay_us(1000);
    }
}

static void pin_out(GPIO_PinTypeDef pin, int v) {
    u8 bit = pin & 0xff;
    BM_SET(reg_gpio_func(pin), bit);
    gpio_write(pin, v);
    gpio_set_output_en(pin, 1);
}

static void pin_in(GPIO_PinTypeDef pin) {
    u8 bit = pin & 0xff;
    BM_SET(reg_gpio_func(pin), bit);
    gpio_set_output_en(pin, 0);
    if ((pin >> 8) == 0) {
        BM_SET(reg_gpio_ie(pin), bit);
    } else if ((pin >> 8) == 1) {
        analog_write(areg_gpio_pb_ie, analog_read(areg_gpio_pb_ie) | bit);
    } else if ((pin >> 8) == 2) {
        analog_write(areg_gpio_pc_ie, analog_read(areg_gpio_pc_ie) | bit);
    } else {
        BM_SET(reg_gpio_ie(pin), bit);
    }
}

static void spi_byte(u8 b) {
    for (int i = 0; i < 8; i++) {
        gpio_write(EPD_CLK, 0);
        gpio_write(EPD_MOSI, (b & 0x80) ? 1 : 0);
        delay_us(2);
        gpio_write(EPD_CLK, 1);
        delay_us(2);
        b <<= 1;
    }
    gpio_write(EPD_CLK, 0);
}

static void cmd(u8 c) {
    gpio_write(EPD_DC, 0);
    gpio_write(EPD_CS, 0);
    spi_byte(c);
    gpio_write(EPD_CS, 1);
}

static void data(u8 d) {
    gpio_write(EPD_DC, 1);
    gpio_write(EPD_CS, 0);
    spi_byte(d);
    gpio_write(EPD_CS, 1);
}

int EPD_ReadBusyRaw(void) { return gpio_read(EPD_BUSY) ? 1 : 0; }
int EPD_GetBusyTicks(void) { return g_busy_ticks; }

void EPD_InitGpio(void) {
    pin_out(EPD_CS, 1);
    pin_out(EPD_DC, 1);
    pin_out(EPD_RST, 1);
    pin_out(EPD_CLK, 0);
    pin_out(EPD_MOSI, 0);
    pin_in(EPD_BUSY);
    /* PA0 1M 上拉（模拟寄存器 0x0e 低 2 位，1 = 1M） */
    analog_write(0x0e, (analog_read(0x0e) & 0xFC) | 0x01);

    pin_out(EPD_PWR, 0);
    gpio_write(EPD_PWR, 1);
    delay_ms(20);
}

void EPD_Reset(void) {
    gpio_write(EPD_RST, 0);
    delay_ms(10);
    gpio_write(EPD_RST, 1);
    delay_ms(10);
}

void EPD_Init(void) {
    cmd(0x12);
    delay_ms(10);

    cmd(0x01); data(0xF9); data(0x00); data(0x00);
    cmd(0x11); data(0x01);
    cmd(0x44); data(0x00); data(0x0F);
    cmd(0x45); data(0xF9); data(0x00); data(0x00); data(0x00);
    cmd(0x3C); data(0x05);
    cmd(0x18); data(0x80);
}

static void write_plane(u8 ram_cmd, const u8 *buf) {
    cmd(0x4E); data(0x00);
    cmd(0x4F); data(0xF9); data(0x00);
    cmd(ram_cmd);
    gpio_write(EPD_DC, 1);
    gpio_write(EPD_CS, 0);
    for (int i = 0; i < PLANE_BYTES; i++) {
        spi_byte(buf[i]);
    }
    gpio_write(EPD_CS, 1);
}

void EPD_Display(const u8 *bw, const u8 *red) {
    static const u8 zero[PLANE_BYTES] = {0};

    write_plane(0x24, bw ? bw : zero);
    write_plane(0x26, red ? red : zero);

    cmd(0x22); data(0xF7);
    cmd(0x20);
    delay_ms(10);

    /* 三色全刷 BUSY 会分段释放：连续低 2s 才算结束。
     * 注意：这里是"计数循环"计时，只有 delay_ms(1) 真是 1ms 时才是 2 秒；
     * 本工程未初始化系统时钟（跑复位默认时钟），实际比标称慢约 8 倍，
     * 计数也就相应变长——现场是靠这个长计数才刷得完，别改成 tick 计时。 */
    g_busy_ticks = 0;
    int low_run = 0;
    for (int t = 0; t < EPD_BUSY_TIMEOUT_MS; t++) {
        if (EPD_ReadBusyRaw()) {
            low_run = 0;
        } else {
            low_run++;
            if (low_run >= 2000) break;
        }
        delay_ms(1);
        g_busy_ticks++;
    }
}

void EPD_DisplayPartial(int x0, int x1, int y0, int y1,
                        const uint8_t *bw, const uint8_t *red) {
    int rows = y1 - y0 + 1;
    int bytes = rows * ((x1 >> 3) - (x0 >> 3) + 1);

    cmd(0x44); data((u8)(x0 >> 3)); data((u8)(x1 >> 3));
    cmd(0x45); data((u8)(y0 & 0xff)); data((u8)(y0 >> 8));
               data((u8)(y1 & 0xff)); data((u8)(y1 >> 8));

    for (int pass = 0; pass < 2; pass++) {
        const u8 *p = pass ? red : bw;
        cmd(0x4E); data((u8)(x0 >> 3));
        cmd(0x4F); data((u8)(y0 & 0xff)); data((u8)(y0 >> 8));
        cmd(pass ? 0x26 : 0x24);
        gpio_write(EPD_DC, 1);
        gpio_write(EPD_CS, 0);
        for (int i = 0; i < bytes; i++) spi_byte(p ? p[i] : 0x00);
        gpio_write(EPD_CS, 1);
    }

    cmd(0x22); data(0xFF);   /* 2 = 局部刷新，LUT 取 OTP */
    cmd(0x20);

    g_busy_ticks = 0;
    int low_run = 0;
    for (int t = 0; t < 8000; t++) {
        if (EPD_ReadBusyRaw()) low_run = 0;
        else if (++low_run >= 300) break;
        delay_ms(1);
        g_busy_ticks++;
    }
}

void EPD_DeInit(void) {
    cmd(0x10); data(0x01);
    delay_ms(2);
    gpio_write(EPD_PWR, 0);
}
