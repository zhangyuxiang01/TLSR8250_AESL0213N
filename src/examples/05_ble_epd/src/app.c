#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "stack/ble/service/ble_ll_ota.h"
#include "app_config.h"
#include "epd.h"
#include "vbat.h"
#include "cjk14.h"

/*
 * ZK_TESR21S_V2.1 (AESL0213C-TLSR8250) InkCard BLE 5.0 E-Paper Firmware
 *
 * - iOS (Bluefy / SHX) + Android + Desktop Chrome/Edge compatible!
 * - Chunk size: 128B payload (131B ATT write < iOS 182B MTU ceiling).
 * - Service 0xFE01 / Characteristic 0xFE02 (READ | WRITE | WRITE_WITHOUT_RSP | NOTIFY):
 *     0x01 START  : [0x01, mode(0=raw), total_len(u16 LE), crc32(u32 LE)]
 *                   -> Notify [0x81, status(0=OK,1=BUSY,2=BAD), chunk(128), vbat_lo, vbat_hi, low_bat]
 *     0x02 DATA   : [0x02, seq(u16 LE), payload(1..128B)]
 *                   -> Notify [0x82, status(0=OK,1=ERR), seq_lo, seq_hi]
 *     0x03 COMMIT : [0x03]
 *                   -> Notify [0x83, status(0=REFRESHING,1=CRC_ERR,2=BAD_STATE)]
 *                   -> (when EPD finishes ~15s later) Notify [0x84, status(0=OK,1=TIMEOUT), vbat_lo, vbat_hi, low_bat]
 *     0x04 INFO   : [0x04]
 *                   -> Notify [0x85, fw_maj(1), fw_min(0), state(0=IDLE,1=RX,2=REFRESH), vbat_lo, vbat_hi, low_bat, 122, 0, 250, 0]
 * - Built-in Telink BLE OTA Service (0x1912 / 0x2B12).
 * - Idle 16K Deep Retention sleep (1s advertising interval) + EPD power cutoff.
 * - Low-battery detection (< 2550 mV for CR2450): Red LED blink + low_bat flag in protocol.
 */

#define FW_VER_MAJOR      1
#define FW_VER_MINOR      7
#define FACTORY_MAC_ADDR  0x76000
/* 图片持久化：放在 0x50000（避开 OTA bank 0x20000 和出厂 MAC 0x76000） */
#define IMG_HDR_ADDR      0x50000
#define IMG_DATA_ADDR     0x51000
#define IMG_MAGIC         0x31445045u   /* "EPD1" */
#define IMG_TIME_ADDR     0x4F000
#define CHUNK_SIZE        160
#define LOW_BAT_MV        2550
#define CRIT_BAT_MV       2450
#define RECOVER_BAT_MV    2600
#define VBAT_POLL_TICKS   3600 /* ~1 hour at 1s ADV deep-retention wakeups */
#define MY_RF_POWER_INDEX RF_POWER_P3p01dBm

#define LED_RED           GPIO_PB4
#define LED_GRN           GPIO_PB5

/* BLE RX/TX FIFOs in 16K retention RAM (RX 200B fits 131B DATA + 185B iOS MTU) */
_attribute_data_retention_ u8 blt_rxfifo_b[200 * 4] = {0};
_attribute_data_retention_ my_fifo_t blt_rxfifo = {
    200, 4, 0, 0, blt_rxfifo_b,
};

_attribute_data_retention_ u8 blt_txfifo_b[64 * 8] = {0};
_attribute_data_retention_ my_fifo_t blt_txfifo = {
    64, 8, 0, 0, blt_txfifo_b,
};

/* Retained identity & battery state across Deep Retention */
_attribute_data_retention_ static u8  s_mac[6];
_attribute_data_retention_ static u8  s_dev_name[16] = "InkCard_0000";
_attribute_data_retention_ static u16 s_vbat_mv = 3000;
_attribute_data_retention_ static u16 s_epd_ccc = 0;
_attribute_data_retention_ static u8  s_lowbat_screen_shown = 0;
_attribute_data_retention_ static u16 s_vbat_poll_cnt = 0;

/* Runtime state (cleared/idle across deep sleep) */
static volatile int s_ble_connected   = 0;
static volatile int s_ota_active      = 0;
static volatile int s_rx_active       = 0;
static volatile int s_pending_refresh = 0;
/* 刷屏过程中被要求重画（对时/切版面/改文字）：先记一笔，等当前这次刷完再画，
 * 否则会直接改写 s_img_buf，而 epd 正在按行读它 → 屏幕出撕裂/半张图。 */
static volatile int s_draw_req = 0;

static u8  s_rx_mode      = 0;
static u16 s_expected_len = 0;
static u32 s_expected_crc = 0;

static u8 s_mode;   /* 0=图片模式，1=时间模式 */
#define MODE_IMAGE 0
#define MODE_TIME  1
#define MODE_MIX   2   /* 图片打底 + 底部时间条 */
#define MODE_CAL   3   /* 月历横屏 */
#define MODE_SCHED 4   /* 课程表横屏 */
#define MODE_PARK  5   /* 停车牌横屏 */
static u32 s_epoch = 0;
/* 注意：clock_time() 是 16MHz 的 32 位计数器，2^32/16MHz = 268.4 秒就会回绕一圈。
 * 直接用 (clock_time() - t0) 算秒数，每 4.5 分钟时间就倒退一次（实测 39 分钟只走 5 分钟）。
 * 这里用 u32 差分把 tick 累加进 64 位，永远不丢。 */
static u32 s_tick_acc = 0;   /* 累加里不满一秒的 tick 余数 */
static u32 s_sec_acc = 0;    /* 对时之后走过的整秒数 */
static u32 s_tick_last = 0;
static u32 s_last_min = 0xFFFFFFFF;
static u32 s_refresh_t0 = 0;
static u8  s_last_partial = 0;
static u8  s_time_full = 1;      /* 时间屏下一次是否要整屏刷（切模式/跨天/定期清残影） */
#define TIME_REFRESH_STEP_MIN 5  /* 时间屏多久刷一次（分钟）：1=每分钟，5=每 5 分钟，60=每小时 */
static u32 s_last_day = 0;
static u32 s_full_cnt = 0;
static void img_save(u32 crc);
static int  img_load(void);
static void time_draw_strip(u8 *bw, u8 *red);
static void time_draw(u8 *bw, u8 *red);
static void time_save(u8 mode, u32 epoch);
static u32  time_now(void);
static void time_reset(void);
static void face_draw(u32 epoch);
static void txt_load(void);

/* Normal SRAM buffers (not retention RAM): RX staging + 8000B decoded EPD framebuffer */
static u8 s_rx_buf[EPD_TOTAL_BYTES];
static u8 s_img_buf[EPD_TOTAL_BYTES];

/* 可编辑文字（课程表 / 停车牌），实现见文件后半部分 */
#define TXT_ADDR   0x4E000UL
#define TXT_MAGIC  0x54585431u
#define TXT_MAX    600
#define TXT_CHUNK  160
static char s_txt[TXT_MAX];
static u16  s_txt_len;
static u8   s_txt_rx_active;
static u16  s_txt_rx_len;
static u32  s_txt_rx_crc;
static void txt_parse(void);
static void txt_load(void);
static void txt_save(void);
static int  txt_missing(void);

/* Characteristic backing buffers */
static u8 s_epd_char_val[20] = {0};
static u8 s_ota_val[20]      = {0};

/* ---------------- GATT Attribute Table ---------------- */
static const u16 primaryServiceUUID = GATT_UUID_PRIMARY_SERVICE;
static const u16 characterUUID      = GATT_UUID_CHARACTER;
static const u16 clientCharCfgUUID  = GATT_UUID_CLIENT_CHAR_CFG;
static const u16 userDescUUID       = GATT_UUID_CHAR_USER_DESC;

static const u16 gapServiceUUID     = SERVICE_UUID_GENERIC_ACCESS;
static const u16 devNameUUID        = GATT_UUID_DEVICE_NAME;
static const u16 appearanceUUID     = GATT_UUID_APPEARANCE;
static const u16 my_appearance      = 0x0000;

static const u16 epdServiceUUID     = 0xFE01;
static const u16 epdCharUUID        = 0xFE02;

static const u8 otaServiceUUID[16]  = TELINK_OTA_UUID_SERVICE;
static const u8 otaCharUUID[16]     = TELINK_SPP_DATA_OTA;
static const u8 otaDescStr[]        = "OTA";

