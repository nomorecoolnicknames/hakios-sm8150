/*
 * vayu_ir_proto.h — Universal IR protocol encoder & 1.92 MHz SPI waveform synthesizer
 * for POCO X3 Pro (vayu, SM8150) /dev/vayu-ir (bsd/dev/vayu_ir.c).
 *
 * Shared between native iOS MiRemote.app ("Mi Пульт"), /redwood/bin/vayu_irsend,
 * and host unit tests. Zero external dependencies (pure C11).
 */
#ifndef VAYU_IR_PROTO_H
#define VAYU_IR_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAYU_IR_DEV_PATH        "/dev/vayu-ir"
#define VAYU_IR_BIT_RATE        1920000u        /* 1.92 MHz SPI MOSI (vayu_ir.c:178) */
#define VAYU_IR_MAX_BYTES       150000u         /* 625 ms max single write (vayu_ir.c:180) */
#define VAYU_IR_MAX_PULSES      2048u

typedef enum {
    VAYU_IR_PROTO_NONE = 0,
    VAYU_IR_PROTO_NEC,          /* 38 kHz, standard addr8 + ~addr8 + cmd8 + ~cmd8 (LSB-first) */
    VAYU_IR_PROTO_NECX,         /* 38 kHz, extended addr16 + cmd8 + ~cmd8 (LSB-first) */
    VAYU_IR_PROTO_NEC32,        /* 38 kHz, raw 32-bit MSB-first hex (IRDB/LIRC style, e.g. 0x20DF10EF) */
    VAYU_IR_PROTO_SAMSUNG32,    /* 38 kHz, 4500/4500 hdr, 32-bit MSB-first (e.g. 0xE0E040BF) */
    VAYU_IR_PROTO_SONY12,       /* 40 kHz, SIRC 12-bit (7-bit cmd + 5-bit addr, LSB-first, 3 frames) */
    VAYU_IR_PROTO_SONY15,       /* 40 kHz, SIRC 15-bit (7-bit cmd + 8-bit addr, LSB-first, 3 frames) */
    VAYU_IR_PROTO_SONY20,       /* 40 kHz, SIRC 20-bit (7-bit cmd + 5-bit addr + 8-bit ext, 3 frames) */
    VAYU_IR_PROTO_RC5,          /* 36 kHz, Philips RC5 Manchester biphase (5-bit addr, 6-bit cmd, toggle) */
    VAYU_IR_PROTO_RC6,          /* 36 kHz, Philips RC6 Mode 0 (8-bit addr, 8-bit cmd, toggle) */
    VAYU_IR_PROTO_PANASONIC,    /* 36.7 kHz, Kaseikyo 48-bit (vendor 16, dev 16, func 8, xor 8) */
    VAYU_IR_PROTO_JVC,          /* 38 kHz, JVC 16-bit (8-bit addr, 8-bit cmd, LSB-first + repeat) */
    VAYU_IR_PROTO_CANON,        /* 33 kHz, Canon RC-6 shutter (2 pulses 16x carrier, 7.33 ms gap) */
    VAYU_IR_PROTO_NIKON,        /* 38.4 kHz, Nikon ML-L3 shutter sequence */
    VAYU_IR_PROTO_RAW_BURST,    /* Pure carrier burst for IR LED diagnostics (addr=hz, cmd=ms) */
} vayu_ir_proto_t;

typedef struct {
    vayu_ir_proto_t proto;
    uint32_t        addr;       /* Protocol address / vendor / MSB32 code for NEC32/SAMSUNG32 */
    uint32_t        cmd;        /* Command / function / ms for RAW_BURST */
    uint32_t        extra;      /* Optional extended bits (SONY20 ext, PANASONIC dev16, toggle) */
} vayu_ir_code_t;

typedef struct {
    uint32_t carrier_hz;
    uint32_t duty_num;          /* Default 1 (33% duty: 1/3) */
    uint32_t duty_den;          /* Default 3 */
    size_t   count;             /* Number of entries in durations_us (even or odd; index 0 = mark) */
    uint32_t durations_us[VAYU_IR_MAX_PULSES];
} vayu_ir_pulses_t;

/* ---- Air Conditioner (HVAC) stateful protocols ---- */

typedef enum {
    VAYU_AC_BRAND_MIDEA = 0,    /* Midea / Ballu / Electrolux / Carrier / Pioneer / Toshiba (Coolix) */
    VAYU_AC_BRAND_GREE,         /* Gree / Cooper&Hunter / Tosot / Electrolux (YB1F2) */
    VAYU_AC_BRAND_LG,           /* LG Air Conditioner (28-bit) */
    VAYU_AC_BRAND_SAMSUNG,      /* Samsung Air Conditioner (112-bit) */
    VAYU_AC_BRAND_HAIER,        /* Haier Air Conditioner (104-bit) */
    VAYU_AC_BRAND_DAIKIN,       /* Daikin ARC Air Conditioner */
    VAYU_AC_BRAND_COUNT
} vayu_ac_brand_t;

