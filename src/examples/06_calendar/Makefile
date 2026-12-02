TARGET = calendar

SRCS = main.c gfx.c calendar.c lunar.c u8g2_font.c font_u8g2.c epd_bare.c display_bare.c

CFLAGS += -DBUILD_EPOCH=$(shell date +%s)

include ../common/baremetal.mk