static const u8 propRWNotify        = CHAR_PROP_READ | CHAR_PROP_WRITE | CHAR_PROP_WRITE_WITHOUT_RSP | CHAR_PROP_NOTIFY;
static const u8 propOTA             = CHAR_PROP_READ | CHAR_PROP_WRITE_WITHOUT_RSP;

static const u8 gapNameCharVal[5] = {
    CHAR_PROP_READ,
    U16_LO(3), U16_HI(3),
    U16_LO(GATT_UUID_DEVICE_NAME), U16_HI(GATT_UUID_DEVICE_NAME)
};
static const u8 gapAppearanceCharVal[5] = {
    CHAR_PROP_READ,
    U16_LO(5), U16_HI(5),
    U16_LO(GATT_UUID_APPEARANCE), U16_HI(GATT_UUID_APPEARANCE)
};

enum {
    ATT_H_START = 0,
    /* GAP: 1..5 */
    GAP_PS_H,
    GAP_NAME_CD_H,
    GAP_NAME_DP_H,
    GAP_APPEAR_CD_H,
    GAP_APPEAR_DP_H,
    /* InkCard EPD: 6..9 */
    EPD_PS_H,
    EPD_CHAR_CD_H,
    EPD_CHAR_DP_H,
    EPD_CHAR_CCC_H,
    /* Telink OTA: 10..13 */
    OTA_PS_H,
    OTA_CD_H,
    OTA_DP_H,
    OTA_DESC_H,
    ATT_END_H,
};

