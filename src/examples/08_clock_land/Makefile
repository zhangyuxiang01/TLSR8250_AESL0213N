TARGET = clockland

SRCS = main.c gfx.c lunar.c u8g2_font.c font_u8g2.c epd_bare.c display_bare.c

CFLAGS += -DBUILD_EPOCH=$(shell date +%s)

include ../common/baremetal.mk
