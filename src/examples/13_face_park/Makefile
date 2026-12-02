TARGET = face_park

SRCS = main.c gfx.c lunar.c u8g2_font.c font_u8g2.c epd_bare.c display_bare.c cjk14.c

CFLAGS += -DBUILD_EPOCH=$(shell date +%s) -DFACE=5 -DCLOCK_REFRESH_MIN=180

include ../common/baremetal.mk