/* ---------------- Helpers ---------------- */
static u32 calc_crc32(const u8 *data, u32 len) {
    u32 crc = 0xFFFFFFFFu;
    for (u32 i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

/*
 * Decode InkCard RLE stream into dst (expected exactly dst_len bytes):
 *   0x00..0x7F: literal copy of (h + 1) bytes (1..128)
 *   0x80..0xFF: repeat next byte ((h - 128) + 2) times (2..129)
 * Returns decoded byte count on success, or -1 on malformed/overflow input.
 */
static int rle_decode(const u8 *src, int src_len, u8 *dst, int dst_len) {
    int si = 0, di = 0;
    while (si < src_len) {
        u8 h = src[si++];
        if (h < 0x80) {
            int count = (int)h + 1;
            if (si + count > src_len || di + count > dst_len) return -1;
            memcpy(dst + di, src + si, (unsigned int)count);
            si += count;
            di += count;
        } else {
            int count = (int)(h - 0x80) + 2;
            if (si >= src_len || di + count > dst_len) return -1;
            u8 val = src[si++];
            memset(dst + di, val, (unsigned int)count);
            di += count;
        }
    }
    return di;
}

static u8 is_low_battery(u16 mv) {
    return (mv > 0 && mv < LOW_BAT_MV) ? 1 : 0;
}

static void led_set(GPIO_PinTypeDef led, int on) {
    gpio_set_func(led, AS_GPIO);
    gpio_set_output_en(led, 1);
    gpio_write(led, on ? 0 : 1);
}

static void leds_off(void) {
    led_set(LED_RED, 0);
    led_set(LED_GRN, 0);
}

static void led_blink(GPIO_PinTypeDef led, int count, u32 on_us, u32 off_us) {
    gpio_set_func(led, AS_GPIO);
    gpio_set_output_en(led, 1);
    for (int i = 0; i < count; i++) {
        gpio_write(led, 0);
        sleep_us(on_us);
        gpio_write(led, 1);
        sleep_us(off_us);
#if (MODULE_WATCHDOG_ENABLE)
        wd_clear();
#endif
    }
}

static void send_notify(const u8 *buf, int len) {
    if (!s_ble_connected) return;
    bls_att_pushNotifyData(EPD_CHAR_DP_H, (u8 *)buf, len);
}

static void update_pm_mask(void) {
    if (s_ble_connected || s_ota_active || s_pending_refresh || epd_is_busy() || s_mode != MODE_IMAGE) {
        bls_pm_setSuspendMask(SUSPEND_DISABLE);
    } else {
        bls_pm_setSuspendMask(SUSPEND_ADV | DEEPSLEEP_RETENTION_ADV);
    }
}

/* ---------------- GATT Callbacks ---------------- */
static int epd_ccc_write(void *p) {
    rf_packet_att_write_t *pw = (rf_packet_att_write_t *)p;
    if (pw->l2capLen >= 5) {
        u8 *v = &pw->value;
        s_epd_ccc = (u16)(v[0] | (v[1] << 8));
    }
    return 0;
}

static int epd_char_write(void *p) {
    rf_packet_att_write_t *pw = (rf_packet_att_write_t *)p;
    int len = (int)pw->l2capLen - 3;
    if (len < 1) return 0;
    const u8 *d = &pw->value;
    u8 op = d[0];

    if (op == 0x01) {
        /* START: [0x01, mode, total_len(u16 LE), crc32(u32 LE)] */
        s_vbat_mv = vbat_read_mv();
        u8 resp[6] = {
            0x81, 0, CHUNK_SIZE,
            (u8)(s_vbat_mv & 0xFF), (u8)(s_vbat_mv >> 8),
            is_low_battery(s_vbat_mv)
        };
        if (epd_is_busy() || s_pending_refresh) {
            resp[1] = 1; /* BUSY */
            send_notify(resp, sizeof(resp));
            return 0;
        }
        if (len < 8 || (d[1] != 0 && d[1] != 1)) {
            resp[1] = 2; /* BAD_PARAM */
            send_notify(resp, sizeof(resp));
            return 0;
        }
        u8 mode = d[1];
        u16 total_len = (u16)(d[2] | (d[3] << 8));
        u32 crc = (u32)d[4] | ((u32)d[5] << 8) | ((u32)d[6] << 16) | ((u32)d[7] << 24);
        if ((mode == 0 && total_len != EPD_TOTAL_BYTES) ||
            (mode == 1 && (total_len == 0 || total_len > EPD_TOTAL_BYTES))) {
            resp[1] = 2; /* BAD_LEN */
            send_notify(resp, sizeof(resp));
            return 0;
        }
        s_rx_mode = mode;
        s_expected_len = total_len;
        s_expected_crc = crc;
        s_rx_active = 1;
        memset(s_rx_buf, 0, total_len);
        send_notify(resp, sizeof(resp));
    } else if (op == 0x02) {
        /* DATA: [0x02, seq(u16 LE), payload(1..160B)] */
        if (len < 4) return 0;
        u16 seq = (u16)(d[1] | (d[2] << 8));
        int payload_len = len - 3;
        u32 offset = (u32)seq * CHUNK_SIZE;
        u8 resp[4] = { 0x82, 0, (u8)(seq & 0xFF), (u8)(seq >> 8) };
        if (!s_rx_active || payload_len <= 0 || payload_len > CHUNK_SIZE || offset + (u32)payload_len > s_expected_len) {
            resp[1] = 1; /* ERR */
            send_notify(resp, sizeof(resp));
            return 0;
        }
        memcpy(s_rx_buf + offset, d + 3, (unsigned int)payload_len);
        send_notify(resp, sizeof(resp));
    } else if (op == 0x03) {
        /* COMMIT: [0x03] */
        u8 resp[2] = { 0x83, 0 };
        if (!s_rx_active) {
            resp[1] = 2; /* BAD_STATE */
            send_notify(resp, sizeof(resp));
            return 0;
        }
        u32 actual = calc_crc32(s_rx_buf, s_expected_len);
        if (actual != s_expected_crc) {
            s_rx_active = 0;
            resp[1] = 1; /* CRC_ERR */
            send_notify(resp, sizeof(resp));
            return 0;
        }
        if (s_rx_mode == 1) {
            int decoded = rle_decode(s_rx_buf, s_expected_len, s_img_buf, EPD_TOTAL_BYTES);
            if (decoded != EPD_TOTAL_BYTES) {
                s_rx_active = 0;
                resp[1] = 3; /* RLE_ERR */
                send_notify(resp, sizeof(resp));
                return 0;
            }
        } else {
            memcpy(s_img_buf, s_rx_buf, EPD_TOTAL_BYTES);
        }
        s_rx_active = 0;
        send_notify(resp, sizeof(resp));
        /* 先回包，再把 8000B 落 Flash（写入期间 BLE 可能丢连接，属正常） */
        s_mode = MODE_IMAGE;
        img_save(actual);
        time_save(MODE_IMAGE, 0);
        s_pending_refresh = 1;
    } else if (op == 0x04) {
        /* INFO: [0x04] */
        s_vbat_mv = vbat_read_mv();
        u8 state = (epd_is_busy() || s_pending_refresh) ? 2 : (s_rx_active ? 1 : 0);
        u8 resp[11] = {
            0x85,
            FW_VER_MAJOR, FW_VER_MINOR,
            state,
            (u8)(s_vbat_mv & 0xFF), (u8)(s_vbat_mv >> 8),
            is_low_battery(s_vbat_mv),
            U16_LO(EPD_VISIBLE_W), U16_HI(EPD_VISIBLE_W),
            U16_LO(EPD_HEIGHT), U16_HI(EPD_HEIGHT),
        };
        send_notify(resp, sizeof(resp));
    } else if (op == 0x05) {
        /* TEST_LOWBAT: [0x05] -> render and refresh built-in low-battery screen */
        u8 resp[2] = { 0x83, 0 };
        if (epd_is_busy() || s_pending_refresh) {
            resp[1] = 2; /* BUSY / BAD_STATE */
            send_notify(resp, sizeof(resp));
            return 0;
        }
        s_vbat_mv = vbat_read_mv();
        epd_render_low_battery(s_img_buf, s_img_buf + EPD_PLANE_BYTES, s_vbat_mv);
        s_pending_refresh = 1;
        update_pm_mask();
        send_notify(resp, sizeof(resp));
    } else if (op == 0x06) {
        /* SET_TIME: [0x06, epoch(u32 LE)] -> 对时并切到时间屏 */
        u8 resp[2] = { 0x86, 0 };
        if (len < 5) { resp[1] = 2; send_notify(resp, sizeof(resp)); return 0; }
        u32 ep = (u32)d[1] | ((u32)d[2] << 8) | ((u32)d[3] << 16) | ((u32)d[4] << 24);
        if (ep < 1600000000u) { resp[1] = 2; send_notify(resp, sizeof(resp)); return 0; }
        s_mode = MODE_TIME;
        s_epoch = ep;
        time_reset();
        s_last_min = 0xFFFFFFFF;
        s_time_full = 1;
        s_last_day = 0;
        s_draw_req = 0;
        if (epd_is_busy() || s_pending_refresh) {
            /* 上电自检/上一张图还在刷：排队，等它刷完由 main_loop 重画并补一次 0x84 */
            s_draw_req = 1;
        } else {
            face_draw(time_now());
            s_pending_refresh = 1;
        }
        update_pm_mask();
        time_save(MODE_TIME, ep);
        send_notify(resp, sizeof(resp));
    } else if (op == 0x07) {
        /* SET_MIX：用 Flash 里已存的图片打底，底部叠一条时间
         * [0x07]                只用已保存的时间
         * [0x07, epoch u32 LE]  顺便对时 */
        u8 resp[2] = { 0x87, 0 };
        if (len >= 5) {
            u32 ep = (u32)d[1] | ((u32)d[2] << 8) | ((u32)d[3] << 16) | ((u32)d[4] << 24);
            if (ep > 1600000000u) { s_epoch = ep; time_reset(); }
        }
        if (epd_is_busy() || s_pending_refresh) {
            resp[1] = 2;
            send_notify(resp, sizeof(resp));
            return 0;
        }
        if (!img_load()) {          /* 还没传过图 */
            resp[1] = 3;
            send_notify(resp, sizeof(resp));
            return 0;
        }
        s_mode = MODE_MIX;
        s_time_full = 1;
        s_last_min = 0xFFFFFFFF;
        s_last_day = 0;
        time_draw_strip(s_img_buf, s_img_buf + EPD_PLANE_BYTES);
        s_pending_refresh = 1;
        update_pm_mask();
        time_save(MODE_MIX, (u32)time_now());
        send_notify(resp, sizeof(resp));
    } else if (op == 0x08) {
        /* GET_TIME: [0x08] -> [0x88, epoch(u32 LE), mode, sec_acc 低字节, tick 余数低字节]
         * 给网页量漂移用：拿设备 epoch 和电脑 epoch 相减就是偏差 */
        u32 t = time_now();
        u8 resp[7] = {
            0x88,
            (u8)(t & 0xFF), (u8)((t >> 8) & 0xFF), (u8)((t >> 16) & 0xFF), (u8)((t >> 24) & 0xFF),
            s_mode,
            (u8)(s_sec_acc & 0xFF)
        };
        send_notify(resp, sizeof(resp));
    } else if (op == 0x0A) {
        /* SET_FACE: [0x0A, face] 0=大字时间 1=月历 2=课程表 3=停车牌 */
        u8 resp[2] = { 0x8A, 0 };
        if (len < 2) { resp[1] = 2; send_notify(resp, sizeof(resp)); return 0; }
        u8 f = d[1];
        u8 m2 = (f == 1) ? MODE_CAL : (f == 2) ? MODE_SCHED : (f == 3) ? MODE_PARK : MODE_TIME;
        s_mode = m2;
        s_time_full = 1;
        s_last_min = 0xFFFFFFFF;
        s_last_day = 0;
        s_draw_req = 0;
        if (epd_is_busy() || s_pending_refresh) {
            s_draw_req = 1;             /* 忙：排队重画，不返回错误 */
        } else {
            face_draw(time_now());
            s_pending_refresh = 1;
        }
        update_pm_mask();
        time_save(m2, time_now());
        send_notify(resp, sizeof(resp));
    } else if (op == 0x0B) {
        /* TEXT_START: [0x0B, len(u16 LE), crc32(u32 LE)] */
        u8 resp[2] = { 0x8B, 0 };
        if (len < 7) { resp[1] = 2; send_notify(resp, sizeof(resp)); return 0; }
        u16 tl = (u16)(d[1] | (d[2] << 8));
        u32 crc = (u32)d[3] | ((u32)d[4] << 8) | ((u32)d[5] << 16) | ((u32)d[6] << 24);
        if (tl == 0 || tl > TXT_MAX) { resp[1] = 2; send_notify(resp, sizeof(resp)); return 0; }
        s_txt_rx_len = tl;
        s_txt_rx_crc = crc;
        s_txt_rx_active = 1;
        memset(s_txt, 0, sizeof(s_txt));
        send_notify(resp, sizeof(resp));
    } else if (op == 0x0C) {
        /* TEXT_DATA: [0x0C, seq(u16 LE), bytes...] offset = seq * 160 */
        u8 resp[4] = { 0x8C, 0, 0, 0 };
        if (len < 4) return 0;
        u16 seq = (u16)(d[1] | (d[2] << 8));
        int n = len - 3;
        u32 off = (u32)seq * TXT_CHUNK;
        resp[2] = (u8)(seq & 0xFF);
        resp[3] = (u8)(seq >> 8);
        if (!s_txt_rx_active || n <= 0 || n > TXT_CHUNK || off + (u32)n > (u32)s_txt_rx_len) {
            resp[1] = 1;
            send_notify(resp, sizeof(resp));
            return 0;
        }
        memcpy((u8 *)s_txt + off, d + 3, (unsigned int)n);
        send_notify(resp, sizeof(resp));
    } else if (op == 0x0D) {
        /* TEXT_COMMIT: [0x0D] -> [0x8D, status(0=OK,1=CRC,2=STATE), 缺字数] */
        u8 resp[3] = { 0x8D, 0, 0 };
        if (!s_txt_rx_active) { resp[1] = 2; send_notify(resp, sizeof(resp)); return 0; }
        u32 actual = calc_crc32((u8 *)s_txt, s_txt_rx_len);
        s_txt_rx_active = 0;
        if (actual != s_txt_rx_crc) { resp[1] = 1; send_notify(resp, sizeof(resp)); return 0; }
        s_txt_len = s_txt_rx_len;
        txt_parse();
        resp[2] = (u8)txt_missing();
        txt_save();
        if (s_mode == MODE_SCHED || s_mode == MODE_PARK) {
            if (epd_is_busy() || s_pending_refresh) {
                s_draw_req = 1;
            } else {
                face_draw(time_now());
                s_pending_refresh = 1;
            }
            update_pm_mask();
        }
        send_notify(resp, sizeof(resp));
    }
    return 0;
}

static int my_ota_write(void *p) {
    s_ota_active = 1;
    update_pm_mask();
    return otaWrite(p);
}

static void on_ota_start(void) {
    s_ota_active = 1;
    update_pm_mask();
}

static void on_ota_result(int result) {
    (void)result;
    s_ota_active = 0;
    leds_off();
    update_pm_mask();
}

static attribute_t my_Attributes[] = {
    { ATT_END_H - 1, 0, 0, 0, 0, 0, 0, 0 }, /* total count */

    /* GAP Service (1..5) */
    { 5, ATT_PERMISSIONS_READ, 2, 2, (u8 *)&primaryServiceUUID, (u8 *)&gapServiceUUID, 0, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(gapNameCharVal), (u8 *)&characterUUID, (u8 *)gapNameCharVal, 0, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, 12, (u8 *)&devNameUUID, s_dev_name, 0, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(gapAppearanceCharVal), (u8 *)&characterUUID, (u8 *)gapAppearanceCharVal, 0, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(my_appearance), (u8 *)&appearanceUUID, (u8 *)&my_appearance, 0, 0 },

    /* InkCard EPD Service 0xFE01 (6..9) */
    { 4, ATT_PERMISSIONS_READ, 2, 2, (u8 *)&primaryServiceUUID, (u8 *)&epdServiceUUID, 0, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, 1, (u8 *)&characterUUID, (u8 *)&propRWNotify, 0, 0 },
    { 0, ATT_PERMISSIONS_RDWR, 2, sizeof(s_epd_char_val), (u8 *)&epdCharUUID, s_epd_char_val, epd_char_write, 0 },
    { 0, ATT_PERMISSIONS_RDWR, 2, sizeof(s_epd_ccc), (u8 *)&clientCharCfgUUID, (u8 *)&s_epd_ccc, epd_ccc_write, 0 },

    /* Telink Standard OTA Service (10..13) */
    { 4, ATT_PERMISSIONS_READ, 2, 16, (u8 *)&primaryServiceUUID, (u8 *)otaServiceUUID, 0, 0 },
    { 0, ATT_PERMISSIONS_READ, 2, 1, (u8 *)&characterUUID, (u8 *)&propOTA, 0, 0 },
    { 0, ATT_PERMISSIONS_RDWR, 16, sizeof(s_ota_val), (u8 *)otaCharUUID, s_ota_val, my_ota_write, otaRead },
    { 0, ATT_PERMISSIONS_READ, 2, sizeof(otaDescStr) - 1, (u8 *)&userDescUUID, (u8 *)otaDescStr, 0, 0 },
};

/* ---------------- BLE Stack Event Callbacks ---------------- */
static void on_ble_connect(u8 e, u8 *p, int n) {
    (void)e; (void)p; (void)n;
    s_ble_connected = 1;
    s_rx_active = 0;
    s_epd_ccc = 0;
    update_pm_mask();
    blc_att_requestMtuSizeExchange(BLS_CONN_HANDLE, 185);
    bls_l2cap_requestConnParamUpdate(12, 24, 0, 400);
}

static void on_ble_terminate(u8 e, u8 *p, int n) {
    (void)e; (void)p; (void)n;
    s_ble_connected = 0;
    s_rx_active = 0;
    if (s_ota_active) {
        s_ota_active = 0;
        leds_off();
    }
    s_epd_ccc = 0;
    update_pm_mask();
}

_attribute_ram_code_ static void user_set_rf_power(u8 e, u8 *p, int n) {
    (void)e; (void)p; (void)n;
    rf_set_power_level_index(MY_RF_POWER_INDEX);
}

static char hex_nibble(u8 v) {
    v &= 0x0F;
    return (char)(v < 10 ? ('0' + v) : ('A' + v - 10));
}

static void init_identity(void) {
    flash_read_page(FACTORY_MAC_ADDR, 6, s_mac);
    int all_ff = 1, all_00 = 1;
    for (int i = 0; i < 6; i++) {
        if (s_mac[i] != 0xFF) all_ff = 0;
        if (s_mac[i] != 0x00) all_00 = 0;
    }
    if (all_ff || all_00) {
        s_mac[0] = 0x50; s_mac[1] = 0x82; s_mac[2] = 0x21;
        s_mac[3] = 0x13; s_mac[4] = 0x02; s_mac[5] = 0xC4;
    }
    /* Name: InkCard_XXXX (last 2 bytes of MAC) */
    memcpy(s_dev_name, "InkCard_", 8);
    s_dev_name[8]  = (u8)hex_nibble(s_mac[1] >> 4);
    s_dev_name[9]  = (u8)hex_nibble(s_mac[1]);
    s_dev_name[10] = (u8)hex_nibble(s_mac[0] >> 4);
    s_dev_name[11] = (u8)hex_nibble(s_mac[0]);
    s_dev_name[12] = 0;
}

static void setup_advertising(void) {
    u8 adv[31];
    int i = 0;
    /* Flags */
    adv[i++] = 0x02; adv[i++] = 0x01; adv[i++] = 0x06;
    /* Complete Local Name (12 bytes: InkCard_XXXX) */
    adv[i++] = 13; adv[i++] = 0x09;
    memcpy(&adv[i], s_dev_name, 12);
    i += 12;
    /* Complete 16-bit Service UUID: 0xFE01 */
    adv[i++] = 0x03; adv[i++] = 0x03; adv[i++] = 0x01; adv[i++] = 0xFE;
    bls_ll_setAdvData(adv, (u8)i);

    /* Scan Response: Battery voltage mV in Manufacturer Data (0xCAFE) */
    u8 rsp[7] = {
        0x06, 0xFF,
        0xFE, 0xCA,
        (u8)(s_vbat_mv & 0xFF), (u8)(s_vbat_mv >> 8),
        is_low_battery(s_vbat_mv)
    };
    bls_ll_setScanRspData(rsp, sizeof(rsp));
}

static void check_critical_battery_once(void) {
    if (s_vbat_mv >= RECOVER_BAT_MV) {
        s_lowbat_screen_shown = 0;
        return;
    }
    if (!s_lowbat_screen_shown && s_vbat_mv > 0 && s_vbat_mv < CRIT_BAT_MV && !epd_is_busy() && !s_pending_refresh) {
        s_lowbat_screen_shown = 1;
        epd_render_low_battery(s_img_buf, s_img_buf + EPD_PLANE_BYTES, s_vbat_mv);
        s_pending_refresh = 1;
        update_pm_mask();
    }
}

/* ---------------- 图片持久化（Flash 0x50000/0x51000） ---------------- */
typedef struct {
    u32 magic;
    u32 len;
    u32 crc;
    u32 rsv;
} img_hdr_t;

static void img_save(u32 crc) {
    img_hdr_t h;
    h.magic = IMG_MAGIC;
    h.len   = EPD_TOTAL_BYTES;
    h.crc   = crc;
    h.rsv   = 0;

    flash_erase_sector(IMG_HDR_ADDR);
    flash_write_page(IMG_HDR_ADDR, sizeof(h), (u8 *)&h);

    flash_erase_sector(IMG_DATA_ADDR);
    flash_erase_sector(IMG_DATA_ADDR + 0x1000);
    for (u32 off = 0; off < EPD_TOTAL_BYTES; off += 256) {
        flash_write_page(IMG_DATA_ADDR + off, 256, s_img_buf + off);
    }
}

static int img_load(void) {
    img_hdr_t h;
    flash_read_page(IMG_HDR_ADDR, sizeof(h), (u8 *)&h);
    if (h.magic != IMG_MAGIC || h.len != EPD_TOTAL_BYTES) return 0;
    flash_read_page(IMG_DATA_ADDR, EPD_TOTAL_BYTES, s_img_buf);
    if (calc_crc32(s_img_buf, EPD_TOTAL_BYTES) != h.crc) return 0;
    return 1;
}

/* ---------------- 时间模式（0x06 SET_TIME） ---------------- */

static void time_draw(u8 *bw, u8 *red);

static u32 time_now(void);

/* 把 tick 折算成秒累加，免疫 268 秒回绕（不用 64 位除法）。
 * 关键：clock_time() 读的是 reg_system_tick，SDK 注释写明它固定 16MHz，
 * 和 CLOCK_SYS_CLOCK_HZ(此处 24MHz) 无关。之前用 CLOCK_SYS_CLOCK_1S=24e6 去除
 * 16e6 的计数，时间就慢成 2/3（实测 180 秒只走 120 秒）。这里改用固定的 16MHz。
 * 走时快/慢用 TIME_DRIFT_PPM 微调：设备偏慢填正数。 */
#ifndef TIME_DRIFT_PPM
#define TIME_DRIFT_PPM 0
#endif
#define TICK_HZ_FIXED 16000000u
#define TICKS_PER_SEC ((u32)((long)TICK_HZ_FIXED \
                      + ((long)TICK_HZ_FIXED / 1000000L) * (long)TIME_DRIFT_PPM))

