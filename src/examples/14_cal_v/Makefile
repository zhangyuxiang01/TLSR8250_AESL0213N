TARGET = cal_v

SRCS = main.c gfx.c lunar.c u8g2_font.c font_u8g2.c epd_bare.c display_bare.c cjk14.c

CFLAGS += -DBUILD_EPOCH=$(shell date +%s) -DFACE=6 -DCLOCK_REFRESH_MIN=60

include ../common/baremetal.mk
