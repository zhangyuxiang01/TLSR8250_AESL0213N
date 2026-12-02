/* PC 预览用的假 common.h：把 Telink 寄存器/GPIO 替换成内存变量 */
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdio.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef signed char s8;
typedef short s16;
typedef int s32;

#define _attribute_ram_code_

/* 寄存器桩 */
extern volatile uint32_t g_reg_tmr0_tick;
#define reg_tmr0_tick       (g_reg_tmr0_tick)
#define reg_tmr_ctrl        (g_dummy32)
#define reg_tmr_sta         (g_dummy32)
#define FLD_TMR0_MODE       0
#define FLD_TMR0_EN         0
#define FLD_TMR_STA_TMR0    0
#define reg_irq_en          (g_dummy8)
#define REG_ADDR32(a)       (g_dummy32)
#define REG_ADDR16(a)       (g_dummy16)
#define REG_ADDR8(a)        (g_dummy8)

extern volatile uint32_t g_dummy32;
extern volatile uint16_t g_dummy16;
extern volatile uint8_t  g_dummy8;

/* GPIO 桩 */
#define GPIO_PA0 0
#define GPIO_PB4 4
#define GPIO_PB5 5
#define AS_GPIO  0
#define BM_SET(a, b)  ((void)0)
#define reg_gpio_func(x) (&g_dummy8)
static inline void gpio_write(int pin, int v) { (void)pin; (void)v; }
static inline int  gpio_read(int pin) { (void)pin; return 1; }
static inline void gpio_set_output_en(int pin, int v) { (void)pin; (void)v; }
static inline void gpio_set_func(int pin, int f) { (void)pin; (void)f; }