static void tick_poll(void) {
    u32 n = clock_time();
    s_tick_acc += (u32)(n - s_tick_last);
    s_tick_last = n;
    if (s_tick_acc >= TICKS_PER_SEC) {
        u32 add = s_tick_acc / TICKS_PER_SEC;
        s_sec_acc += add;
        s_tick_acc -= add * TICKS_PER_SEC;
    }
}

/* 对时时把累加器清零（s_epoch 由调用方写） */
static void time_reset(void) {
    tick_poll();
    s_tick_acc = 0;
    s_sec_acc = 0;
}

static u32 time_now(void) {
    tick_poll();
    return s_epoch + s_sec_acc;
}

static void time_save(u8 mode, u32 epoch) {
    struct { u32 magic; u32 mode; u32 epoch; u32 rsv; } t;
    t.magic = 0x454D4954u;   /* "TIME" */
    t.mode  = mode;
    t.epoch = epoch;
    t.rsv   = 0;
    flash_erase_sector(IMG_TIME_ADDR);
    flash_write_page(IMG_TIME_ADDR, sizeof(t), (u8 *)&t);
}

static int time_load(u32 *mode, u32 *epoch) {
    struct { u32 magic; u32 mode; u32 epoch; u32 rsv; } t;
    flash_read_page(IMG_TIME_ADDR, sizeof(t), (u8 *)&t);
    if (t.magic != 0x454D4954u) return 0;
    *mode = t.mode;
    *epoch = t.epoch;
    return 1;
}