typedef enum {
    VAYU_AC_MODE_AUTO = 0,
    VAYU_AC_MODE_COOL,
    VAYU_AC_MODE_DRY,
    VAYU_AC_MODE_FAN,
    VAYU_AC_MODE_HEAT
} vayu_ac_mode_t;

typedef enum {
    VAYU_AC_FAN_AUTO = 0,
    VAYU_AC_FAN_LOW,
    VAYU_AC_FAN_MED,
    VAYU_AC_FAN_HIGH
} vayu_ac_fan_t;

typedef struct {
    vayu_ac_brand_t brand;
    bool            power;
    vayu_ac_mode_t  mode;
    vayu_ac_fan_t   fan;
    int             temp_c;     /* 16..30 C */
    bool            swing;
    bool            turbo;
    bool            sleep_mode;
} vayu_ac_state_t;

/* Encode a standard IR command into mark/space microsecond pulses. Returns 0 on success. */
int vayu_ir_encode_code(const vayu_ir_code_t *code, uint8_t toggle_bit, vayu_ir_pulses_t *out);

/* Encode stateful AC command into mark/space microsecond pulses. Returns 0 on success. */
int vayu_ir_encode_ac(const vayu_ac_state_t *st, vayu_ir_pulses_t *out);

/* Parse a Pronto Hex string ("0000 006D ...") into mark/space microsecond pulses. Returns 0 on success. */
int vayu_ir_parse_pronto(const char *hex_str, vayu_ir_pulses_t *out);

/*
 * Synthesize 1.92 MHz 32-bit MSB-first SPI FIFO words (little-endian stored bytes matching
 * vayu_ir.c:ir_fifo_word) from mark/space pulses.
 *
 * Returns byte length written (multiple of 4, <= max_bytes) on success, or negative errno (-EINVAL, -ENOSPC).
 */
int vayu_ir_render_spi(const vayu_ir_pulses_t *pulses, uint8_t *out_buf, size_t max_bytes);

/* Hardware interface: check if /dev/vayu-ir is accessible for writing. */
bool vayu_ir_hw_available(void);

/* Transmit raw SPI waveform bytes to /dev/vayu-ir. Returns 0 on success or -errno. */
int vayu_ir_tx_spi(const uint8_t *buf, size_t nbytes);

/* Convenience one-shot transmit helpers (return 0 on success or -errno). */
int vayu_ir_send_pulses(const vayu_ir_pulses_t *pulses, size_t *out_bytes_sent);
int vayu_ir_send_code(const vayu_ir_code_t *code, uint8_t toggle_bit, size_t *out_bytes_sent);
int vayu_ir_send_ac(const vayu_ac_state_t *st, size_t *out_bytes_sent);
int vayu_ir_send_pronto(const char *hex_str, size_t *out_bytes_sent);

/* ---- Flipper Zero .ir file format support (Lucaslhm/Flipper-IRDB & custom remotes) ---- */

typedef struct {
    char             name[64];
    bool             is_raw;
    vayu_ir_code_t   code;      /* Valid when !is_raw */
    vayu_ir_pulses_t raw;       /* Valid when is_raw */
} vayu_ir_flipper_sig_t;

/*
 * Parse a Flipper Zero .ir file ("Filetype: IR signals file") into up to max_sigs signals.
 * Supports both "type: parsed" (NEC, NECext, NEC42, Samsung32, SIRC/15/20, RC5/RC5X, RC6, Kaseikyo, JVC)
 * and "type: raw" (frequency, duty_cycle, data: <us...>).
 * Returns number of parsed signals (>= 0), or negative errno on invalid args.
 */
int vayu_ir_parse_flipper_ir(const char *ir_text, vayu_ir_flipper_sig_t *out_sigs, size_t max_sigs);

/* Parse space/comma-separated raw microsecond durations into pulses with given carrier_hz. */
int vayu_ir_parse_raw_us(const char *us_str, uint32_t carrier_hz, uint32_t duty_num, uint32_t duty_den,
                         vayu_ir_pulses_t *out);

/* Transmit a parsed Flipper signal directly over /dev/vayu-ir. */
int vayu_ir_send_flipper_sig(const vayu_ir_flipper_sig_t *sig, uint8_t toggle_bit, size_t *out_bytes_sent);

/* Human-readable protocol name. */
const char *vayu_ir_proto_name(vayu_ir_proto_t proto);
const char *vayu_ac_brand_name(vayu_ac_brand_t brand);

#ifdef __cplusplus
}
#endif

#endif /* VAYU_IR_PROTO_H */
