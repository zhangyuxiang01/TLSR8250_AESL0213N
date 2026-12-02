#include "common.h"
#include "analog.h"
#include "clock.h"

/*
 * AESL0213N-8250-V1.1 点屏固件（SSD1680 版，03_epd_probe）
 *
 * 参考 https://github.com/AS-D/tlsr8250_calendar_tag 的 SSD1680 驱动：
 *   - 这块 2.13" 三色屏是 SSD1680 类控制器，不是 UC8151/HINK；
 *   - BUSY 高电平 = 正在刷新，空闲为低；
 *   - 初始化流程：0x12 软复位 -> 0x01/0x11/0x44/0x45/0x3C/0x18；
 *   - 显存：0x24 黑白平面、0x26 红色平面，各 4000 字节；
 *   - 刷新：0x22 0xF7 -> 0x20，等 BUSY 拉高再释放（最长 30s）。
 *
 * 画面：上 1/3 白、中 1/3 黑、下 1/3 红。
 * LED：刷新期间绿灯常亮；结束后绿灯慢闪 = BUSY 有翻转（屏活着），
 *      红灯快闪 = 30s 内 BUSY 从未拉高（没响应）。
 */

#define EPD_PWR   GPIO_PB1
#define EPD_CS    GPIO_PD2
#define EPD_DC    GPIO_PD3
#define EPD_RST   GPIO_PA1
#define EPD_CLK   GPIO_PD7
#define EPD_MOSI  GPIO_PB7
#define EPD_BUSY  GPIO_PA0

#define LED_RED   GPIO_PB4
#define LED_GRN   GPIO_PB5

#define WIDTH     128
#define HEIGHT    250
#define ROW_BYTES (WIDTH / 8)          /* 16 */
#define PLANE     (ROW_BYTES * HEIGHT) /* 4000 */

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

static void pin_as_output(GPIO_PinTypeDef pin, int init_val) {
    u8 bit = pin & 0xff;
    BM_SET(reg_gpio_func(pin), bit);
    gpio_write(pin, init_val);
    gpio_set_output_en(pin, 1);
}

static void pin_as_input(GPIO_PinTypeDef pin) {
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

static void spi_write_byte(u8 b) {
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

/* SSD1680：BUSY 高 = 忙，低 = 空闲。三色全刷时 BUSY 会分段释放，
 * 必须“连续低 2 秒”才算刷完，否则会在中途断电把画面打断。 */
static int epd_wait_refresh(u32 timeout_ms) {
    int seen = 0;
    u32 low_run = 0;
    for (u32 t = 0; t < timeout_ms; t += 10) {
        if (gpio_read(EPD_BUSY)) {
            seen = 1;
            low_run = 0;
        } else {
            low_run += 10;
            if (seen && low_run >= 2000) {
                return 1;
            }
        }
        delay_ms(10);
    }
    return seen ? 1 : 0;
}

static int epd_wait_busy(u32 timeout_ms) {
    for (u32 t = 0; t < timeout_ms; t += 5) {
        if (gpio_read(EPD_BUSY)) {
            return 1;
        }
        delay_ms(5);
    }
    return 0;
}

static void led_blink(GPIO_PinTypeDef led, int count, u32 on_ms, u32 off_ms) {
    for (int i = 0; i < count; i++) {
        gpio_write(led, 0);
        delay_ms(on_ms);
        gpio_write(led, 1);
        delay_ms(off_ms);
    }
}

static void epd_gpio_init(void) {
    pin_as_output(EPD_CS, 1);
    pin_as_output(EPD_DC, 1);
    pin_as_output(EPD_RST, 1);
    pin_as_output(EPD_CLK, 0);
    pin_as_output(EPD_MOSI, 0);
    pin_as_input(EPD_BUSY);
    /* PA0 内部 1M 上拉：BUSY 不能悬空（模拟寄存器 0x0e 低 2 位，1 = 1M） */
    analog_write(0x0e, (analog_read(0x0e) & 0xFC) | 0x01);

    pin_as_output(EPD_PWR, 0);
    gpio_write(EPD_PWR, 1);   /* PB1 高 = 屏通电 */
    delay_ms(20);
}

static void epd_reset(void) {
    gpio_write(EPD_RST, 0);
    delay_ms(10);
    gpio_write(EPD_RST, 1);
    delay_ms(10);
}

static void epd_init(void) {
    epd_cmd(0x12);            /* 软复位 */
    delay_ms(10);
    epd_wait_busy(3000);

    epd_cmd(0x01);            /* 驱动输出：296 行 */
    epd_data(0xF9);
    epd_data(0x00);
    epd_data(0x00);

    epd_cmd(0x11);            /* 数据入口：X/Y 递增 */
    epd_data(0x01);

    epd_cmd(0x44);            /* RAM X 窗口 0..15 */
    epd_data(0x00);
    epd_data(0x0F);

    epd_cmd(0x45);            /* RAM Y 窗口：249 起 */
    epd_data(0xF9);
    epd_data(0x00);
    epd_data(0x00);
    epd_data(0x00);

    epd_cmd(0x3C);            /* 边框波形：floating */
    epd_data(0x05);

    epd_cmd(0x18);            /* 内部温度传感器 */
    epd_data(0x80);
}

static void epd_load_bars(void) {
    /* 黑白平面：0 = 白，1 = 黑 */
    epd_cmd(0x4E); epd_data(0x00);
    epd_cmd(0x4F); epd_data(0xF9); epd_data(0x00);
    epd_cmd(0x24);
    gpio_write(EPD_DC, 1);
    gpio_write(EPD_CS, 0);
    for (int y = 0; y < HEIGHT; y++) {
        u8 v = (y >= 83 && y < 166) ? 0xFF : 0x00;
        for (int x = 0; x < ROW_BYTES; x++) {
            spi_write_byte(v);
        }
    }
    gpio_write(EPD_CS, 1);

    /* 红色平面：1 = 红 */
    epd_cmd(0x4E); epd_data(0x00);
    epd_cmd(0x4F); epd_data(0xF9); epd_data(0x00);
    epd_cmd(0x26);
    gpio_write(EPD_DC, 1);
    gpio_write(EPD_CS, 0);
    for (int y = 0; y < HEIGHT; y++) {
        u8 v = (y >= 166) ? 0xFF : 0x00;
        for (int x = 0; x < ROW_BYTES; x++) {
            spi_write_byte(v);
        }
    }
    gpio_write(EPD_CS, 1);
}

_attribute_ram_code_ int main(void) {
    reg_irq_en = 0;
    REG_ADDR32(0x60) = 0xff000000;
    REG_ADDR16(0x64) = 0xffff;
    REG_ADDR8(0x622) = 0; /* Disable watchdog */

    pin_as_output(LED_RED, 1);
    pin_as_output(LED_GRN, 1);

    led_blink(LED_RED, 1, 150, 100);
    led_blink(LED_GRN, 1, 150, 100);

    epd_gpio_init();
    epd_reset();
    epd_init();
    epd_load_bars();

    gpio_write(LED_GRN, 0);
    epd_cmd(0x22);
    epd_data(0xF7);
    epd_cmd(0x20);
    delay_ms(10);
    int ok = epd_wait_refresh(40000);

    epd_cmd(0x10);            /* 深睡 */
    epd_data(0x01);
    delay_ms(5);
    gpio_write(EPD_PWR, 0);
    gpio_write(LED_GRN, 1);

    while (1) {
        if (ok) {
            led_blink(LED_GRN, 1, 500, 1000);
        } else {
            led_blink(LED_RED, 1, 150, 150);
        }
    }
}