/* 5x7 数字字模（只做日期用） */
static const u8 FONT5x7[10][5] = {
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x72,0x49,0x49,0x49,0x46}, {0x21,0x41,0x49,0x4D,0x33},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x31}, {0x41,0x21,0x11,0x09,0x07},
    {0x36,0x49,0x49,0x49,0x36}, {0x46,0x49,0x49,0x29,0x1E},
};

static void tm_px(u8 *bw, u8 *red, int x, int y, int color) {
    if (x < 0 || x >= EPD_VISIBLE_W || y < 0 || y >= EPD_HEIGHT) return;
    int i = y * (EPD_WIDTH / 8) + (x >> 3);
    u8 m = (u8)(0x80u >> (x & 7));
    if (color) { bw[i] |= m; red[i] &= (u8)~m; }
    else       { bw[i] &= (u8)~m; red[i] &= (u8)~m; }
}

static void time_rect(u8 *bw, u8 *red, int x, int y, int w, int h, int color) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) tm_px(bw, red, x + i, y + j, color);
}

static const u8 SEG7[10] = { 0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F };

static void time_seg(u8 *bw, u8 *red, int x, int y, int w, int h, int t, int d) {
    u8 m = SEG7[d % 10];
    int hh = h / 2;
    if (m & 0x01) time_rect(bw, red, x + t, y, w - 2 * t, t, 1);
    if (m & 0x02) time_rect(bw, red, x + w - t, y + t, t, hh - t, 1);
    if (m & 0x04) time_rect(bw, red, x + w - t, y + hh, t, hh - t, 1);
    if (m & 0x08) time_rect(bw, red, x + t, y + h - t, w - 2 * t, t, 1);
    if (m & 0x10) time_rect(bw, red, x, y + hh, t, hh - t, 1);
    if (m & 0x20) time_rect(bw, red, x, y + t, t, hh - t, 1);
    if (m & 0x40) time_rect(bw, red, x + t, y + hh - t / 2, w - 2 * t, t, 1);
}

/* 混排模式：保住上半图片不动，只在底部 60 行重画白底 + 时间/日期 */
static void time_draw_strip(u8 *bw, u8 *red) {
    u32 local = time_now() + 8 * 3600u;
    u32 days = local / 86400u;
    u32 sec = local % 86400u;
    int hh = (int)(sec / 3600u), mm = (int)((sec / 60u) % 60u);

    long z = (long)days + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int yy = (int)((long)yoe + era * 400);
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    int dd = (int)(doy - (153 * mp + 2) / 5 + 1);
    int mo = (int)(mp + (mp < 10 ? 3 : -9));
    yy += (mo <= 2);

    const int y0 = EPD_HEIGHT - 60;
    for (int y = y0; y < EPD_HEIGHT; y++) {
        memset(bw + y * (EPD_WIDTH / 8), 0, EPD_WIDTH / 8);
        memset(red + y * (EPD_WIDTH / 8), 0, EPD_WIDTH / 8);
    }
    time_rect(bw, red, 0, y0, EPD_VISIBLE_W, 2, 1);   /* 顶部分隔线 */

    int dw = 16, dh = 32, t = 4, gap = 3, col = 5, top = y0 + 8;
    int total = 4 * dw + 3 * gap + col;
    int x = (EPD_VISIBLE_W - total) / 2;
    if (x < 0) x = 0;
    time_seg(bw, red, x, top, dw, dh, t, hh / 10);
    time_seg(bw, red, x + dw + gap, top, dw, dh, t, hh % 10);
    int cx = x + 2 * dw + gap + col / 2;
    time_rect(bw, red, cx - 2, top + dh / 3, 4, 4, 1);
    time_rect(bw, red, cx - 2, top + 2 * dh / 3, 4, 4, 1);
    time_seg(bw, red, cx + col / 2 + gap, top, dw, dh, t, mm / 10);
    time_seg(bw, red, cx + col / 2 + gap + dw + gap, top, dw, dh, t, mm % 10);

    char buf[12];
    buf[0] = (char)('0' + (yy / 1000) % 10);
    buf[1] = (char)('0' + (yy / 100) % 10);
    buf[2] = (char)('0' + (yy / 10) % 10);
    buf[3] = (char)('0' + yy % 10);
    buf[4] = '-';
    buf[5] = (char)('0' + mo / 10);
    buf[6] = (char)('0' + mo % 10);
    buf[7] = '-';
    buf[8] = (char)('0' + dd / 10);
    buf[9] = (char)('0' + dd % 10);
    buf[10] = 0;

    int scale = 1, cw = 6 * scale, n = 10;
    int tw = n * cw;
    int tx = (EPD_VISIBLE_W - tw) / 2, ty = y0 + 46;
    for (int i = 0; i < n; i++) {
        int px = tx + i * cw;
        if (buf[i] == '-') {
            time_rect(bw, red, px + 1, ty + 3, 4, 1, 1);
            continue;
        }
        const u8 *g = FONT5x7[buf[i] - '0'];
        for (int colx = 0; colx < 5; colx++)
            for (int row = 0; row < 7; row++)
                if (g[colx] & (1 << row))
                    time_rect(bw, red, px + colx, ty + row, 1, 1, 1);
    }
}

/* ---------------- 横屏大字时间（250×122，竖着画、横着看） ----------------
 * 版面坐标与裸机 09_face_big 的 FACE 1 完全一致：按 250×122 画，
 * 落点旋转 90° -> 面板 (121-y, x)。这样两边调版面参数可以互相抄。
 * 时间来自 BLE 对时（0x06 SET_TIME），走的是 SDK 初始化好的 16MHz 晶振，
 * 不再有裸机工程那种"编译期 epoch + 时钟不准"的问题。 */
#define LAND_W 250
#define LAND_H 122

static void ldot(u8 *bw, u8 *red, int x, int y, int color) {
    if (x < 0 || x >= LAND_W || y < 0 || y >= LAND_H) return;
    int px = 121 - y, py = x;
    int i = py * (EPD_WIDTH / 8) + (px >> 3);
    u8 m = (u8)(0x80u >> (px & 7));
    if (color == 1)      { bw[i] |= m;      red[i] &= (u8)~m; }
    else if (color == 2) { bw[i] &= (u8)~m; red[i] |= m;      }
    else                 { bw[i] &= (u8)~m; red[i] &= (u8)~m; }
}

static void lrect(u8 *bw, u8 *red, int x, int y, int w, int h, int color) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) ldot(bw, red, x + i, y + j, color);
}

static void lseg(u8 *bw, u8 *red, int x, int y, int w, int h, int t, int d) {
    if (d == 1) {                       /* 1 只画一根竖杠，居中免得偏右 */
        lrect(bw, red, x + (w - t) / 2, y + t, t, h - 2 * t, 1);
        return;
    }
    u8 m = SEG7[d % 10];
    int hh = h / 2;
    if (m & 0x01) lrect(bw, red, x + t, y, w - 2 * t, t, 1);
    if (m & 0x02) lrect(bw, red, x + w - t, y + t, t, hh - t, 1);
    if (m & 0x04) lrect(bw, red, x + w - t, y + hh, t, hh - t, 1);
    if (m & 0x08) lrect(bw, red, x + t, y + h - t, w - 2 * t, t, 1);
    if (m & 0x10) lrect(bw, red, x, y + hh, t, hh - t, 1);
    if (m & 0x20) lrect(bw, red, x, y + t, t, hh - t, 1);
    if (m & 0x40) lrect(bw, red, x + t, y + hh - t / 2, w - 2 * t, t, 1);
}

/* 5×7 ASCII（数字和 '-'），scale 倍放大 */
static void ltext5(u8 *bw, u8 *red, const char *s, int x, int y, int scale, int color) {
    int pen = x;
    for (; *s; s++) {
        char ch = *s;
        if (ch == '-') {
            lrect(bw, red, pen + scale, y + 3 * scale, 3 * scale, scale, color);
        } else if (ch >= '0' && ch <= '9') {
            const u8 *g = FONT5x7[ch - '0'];
            for (int cx = 0; cx < 5; cx++)
                for (int r = 0; r < 7; r++)
                    if (g[cx] & (1 << r))
                        lrect(bw, red, pen + cx * scale, y + r * scale, scale, scale, color);
        }
        pen += 6 * scale;
    }
}

/* 14×14 汉字点阵（cjk14.c，与裸机版面共用一份字模） */
static u16 lutf8(const char **pp) {
    const u8 *p = (const u8 *)*pp;
    u16 e = 0;
    if (p[0] < 0x80) { *pp += 1; return p[0]; }
    if ((p[0] & 0xE0) == 0xC0) {
        e = (u16)(((p[0] & 0x1F) << 6) | (p[1] & 0x3F));
        *pp += 2;
    } else if ((p[0] & 0xF0) == 0xE0) {
        e = (u16)(((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F));
        *pp += 3;
    } else {
        *pp += 1;
    }
    return e;
}

static int lcjk_index(u16 u) {
    for (int i = 0; i < cjk14_count; i++) if (cjk14_uni[i] == u) return i;
    return -1;
}

static void lcjk_text(u8 *bw, u8 *red, const char *s, int x, int y, int color) {
    const char *p = s;
    int pen = x;
    u16 e;
    while ((e = lutf8(&p)) != 0) {
        if (e < 0x80) { pen += 7; continue; }
        int idx = lcjk_index(e);
        if (idx >= 0) {
            const u8 *g = cjk14_bits[idx];
            for (int r = 0; r < 14; r++) {
                unsigned v = ((unsigned)g[r * 2] << 8) | g[r * 2 + 1];
                if (!v) continue;
                for (int c = 0; c < 14; c++)
                    if (v & (0x8000u >> c)) ldot(bw, red, pen + c, y + r, color);
            }
        }
        pen += 14;
    }
}

static void time_draw(u8 *bw, u8 *red) {
    static const char *const WK[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};

    u32 local = time_now() + 8 * 3600u;      /* 东八区 */
    u32 days = local / 86400u;
    u32 sec = local % 86400u;
    int hh = (int)(sec / 3600u), mm = (int)((sec / 60u) % 60u);

    /* 日期（Howard Hinnant） */
    long z = (long)days + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int yy = (int)((long)yoe + era * 400);
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    int dd = (int)(doy - (153 * mp + 2) / 5 + 1);
    int mo = (int)(mp + (mp < 10 ? 3 : -9));
    yy += (mo <= 2);

    memset(bw, 0, EPD_PLANE_BYTES);
    memset(red, 0, EPD_PLANE_BYTES);

    /* 顶部：日期（左，5×7 1倍） + 星期（右，14×14 红） */
    char buf[12];
    buf[0] = (char)('0' + (yy / 1000) % 10);
    buf[1] = (char)('0' + (yy / 100) % 10);
    buf[2] = (char)('0' + (yy / 10) % 10);
    buf[3] = (char)('0' + yy % 10);
    buf[4] = '-';
    buf[5] = (char)('0' + mo / 10);
    buf[6] = (char)('0' + mo % 10);
    buf[7] = '-';
    buf[8] = (char)('0' + dd / 10);
    buf[9] = (char)('0' + dd % 10);
    buf[10] = 0;
    ltext5(bw, red, buf, 8, 5, 1, 1);

    int wd = (int)((days + 4) % 7);          /* 0 = 周日 */
    lcjk_text(bw, red, WK[wd], LAND_W - 8 - 28, 2, 2);

    /* 中间：超大 HH:MM（4 位数按位宽自适应居中，1 位数字收窄） */
    int dw = 46, dw1 = 18, dh = 76, t = 10, gap = 8, col = 13, top = 22;
    int w0 = (hh / 10 == 1) ? dw1 : dw;
    int w1 = (hh % 10 == 1) ? dw1 : dw;
    int w2 = (mm / 10 == 1) ? dw1 : dw;
    int w3 = (mm % 10 == 1) ? dw1 : dw;
    int total = w0 + w1 + w2 + w3 + 3 * gap + col;
    int x = (LAND_W - total) / 2;
    if (x < 0) x = 0;

    lseg(bw, red, x, top, w0, dh, t, hh / 10);
    x += w0 + gap;
    lseg(bw, red, x, top, w1, dh, t, hh % 10);
    x += w1 + gap;
    lrect(bw, red, x + col / 2 - 2, top + dh / 4, 5, 6, 1);
    lrect(bw, red, x + col / 2 - 2, top + dh / 2 + 5, 5, 6, 1);
    x += col + gap;
    lseg(bw, red, x, top, w2, dh, t, mm / 10);
    x += w2 + gap;
    lseg(bw, red, x, top, w3, dh, t, mm % 10);

    /* 底部：一条红细线压边 */
    lrect(bw, red, 8, 110, LAND_W - 16, 2, 2);
}

/* ============ 可编辑文字：课程表 30 格 + 停车牌 7 字段 ============
 * 存 Flash 0x4E000（独立 4KB 扇区）：[magic u32][len u16][数据 len 字节]
 * 数据为 NUL 分隔的 UTF-8 串：0..29 = 课程表 6行×5列（行优先），30..36 = 停车牌
 * 30 标题 / 31 副标题 / 32 "挪车电话" / 33 电话号码 / 34 L1 / 35 L2 / 36 L3
 */
#define TXT_MAX_ITEMS 40

static const char *s_txt_p[TXT_MAX_ITEMS];
static int  s_txt_n = 0;


static const char s_txt_def[] =
    "语文\0数学\0英语\0物理\0化学\0"
    "数学\0英语\0语文\0化学\0体育\0"
    "英语\0物理\0数学\0语文\0自习\0"
    "自习\0化学\0物理\0英语\0数学\0"
    "\0\0\0\0\0"
    "\0\0\0\0\0"
    "临时停车\0请多关照\0挪车电话\0" "138 0000 0000\0" "挡住您的车\0马上挪车\0感谢理解\0";

static void txt_parse(void) {
    s_txt_n = 0;
    u16 i = 0;
    while (i < s_txt_len && s_txt_n < TXT_MAX_ITEMS) {
        s_txt_p[s_txt_n++] = &s_txt[i];
        while (i < s_txt_len && s_txt[i]) i++;
        i++;                      /* 跳过分隔 NUL */
    }
    while (s_txt_n < TXT_MAX_ITEMS) s_txt_p[s_txt_n++] = "";
}

static const char *txt_item(int idx) {
    if (idx < 0 || idx >= TXT_MAX_ITEMS) return "";
    return s_txt_p[idx];
}

static void txt_load(void) {
    u32 magic = 0;
    u16 len = 0;
    flash_read_page(TXT_ADDR, 4, (u8 *)&magic);
    if (magic == TXT_MAGIC) {
        flash_read_page(TXT_ADDR + 4, 2, (u8 *)&len);
        if (len > 0 && len <= TXT_MAX) {
            flash_read_page(TXT_ADDR + 8, len, (u8 *)s_txt);
            s_txt_len = len;
            txt_parse();
            return;
        }
    }
    s_txt_len = (u16)sizeof(s_txt_def);
    memcpy(s_txt, s_txt_def, sizeof(s_txt_def));
    txt_parse();
}

static void txt_save(void) {
    u32 magic = TXT_MAGIC;
    u16 off = 0;
    flash_erase_sector(TXT_ADDR);
    flash_write_page(TXT_ADDR, 4, (u8 *)&magic);
    flash_write_page(TXT_ADDR + 4, 2, (u8 *)&s_txt_len);
    while (off < s_txt_len) {
        u16 n = (u16)((s_txt_len - off > 256) ? 256 : (s_txt_len - off));
        flash_write_page(TXT_ADDR + 8 + off, n, (u8 *)s_txt + off);
        off = (u16)(off + n);
    }
}

/* 数一下字库里有没有这些字，返回缺字数（网页端据此提示） */
static int txt_missing(void) {
    int miss = 0, i;
    for (i = 0; i < TXT_MAX_ITEMS; i++) {
        const char *p = s_txt_p[i];
        u16 e;
        while ((e = lutf8(&p)) != 0) {
            if (e >= 0x80 && lcjk_index(e) < 0) miss++;
        }
    }
    return miss;
}

/* ---------------- 版面绘制小工具 ---------------- */
static int lcjk_len(const char *s) {
    int n = 0;
    const char *p = s;
    u16 e;
    while ((e = lutf8(&p)) != 0) n++;
    return n;
}

static void lcjk_center(u8 *bw, u8 *red, const char *s, int cx, int y, int color) {
    int w = lcjk_len(s) * 14;
    lcjk_text(bw, red, s, cx - w / 2, y, color);
}

/* 5×7 ASCII，可指定字距（电话号码要压缩才放得进 130px） */
static void ltext5g(u8 *bw, u8 *red, const char *s, int x, int y, int scale, int adv, int color) {
    int pen = x;
    for (; *s; s++) {
        char ch = *s;
        if (ch == ' ') {
            pen += adv;
            continue;
        }
        if (ch == '-') {
            lrect(bw, red, pen + scale, y + 3 * scale, 3 * scale, scale, color);
        } else if (ch >= '0' && ch <= '9') {
            const u8 *g = FONT5x7[ch - '0'];
            for (int cx = 0; cx < 5; cx++)
                for (int r = 0; r < 7; r++)
                    if (g[cx] & (1 << r))
                        lrect(bw, red, pen + cx * scale, y + r * scale, scale, scale, color);
        }
        pen += adv;
    }
}

static void num_str(char *out, int v, int digits) {
    int i;
    for (i = digits - 1; i >= 0; i--) {
        out[i] = (char)('0' + v % 10);
        v /= 10;
    }
    out[digits] = 0;
}

/* ---------------- 月历横屏（250×122） ---------------- */
static int days_in_month(int y, int m) {
    static const u8 dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2) {
        int leap = ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0);
        return 28 + leap;
    }
    return dm[(m - 1) % 12];
}

static long days_from_civil(int y, unsigned m, unsigned d) {
    y -= (m <= 2);
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

static void face_cal(u8 *bw, u8 *red, u32 epoch) {
    static const char *const WK1[7] = {"日", "一", "二", "三", "四", "五", "六"};
    char buf[8];
    u32 local = epoch + 8 * 3600u;
    u32 days = local / 86400u;

    long z = (long)days + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int yy = (int)((long)yoe + era * 400);
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    int dd = (int)(doy - (153 * mp + 2) / 5 + 1);
    int mo = (int)(mp + (mp < 10 ? 3 : -9));
    yy += (mo <= 2);

    /* 标题：2026年12月（年黑、月红） */
    num_str(buf, yy, 4);
    ltext5g(bw, red, buf, 8, 2, 2, 12, 1);
    lcjk_text(bw, red, "年", 58, 2, 1);
    num_str(buf, mo, 2);
    ltext5g(bw, red, buf, 74, 2, 2, 12, 2);
    lcjk_text(bw, red, "月", 100, 2, 2);
    lrect(bw, red, 0, 18, 250, 1, 1);

    /* 星期表头 */
    const int cw = 35;
    for (int i = 0; i < 7; i++) {
        lcjk_center(bw, red, WK1[i], 3 + i * cw + cw / 2, 20, (i == 0 || i == 6) ? 2 : 1);
    }

    /* 日期格：6 行 × 13px */
    long first = days_from_civil(yy, (unsigned)mo, 1);
    int wd0 = (int)((first + 4) % 7);           /* 0 = 周日 */
    int nd = days_in_month(yy, mo);
    for (int day = 1; day <= nd; day++) {
        int idx = wd0 + day - 1;
        int col = idx % 7, row = idx / 7;
        int cx = 3 + col * cw + cw / 2;
        int ty = 36 + row * 13;
        int ndig = (day >= 10) ? 2 : 1;
        int w = ndig * 6 - 1;
        num_str(buf, day, ndig);
        if (day == dd) {
            lrect(bw, red, cx - 8, ty, 17, 12, 2);
            ltext5g(bw, red, buf, cx - w / 2, ty + 3, 1, 6, 0);
        } else {
            int color = (col == 0 || col == 6) ? 2 : 1;
            ltext5g(bw, red, buf, cx - w / 2, ty + 3, 1, 6, color);
        }
    }
}

/* ---------------- 课程表横屏（250×122，6 行 × 5 列） ---------------- */
static void face_sched(u8 *bw, u8 *red) {
    static const char *const WKH[5] = {"一", "二", "三", "四", "五"};
    const int x0 = 14, cw = 47, top = 15;

    lrect(bw, red, 0, 0, 250, 14, 1);
    lcjk_text(bw, red, "课程表", 4, 0, 0);
    lcjk_text(bw, red, "周一至周五", 250 - 4 - 5 * 14, 0, 0);

    for (int i = 0; i < 5; i++) {
        lcjk_center(bw, red, WKH[i], x0 + i * cw + cw / 2, top, 2);
    }

    lrect(bw, red, 0, top - 1, 250, 1, 1);
    lrect(bw, red, 0, top + 14, 250, 1, 1);
    for (int c = 0; c <= 5; c++) lrect(bw, red, x0 + c * cw, top, 1, 122 - top, 1);
    for (int r = 1; r <= 6; r++) lrect(bw, red, 0, top + 14 + (r * 93) / 6, 250, 1, 1);

    for (int r = 0; r < 6; r++) {
        char nb[2];
        int ry = top + 14 + (r * 93) / 6;
        nb[0] = (char)('1' + r);
        nb[1] = 0;
        ltext5g(bw, red, nb, x0 / 2 - 2, ry + 4, 1, 6, 1);
        for (int c = 0; c < 5; c++) {
            const char *t = txt_item(r * 5 + c);
            if (t && t[0]) lcjk_center(bw, red, t, x0 + c * cw + cw / 2, ry + 1, 1);
        }
    }
}

/* ---------------- 停车牌横屏（250×122） ---------------- */
static void face_park(u8 *bw, u8 *red) {
    const char *title = txt_item(30);
    const char *sub   = txt_item(31);
    const char *lab   = txt_item(32);
    const char *phone = txt_item(33);
    const char *l1    = txt_item(34);
    const char *l2    = txt_item(35);
    const char *l3    = txt_item(36);

    lrect(bw, red, 0, 0, 250, 18, 1);
    lcjk_text(bw, red, title, 6, 2, 0);
    lcjk_text(bw, red, sub, 244 - lcjk_len(sub) * 14, 2, 0);

    lcjk_text(bw, red, lab, 8, 26, 1);
    ltext5g(bw, red, phone, 8, 48, 2, 10, 1);          /* 13 字符 × 10 = 130px */
    lrect(bw, red, 8, 76, 130, 2, 2);
    lcjk_text(bw, red, l1, 8, 86, 1);

    lrect(bw, red, 144, 26, 2, 82, 2);
    lcjk_text(bw, red, l2, 154, 34, 2);
    lcjk_text(bw, red, l3, 154, 70, 1);
}

/* ---------------- 版面总入口 ---------------- */
static void face_draw(u32 epoch) {
    u8 *bw = s_img_buf;
    u8 *red = s_img_buf + EPD_PLANE_BYTES;
    memset(bw, 0, EPD_PLANE_BYTES);
    memset(red, 0, EPD_PLANE_BYTES);
    switch (s_mode) {
        case MODE_CAL:   face_cal(bw, red, epoch); break;
        case MODE_SCHED: face_sched(bw, red);      break;
        case MODE_PARK:  face_park(bw, red);       break;
        case MODE_TIME:
        default:         time_draw(bw, red);       break;
    }
}

void user_init_normal(void) {
    epd_init_pins_idle();

    /* Ensure LEDs default OFF (active-LOW) */
    gpio_set_func(LED_RED, AS_GPIO);
    gpio_set_output_en(LED_RED, 1);
    gpio_write(LED_RED, 1);
    gpio_set_func(LED_GRN, AS_GPIO);
    gpio_set_output_en(LED_GRN, 1);
    gpio_write(LED_GRN, 1);

    /* Sample battery on cold boot: Red x3 = low battery, Green x2 = normal */
    s_lowbat_screen_shown = 0;
    s_vbat_poll_cnt = 0;
    s_vbat_mv = vbat_read_mv();
    if (is_low_battery(s_vbat_mv)) {
        led_blink(LED_RED, 3, 90000, 90000);
    } else {
        led_blink(LED_GRN, 2, 70000, 70000);
    }

    random_generator_init();
    init_identity();

    /* 上电恢复上次的模式：时间/月历/课程表/停车牌/图片（CRC 不对就忽略） */
    {
        u32 m = 0, e = 0;
        txt_load();
        if (time_load(&m, &e) &&
            (m == MODE_TIME || m == MODE_CAL || m == MODE_SCHED || m == MODE_PARK)) {
            s_mode = m;
            if (e > 1600000000u) { s_epoch = e; time_reset(); }
            s_time_full = 1;
            s_last_min = 0xFFFFFFFF;
            s_last_day = 0;
            face_draw(time_now());
            s_pending_refresh = 1;
        } else if (time_load(&m, &e) && m == MODE_MIX && img_load()) {
            s_mode = MODE_MIX;
            if (e > 1600000000u) { s_epoch = e; time_reset(); }
            s_time_full = 1;
            s_last_day = 0;
            time_draw_strip(s_img_buf, s_img_buf + EPD_PLANE_BYTES);
            s_pending_refresh = 1;
        } else if (img_load()) {
            s_mode = MODE_IMAGE;
            s_pending_refresh = 1;
        }
    }

    /* BLE Controller Init */
    blc_ll_initBasicMCU();
    blc_ll_initStandby_module(s_mac);
    blc_ll_initAdvertising_module(s_mac);
    blc_ll_initConnection_module();
    blc_ll_initSlaveRole_module();
    blc_ll_initDataLengthExtension();

    /* GATT & L2CAP */
    bls_att_setAttributeTable((u8 *)my_Attributes);
    blc_att_setRxMtuSize(185);
    blc_l2cap_register_handler(blc_l2cap_packet_receive);

    /* Telink OTA: dual-bank 124KB @ 0x00000 / 0x20000 (bootAddr set in main() before cpu_wakeup_init) */
    bls_ota_clearNewFwDataArea();
    bls_ota_registerStartCmdCb(on_ota_start);
    bls_ota_registerResultIndicateCb(on_ota_result);

    /* Advertising (1s interval for low power + fast discovery) */
    setup_advertising();
    bls_ll_setAdvParam(
        ADV_INTERVAL_1S,
        ADV_INTERVAL_1S,
        ADV_TYPE_CONNECTABLE_UNDIRECTED,
        OWN_ADDRESS_PUBLIC,
        0,
        NULL,
        BLT_ENABLE_ADV_ALL,
        ADV_FP_NONE
    );

    rf_set_power_level_index(MY_RF_POWER_INDEX);
    bls_app_registerEventCallback(BLT_EV_FLAG_CONNECT, &on_ble_connect);
    bls_app_registerEventCallback(BLT_EV_FLAG_TERMINATE, &on_ble_terminate);
    bls_app_registerEventCallback(BLT_EV_FLAG_SUSPEND_EXIT, &user_set_rf_power);
    bls_ll_setAdvEnable(1);

    /* Power Management: 16K Deep Retention during idle advertising */
    blc_ll_initPowerManagement_module();
    blc_pm_setDeepsleepRetentionThreshold(95, 95);
    blc_pm_setDeepsleepRetentionEarlyWakeupTiming(240);
    blc_pm_setDeepsleepRetentionType(DEEPSLEEP_MODE_RET_SRAM_LOW16K);
    check_critical_battery_once();
    update_pm_mask();

    irq_enable();
}

_attribute_ram_code_ void user_init_deepRetn(void) {
    blc_ll_initBasicMCU();
    rf_set_power_level_index(MY_RF_POWER_INDEX);
    blc_ll_recoverDeepRetention();
    if (++s_vbat_poll_cnt >= VBAT_POLL_TICKS) {
        s_vbat_poll_cnt = 0;
        s_vbat_mv = vbat_read_mv();
        check_critical_battery_once();
    }
    irq_enable();
}

void main_loop(void) {
    blt_sdk_main_loop();

    if (s_ota_active) {
        static u32 ota_led_tick = 0;
        static u8 ota_led_phase = 0;
        if (clock_time_exceed(ota_led_tick, 100000)) {
            ota_led_tick = clock_time();
            ota_led_phase ^= 1;
            led_set(LED_RED, ota_led_phase ? 1 : 0);
            led_set(LED_GRN, ota_led_phase ? 0 : 1);
        }
    }

    /* 排队中的重画（对时 / 切版面 / 改文字时屏正忙）：等这次刷完立刻补一帧 */
    if (s_draw_req && !epd_is_busy() && !s_pending_refresh) {
        s_draw_req = 0;
        if (s_mode == MODE_MIX) time_draw_strip(s_img_buf, s_img_buf + EPD_PLANE_BYTES);
        else                    face_draw(time_now());
        s_time_full = 1;
        s_pending_refresh = 1;
        update_pm_mask();
    }

    /* 时间模式：这块三色屏没有分区刷新能力（0x22 0xFF 只会挂住/走整屏波形），
     * 所以改成“每 TIME_REFRESH_STEP_MIN 分钟整刷一次”，其余分钟不动，先把观感稳住。
     * 月历只在跨天刷；课程表/停车牌内容不变就不刷（只跨天重画一次防残影）。 */
    if (s_mode != MODE_IMAGE && !epd_is_busy() && !s_pending_refresh) {
        u32 mn = time_now() / 60u;
        u32 day = (time_now() + 8 * 3600u) / 86400u;
        if (s_last_day == 0) s_last_day = day;
        if (mn != s_last_min) {
            s_last_min = mn;
            int due;
            if (day != s_last_day) due = 1;                 /* 跨天：所有版面都重画 */
            else if (s_mode == MODE_TIME)
                due = (TIME_REFRESH_STEP_MIN <= 1) || ((mn % (u32)TIME_REFRESH_STEP_MIN) == 0u);
            else
                due = 0;                                    /* 月历/课程表/停车牌不按分钟刷 */
            if (day != s_last_day) s_last_day = day;
            if (due) {
                if (s_mode == MODE_MIX) time_draw_strip(s_img_buf, s_img_buf + EPD_PLANE_BYTES);
                else                    face_draw(time_now());
                s_time_full = 1;
                s_pending_refresh = 1;
                update_pm_mask();
            }
        }
    }

    if (s_pending_refresh) {
        s_pending_refresh = 0;
        /* 刷屏期间绝对不能进 suspend：SPI 是软件模拟的，
         * 一旦 Deep Retention 把 CPU 停掉，送到一半的显存就废了（表现为整屏很淡的残影）。
         * 这里必须显式 DISABLE，不能只靠 update_pm_mask（此时 epd_is_busy() 还没置位）。*/
        bls_pm_setSuspendMask(SUSPEND_DISABLE);

        /* Green LED ON while EPD is actively refreshing */
        led_set(LED_GRN, 1);
        s_refresh_t0 = clock_time();
        if (s_mode == MODE_TIME && !s_time_full) {
            s_last_partial = 1;
            epd_start_partial(s_img_buf, s_img_buf + EPD_PLANE_BYTES, 18, 148);
        } else {
            s_last_partial = 0;
            s_time_full = 0;
            s_full_cnt = 0;
            epd_start_refresh(s_img_buf, s_img_buf + EPD_PLANE_BYTES);
        }
    }

    int res = epd_poll();
    if (res != 0) {
        led_set(LED_GRN, 0);
        s_vbat_mv = vbat_read_mv();
        u32 dur_ms = (u32)((clock_time() - s_refresh_t0) / (TICK_HZ_FIXED / 1000u));
        u8 done_pkt[11] = {
            0x84,
            (u8)(res > 0 ? 0 : 1),
            (u8)(s_vbat_mv & 0xFF),
            (u8)(s_vbat_mv >> 8),
            is_low_battery(s_vbat_mv),
            s_last_partial,
            (u8)(dur_ms & 0xFF), (u8)((dur_ms >> 8) & 0xFF),
            (u8)((dur_ms >> 16) & 0xFF), (u8)((dur_ms >> 24) & 0xFF),
            0,
        };
        send_notify(done_pkt, sizeof(done_pkt));
        /* 局部刷新失败（三色屏不支持该波形）：立刻补一次整屏，别让屏停在旧画面 */
        if (res < 0 && s_last_partial) {
            s_time_full = 1;
            s_pending_refresh = 1;
        }
        setup_advertising(); /* Update scan response battery voltage */
        check_critical_battery_once();
        update_pm_mask();
    }
}
