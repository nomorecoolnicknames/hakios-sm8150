/*
 * vayu_ir_proto.c — Universal IR protocol encoder & 1.92 MHz SPI waveform synthesizer
 * for POCO X3 Pro (vayu, SM8150) /dev/vayu-ir.
 */
#include "vayu_ir_proto.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- Pulse builder helpers ---- */

static void
pulses_init(vayu_ir_pulses_t *p, uint32_t carrier_hz)
{
    memset(p, 0, sizeof(*p));
    p->carrier_hz = carrier_hz;
    p->duty_num = 1;
    p->duty_den = 3; /* 33.3% duty cycle: standard IR remote modulation */
}

static int
pulses_add(vayu_ir_pulses_t *p, uint32_t us)
{
    if (p->count >= VAYU_IR_MAX_PULSES) {
        return -ENOSPC;
    }
    p->durations_us[p->count++] = us;
    return 0;
}

static int
pulses_pair(vayu_ir_pulses_t *p, uint32_t mark_us, uint32_t space_us)
{
    int rc = pulses_add(p, mark_us);
    if (rc != 0) return rc;
    return pulses_add(p, space_us);
}

/* Emit LSB-first bits with pulse-distance coding (NEC, Samsung, Panasonic, JVC, AC) */
static int
pulses_bits_lsb(vayu_ir_pulses_t *p, uint64_t val, int nbits,
                uint32_t mark_us, uint32_t zero_space_us, uint32_t one_space_us)
{
    for (int i = 0; i < nbits; i++) {
        uint32_t sp = ((val >> i) & 1ULL) ? one_space_us : zero_space_us;
        int rc = pulses_pair(p, mark_us, sp);
        if (rc != 0) return rc;
    }
    return 0;
}

/* Emit MSB-first bits with pulse-distance coding */
static int
pulses_bits_msb(vayu_ir_pulses_t *p, uint64_t val, int nbits,
                uint32_t mark_us, uint32_t zero_space_us, uint32_t one_space_us)
{
    for (int i = nbits - 1; i >= 0; i--) {
        uint32_t sp = ((val >> i) & 1ULL) ? one_space_us : zero_space_us;
        int rc = pulses_pair(p, mark_us, sp);
        if (rc != 0) return rc;
    }
    return 0;
}

/* Coalescing level appender for Manchester / bi-phase protocols (RC5, RC6). */
typedef struct {
    vayu_ir_pulses_t *p;
    int last_level; /* -1 = none, 1 = mark, 0 = space */
} biphase_ctx_t;

static int
biphase_emit(biphase_ctx_t *ctx, int level, uint32_t us)
{
    if (ctx->last_level < 0) {
        if (level == 0) {
            return 0; /* drop leading silence before first mark */
        }
        ctx->last_level = 1;
        return pulses_add(ctx->p, us);
    }
    if (ctx->last_level == level) {
        ctx->p->durations_us[ctx->p->count - 1] += us;
        return 0;
    }
    ctx->last_level = level;
    return pulses_add(ctx->p, us);
}

/* ---- Standard IR protocol encoders ---- */

static int
encode_nec_bits32(vayu_ir_pulses_t *out, uint32_t bits, bool msb_first)
{
    pulses_init(out, 38000u);
    if (pulses_pair(out, 9000u, 4500u) != 0) return -ENOSPC;
    int rc = msb_first
        ? pulses_bits_msb(out, bits, 32, 562u, 562u, 1688u)
        : pulses_bits_lsb(out, bits, 32, 562u, 562u, 1688u);
    if (rc != 0) return rc;
    /* Stop mark + inter-frame gap (total ~108 ms; 20 ms trailing silence keeps transfer fast) */
    return pulses_pair(out, 562u, 20000u);
}

static int
encode_samsung32(vayu_ir_pulses_t *out, uint32_t code_msb)
{
    pulses_init(out, 38000u);
    if (pulses_pair(out, 4500u, 4500u) != 0) return -ENOSPC;
    if (pulses_bits_msb(out, code_msb, 32, 560u, 560u, 1690u) != 0) return -ENOSPC;
    return pulses_pair(out, 560u, 20000u);
}

static int
encode_sony(vayu_ir_pulses_t *out, uint32_t cmd7, uint32_t addr, uint32_t ext8, int nbits)
{
    pulses_init(out, 40000u);
    uint32_t payload = (cmd7 & 0x7fu);
    if (nbits == 12) {
        payload |= (addr & 0x1fu) << 7;
    } else if (nbits == 15) {
        payload |= (addr & 0xffu) << 7;
    } else {
        payload |= ((addr & 0x1fu) << 7) | ((ext8 & 0xffu) << 12);
    }

    /* Sony SIRC requires 3 frames spaced at 45 ms frame period:
     * Header mark 2400 us, then per bit: space 600 us + mark 1200/600 us, then gap to 45 ms. */
    for (int f = 0; f < 3; f++) {
        uint32_t frame_us = 2400u;
        if (pulses_add(out, 2400u) != 0) return -ENOSPC; /* even: mark */
        for (int i = 0; i < nbits; i++) {
            uint32_t m = ((payload >> i) & 1u) ? 1200u : 600u;
            if (pulses_add(out, 600u) != 0) return -ENOSPC; /* odd: space */
            if (pulses_add(out, m) != 0) return -ENOSPC;    /* even: mark */
            frame_us += 600u + m;
        }
        uint32_t gap = (frame_us < 45000u) ? (45000u - frame_us) : 12000u;
        if (pulses_add(out, gap) != 0) return -ENOSPC; /* odd: inter-frame space */
    }
    return 0;
}

static int
encode_rc5(vayu_ir_pulses_t *out, uint32_t addr5, uint32_t cmd7, uint8_t toggle)
{
    /* RC5: 36 kHz, T=889 us. Bits MSB-first: S1(1), S2(~cmd[6]), T, A4..A0, C5..C0.
     * Bit '1' = space(T) + mark(T); Bit '0' = mark(T) + space(T). */
    pulses_init(out, 36000u);
    uint32_t s2 = (cmd7 & 0x40u) ? 0u : 1u; /* RC5X field bit */
    uint32_t frame = (1u << 13) | (s2 << 12) | ((toggle & 1u) << 11) |
                     ((addr5 & 0x1fu) << 6) | (cmd7 & 0x3fu);

    biphase_ctx_t ctx = { .p = out, .last_level = -1 };
    for (int f = 0; f < 2; f++) {
        for (int i = 13; i >= 0; i--) {
            int bit = (frame >> i) & 1u;
            if (bit) {
                if (biphase_emit(&ctx, 0, 889u) != 0) return -ENOSPC;
                if (biphase_emit(&ctx, 1, 889u) != 0) return -ENOSPC;
            } else {
                if (biphase_emit(&ctx, 1, 889u) != 0) return -ENOSPC;
                if (biphase_emit(&ctx, 0, 889u) != 0) return -ENOSPC;
            }
        }
        if (biphase_emit(&ctx, 0, 40000u) != 0) return -ENOSPC;
    }
    return 0;
}

static int
encode_rc6(vayu_ir_pulses_t *out, uint32_t addr8, uint32_t cmd8, uint8_t toggle)
{
    /* RC6 Mode 0: 36 kHz, T=444 us.
     * Leader: 6T mark + 2T space.
     * Start bit '1', Mode 3-bit '000', Trailer bit (2T per half!), 8-bit addr, 8-bit cmd.
     * RC6 polarity: '1' = mark + space, '0' = space + mark. */
    pulses_init(out, 36000u);
    biphase_ctx_t ctx = { .p = out, .last_level = -1 };
    const uint32_t T = 444u;

    for (int f = 0; f < 2; f++) {
        if (biphase_emit(&ctx, 1, 6u * T) != 0) return -ENOSPC;
        if (biphase_emit(&ctx, 0, 2u * T) != 0) return -ENOSPC;
        /* Start bit 1 */
        if (biphase_emit(&ctx, 1, T) != 0) return -ENOSPC;
        if (biphase_emit(&ctx, 0, T) != 0) return -ENOSPC;
        /* Mode 000 */
        for (int m = 0; m < 3; m++) {
            if (biphase_emit(&ctx, 0, T) != 0) return -ENOSPC;
            if (biphase_emit(&ctx, 1, T) != 0) return -ENOSPC;
        }
        /* Trailer toggle bit (double width: 2T each half) */
        if (toggle & 1u) {
            if (biphase_emit(&ctx, 1, 2u * T) != 0) return -ENOSPC;
            if (biphase_emit(&ctx, 0, 2u * T) != 0) return -ENOSPC;
        } else {
            if (biphase_emit(&ctx, 0, 2u * T) != 0) return -ENOSPC;
            if (biphase_emit(&ctx, 1, 2u * T) != 0) return -ENOSPC;
        }
        uint32_t data16 = ((addr8 & 0xffu) << 8) | (cmd8 & 0xffu);
        for (int i = 15; i >= 0; i--) {
            int bit = (data16 >> i) & 1u;
            if (bit) {
                if (biphase_emit(&ctx, 1, T) != 0) return -ENOSPC;
                if (biphase_emit(&ctx, 0, T) != 0) return -ENOSPC;
            } else {
                if (biphase_emit(&ctx, 0, T) != 0) return -ENOSPC;
                if (biphase_emit(&ctx, 1, T) != 0) return -ENOSPC;
            }
        }
        if (biphase_emit(&ctx, 0, 40000u) != 0) return -ENOSPC;
    }
    return 0;
}

static int
encode_panasonic(vayu_ir_pulses_t *out, uint32_t vendor16, uint32_t dev16, uint32_t func8)
{
    /* Panasonic Kaseikyo 48-bit: 36.7 kHz, 3456/1728 hdr, 432 us unit (1=1296, 0=432).
     * Bytes (each transmitted LSB-first):
     *   b0 = vendor_lo (0x02), b1 = vendor_hi (0x20), b2 = dev_lo, b3 = dev_hi, b4 = func, b5 = b2^b3^b4 */
    pulses_init(out, 36700u);
    uint8_t b[6];
    b[0] = (uint8_t)(vendor16 & 0xffu);
    b[1] = (uint8_t)((vendor16 >> 8) & 0xffu);
    b[2] = (uint8_t)(dev16 & 0xffu);
    b[3] = (uint8_t)((dev16 >> 8) & 0xffu);
    b[4] = (uint8_t)(func8 & 0xffu);
    b[5] = (uint8_t)(b[2] ^ b[3] ^ b[4]);

    if (pulses_pair(out, 3456u, 1728u) != 0) return -ENOSPC;
    for (int i = 0; i < 6; i++) {
        if (pulses_bits_lsb(out, b[i], 8, 432u, 432u, 1296u) != 0) return -ENOSPC;
    }
    return pulses_pair(out, 432u, 25000u);
}

static int
encode_jvc(vayu_ir_pulses_t *out, uint32_t addr8, uint32_t cmd8)
{
    pulses_init(out, 38000u);
    uint16_t bits = (uint16_t)((addr8 & 0xffu) | ((cmd8 & 0xffu) << 8));
    if (pulses_pair(out, 8400u, 4200u) != 0) return -ENOSPC;
    if (pulses_bits_lsb(out, bits, 16, 525u, 525u, 1575u) != 0) return -ENOSPC;
    if (pulses_pair(out, 525u, 20000u) != 0) return -ENOSPC;
    /* JVC repeat frame (no header) */
    if (pulses_bits_lsb(out, bits, 16, 525u, 525u, 1575u) != 0) return -ENOSPC;
    return pulses_pair(out, 525u, 20000u);
}

static int
encode_canon_shutter(vayu_ir_pulses_t *out, uint32_t delay_2s)
{
    /* Canon RC-6: 32.768 kHz, two 488 us bursts separated by 7330 us (instant) or 5360 us (2s delay) */
    pulses_init(out, 32768u);
    if (pulses_pair(out, 488u, delay_2s ? 5360u : 7330u) != 0) return -ENOSPC;
    return pulses_pair(out, 488u, 10000u);
}

static int
encode_nikon_shutter(vayu_ir_pulses_t *out)
{
    /* Nikon ML-L3: 38.4 kHz, classic 2x shutter sequence */
    pulses_init(out, 38400u);
    for (int f = 0; f < 2; f++) {
        if (pulses_pair(out, 2000u, 27830u) != 0) return -ENOSPC;
        if (pulses_pair(out, 390u, 1580u) != 0) return -ENOSPC;
        if (pulses_pair(out, 410u, 3580u) != 0) return -ENOSPC;
        if (pulses_pair(out, 400u, f == 0 ? 63200u : 10000u) != 0) return -ENOSPC;
    }
    return 0;
}

int
vayu_ir_encode_code(const vayu_ir_code_t *code, uint8_t toggle_bit, vayu_ir_pulses_t *out)
{
    if (code == NULL || out == NULL) {
        return -EINVAL;
    }
    switch (code->proto) {
    case VAYU_IR_PROTO_NEC: {
        uint8_t a = (uint8_t)(code->addr & 0xffu);
        uint8_t c = (uint8_t)(code->cmd & 0xffu);
        uint32_t bits = (uint32_t)a | ((uint32_t)(uint8_t)(~a) << 8) |
                        ((uint32_t)c << 16) | ((uint32_t)(uint8_t)(~c) << 24);
        return encode_nec_bits32(out, bits, false);
    }
    case VAYU_IR_PROTO_NECX: {
        uint16_t a = (uint16_t)(code->addr & 0xffffu);
        uint8_t c = (uint8_t)(code->cmd & 0xffu);
        uint32_t bits = (uint32_t)a | ((uint32_t)c << 16) | ((uint32_t)(uint8_t)(~c) << 24);
        return encode_nec_bits32(out, bits, false);
    }
    case VAYU_IR_PROTO_NEC32:
        return encode_nec_bits32(out, code->addr, true);
    case VAYU_IR_PROTO_SAMSUNG32:
        return encode_samsung32(out, code->addr);
    case VAYU_IR_PROTO_SONY12:
        return encode_sony(out, code->cmd, code->addr, 0, 12);
    case VAYU_IR_PROTO_SONY15:
        return encode_sony(out, code->cmd, code->addr, 0, 15);
    case VAYU_IR_PROTO_SONY20:
        return encode_sony(out, code->cmd, code->addr, code->extra, 20);
    case VAYU_IR_PROTO_RC5:
        return encode_rc5(out, code->addr, code->cmd, toggle_bit);
    case VAYU_IR_PROTO_RC6:
        return encode_rc6(out, code->addr, code->cmd, toggle_bit);
    case VAYU_IR_PROTO_PANASONIC:
        return encode_panasonic(out, code->addr ? code->addr : 0x2002u, code->extra, code->cmd);
    case VAYU_IR_PROTO_JVC:
        return encode_jvc(out, code->addr, code->cmd);
    case VAYU_IR_PROTO_CANON:
        return encode_canon_shutter(out, code->cmd);
    case VAYU_IR_PROTO_NIKON:
        return encode_nikon_shutter(out);
    case VAYU_IR_PROTO_RAW_BURST: {
        uint32_t hz = (code->addr >= 10000u && code->addr <= 100000u) ? code->addr : 38000u;
        uint32_t ms = (code->cmd >= 10u && code->cmd <= 500u) ? code->cmd : 200u;
        pulses_init(out, hz);
        out->duty_num = 1;
        out->duty_den = 2; /* 50% duty for maximum brightness in camera LED test */
        return pulses_pair(out, ms * 1000u, 10000u);
    }
    default:
        return -EINVAL;
    }
}

/* ---- Air Conditioner (HVAC) stateful encoders ---- */

static int
clamp_temp(int t, int lo, int hi)
{
    if (t < lo) return lo;
    if (t > hi) return hi;
    return t;
}

/* Midea / Coolix 48-bit (B0, ~B0, B1, ~B1, B2, ~B2) sent twice */
static int
encode_ac_midea(const vayu_ac_state_t *st, vayu_ir_pulses_t *out)
{
    /* Gray-code-like temperature table for 17..30 C in Coolix/Midea */
    static const uint8_t midea_temp[14] = {
        0x0, 0x1, 0x3, 0x2, 0x6, 0x7, 0x5, 0x4, 0xC, 0xD, 0x9, 0x8, 0xA, 0xB
    };
    uint8_t b0 = 0xB2;
    uint8_t b1 = 0x00;
    uint8_t b2 = 0x00;

    if (!st->power) {
        /* Standard Midea/Coolix power-off packet */
        b0 = 0xB2;
        b1 = 0x7B;
        b2 = 0xE0;
    } else if (st->swing && !st->turbo && !st->sleep_mode && st->temp_c == 0) {
        b0 = 0xB2; b1 = 0x6B; b2 = 0xE0;
    } else {
        int t = clamp_temp(st->temp_c, 17, 30);
        uint8_t tcode = midea_temp[t - 17];
        uint8_t fan_bits = 0xB0; /* Auto */
        switch (st->fan) {
        case VAYU_AC_FAN_LOW:  fan_bits = 0x90; break;
        case VAYU_AC_FAN_MED:  fan_bits = 0x50; break;
        case VAYU_AC_FAN_HIGH: fan_bits = 0x30; break;
        default:               fan_bits = 0xB0; break;
        }
        uint8_t mode_bits = 0x00; /* Cool */
        switch (st->mode) {
        case VAYU_AC_MODE_COOL: mode_bits = 0x00; break;
        case VAYU_AC_MODE_DRY:  mode_bits = 0x04; fan_bits = 0x10; break;
        case VAYU_AC_MODE_AUTO: mode_bits = 0x08; fan_bits = 0x10; break;
        case VAYU_AC_MODE_HEAT: mode_bits = 0x0C; break;
        case VAYU_AC_MODE_FAN:  mode_bits = 0x04; tcode = 0x0E; break;
        }
        b1 = (uint8_t)(fan_bits | 0x0F);
        b2 = (uint8_t)((tcode << 4) | mode_bits);
    }

    uint8_t frame[6] = { b0, (uint8_t)(~b0), b1, (uint8_t)(~b1), b2, (uint8_t)(~b2) };
    pulses_init(out, 38000u);
    for (int rep = 0; rep < 2; rep++) {
        if (pulses_pair(out, 4400u, 4400u) != 0) return -ENOSPC;
        for (int i = 0; i < 6; i++) {
            if (pulses_bits_msb(out, frame[i], 8, 540u, 540u, 1620u) != 0) return -ENOSPC;
        }
        if (pulses_pair(out, 540u, rep == 0 ? 5200u : 20000u) != 0) return -ENOSPC;
    }
    return 0;
}

/* Gree YB1F2 64-bit + 3-bit separator (010) + 4-bit checksum */
static int
encode_ac_gree(const vayu_ac_state_t *st, vayu_ir_pulses_t *out)
{
    uint8_t d[8];
    memset(d, 0, sizeof(d));
    int t = clamp_temp(st->temp_c, 16, 30);

    uint8_t mode_code = 0; /* Auto */
    switch (st->mode) {
    case VAYU_AC_MODE_AUTO: mode_code = 0; break;
    case VAYU_AC_MODE_COOL: mode_code = 1; break;
    case VAYU_AC_MODE_DRY:  mode_code = 2; break;
    case VAYU_AC_MODE_FAN:  mode_code = 3; break;
    case VAYU_AC_MODE_HEAT: mode_code = 4; break;
    }
    uint8_t fan_code = (uint8_t)(st->fan & 3u);

    d[0] = (uint8_t)((mode_code & 0x07u) | ((st->power ? 1u : 0u) << 3) |
                     ((fan_code & 0x03u) << 4) | ((st->swing ? 1u : 0u) << 6) |
                     ((st->sleep_mode ? 1u : 0u) << 7));
    d[1] = (uint8_t)((t - 16) & 0x0fu);
    d[2] = (uint8_t)((st->turbo ? 0x10u : 0u) | 0x20u); /* light on by default */
    d[3] = 0x50; /* standard Gree YB1F2 fixed nibble */
    d[4] = (uint8_t)(st->swing ? 0x01u : 0x00u);
    d[5] = 0x00;
    d[6] = 0x00;
    uint8_t cksum = (uint8_t)(((d[0] & 0x0fu) + (d[1] & 0x0fu) + (d[2] & 0x0fu) + (d[3] & 0x0fu) +
                               ((d[4] & 0xf0u) >> 4) + ((d[5] & 0xf0u) >> 4) +
                               ((d[6] & 0xf0u) >> 4) + 10u) & 0x0fu);
    d[7] = (uint8_t)(cksum << 4);

    pulses_init(out, 38000u);
    if (pulses_pair(out, 9000u, 4500u) != 0) return -ENOSPC;
    for (int i = 0; i < 4; i++) {
        if (pulses_bits_lsb(out, d[i], 8, 620u, 540u, 1660u) != 0) return -ENOSPC;
    }
    /* 3-bit separator 0, 1, 0 */
    if (pulses_bits_lsb(out, 0x2u, 3, 620u, 540u, 1660u) != 0) return -ENOSPC;
    if (pulses_pair(out, 620u, 19980u) != 0) return -ENOSPC;
    for (int i = 4; i < 8; i++) {
        if (pulses_bits_lsb(out, d[i], 8, 620u, 540u, 1660u) != 0) return -ENOSPC;
    }
    return pulses_pair(out, 620u, 20000u);
}

/* LG Air Conditioner 28-bit frame with 4-bit nibble sum checksum */
static int
encode_ac_lg(const vayu_ac_state_t *st, vayu_ir_pulses_t *out)
{
    uint32_t data = 0x8800000u;
    if (!st->power) {
        data = 0x88C0051u; /* Official LG AC Power OFF (0+8+8+C+0+0+5 = 0x21 -> 1) */
    } else {
        int t = clamp_temp(st->temp_c, 18, 30);
        uint32_t mode = 0; /* Cool */
        switch (st->mode) {
        case VAYU_AC_MODE_COOL: mode = 0; break;
        case VAYU_AC_MODE_DRY:  mode = 1; break;
        case VAYU_AC_MODE_FAN:  mode = 2; break;
        case VAYU_AC_MODE_AUTO: mode = 3; break;
        case VAYU_AC_MODE_HEAT: mode = 4; break;
        }
        uint32_t fan = 5; /* Auto */
        switch (st->fan) {
        case VAYU_AC_FAN_LOW:  fan = 0; break;
        case VAYU_AC_FAN_MED:  fan = 2; break;
        case VAYU_AC_FAN_HIGH: fan = 4; break;
        default:               fan = 5; break;
        }
        uint32_t tcode = (uint32_t)(t - 15) & 0x0fu;
        /* Format: 8 8 0 mode temp fan cksum */
        uint32_t body = 0x880000u | (mode << 8) | (tcode << 4) | fan;
        uint32_t sum = 0;
        for (int s = 0; s < 24; s += 4) {
            sum += (body >> s) & 0x0fu;
        }
        data = (body << 4) | (sum & 0x0fu);
    }

    pulses_init(out, 38000u);
    if (pulses_pair(out, 8400u, 4200u) != 0) return -ENOSPC;
    if (pulses_bits_msb(out, data, 28, 550u, 550u, 1550u) != 0) return -ENOSPC;
    return pulses_pair(out, 550u, 20000u);
}

/* Samsung AC 14-byte (2 x 7-byte) standard packet with popcount checksum */
static int
encode_ac_samsung(const vayu_ac_state_t *st, vayu_ir_pulses_t *out)
{
    uint8_t s1[7] = { 0x02, 0x92, 0x0F, 0x00, 0x00, 0x00, 0xF0 };
    uint8_t s2[7] = { 0x01, 0x02, 0xFE, 0x71, 0x00, 0x00, 0xF0 };
    int t = clamp_temp(st->temp_c, 16, 30);

    if (!st->power) {
        s1[1] = 0xB2;
        s2[6] = 0xC0;
    } else {
        uint8_t mode = 1; /* Cool */
        switch (st->mode) {
        case VAYU_AC_MODE_AUTO: mode = 0; break;
        case VAYU_AC_MODE_COOL: mode = 1; break;
        case VAYU_AC_MODE_DRY:  mode = 2; break;
        case VAYU_AC_MODE_FAN:  mode = 3; break;
        case VAYU_AC_MODE_HEAT: mode = 4; break;
        }
        uint8_t fan = 0;
        switch (st->fan) {
        case VAYU_AC_FAN_LOW:  fan = 2; break;
        case VAYU_AC_FAN_MED:  fan = 4; break;
        case VAYU_AC_FAN_HIGH: fan = 5; break;
        default:               fan = 0; break;
        }
        s2[4] = (uint8_t)((t - 16) << 4);
        s2[5] = (uint8_t)((mode << 4) | (fan << 1) | (st->swing ? 0x01u : 0x00u));
        s2[6] = 0xF0;
    }

    /* Samsung AC checksum: 16 - (popcount of bits in bytes 1..6 except checksum nibble) */
    uint8_t *secs[2] = { s1, s2 };
    for (int k = 0; k < 2; k++) {
        uint8_t *b = secs[k];
        b[1] &= 0x0fu;
        unsigned ones = 0;
        for (int i = 1; i < 7; i++) {
            uint8_t v = b[i];
            while (v) { ones += v & 1u; v >>= 1; }
        }
        uint8_t cks = (uint8_t)((16u - (ones & 0x0fu)) & 0x0fu);
        b[1] = (uint8_t)((cks << 4) | (b[1] & 0x0fu));
    }

    pulses_init(out, 38000u);
    for (int k = 0; k < 2; k++) {
        if (pulses_pair(out, 600u, 17900u) != 0) return -ENOSPC;
        if (pulses_pair(out, 3000u, 9000u) != 0) return -ENOSPC;
        for (int i = 0; i < 7; i++) {
            if (pulses_bits_lsb(out, secs[k][i], 8, 500u, 500u, 1500u) != 0) return -ENOSPC;
        }
        if (pulses_pair(out, 500u, k == 0 ? 3000u : 20000u) != 0) return -ENOSPC;
    }
    return 0;
}

/* Haier AC 13-byte (0xA6 header + byte-sum checksum) */
static int
encode_ac_haier(const vayu_ac_state_t *st, vayu_ir_pulses_t *out)
{
    uint8_t d[13];
    memset(d, 0, sizeof(d));
    int t = clamp_temp(st->temp_c, 16, 30);

    d[0] = 0xA6;
    d[1] = (uint8_t)(((t - 16) << 4) | (st->swing ? 0x0Cu : 0x00u));
    d[4] = st->power ? 0x40u : 0x00u;
    uint8_t fan = 5;
    switch (st->fan) {
    case VAYU_AC_FAN_HIGH: fan = 1; break;
    case VAYU_AC_FAN_MED:  fan = 2; break;
    case VAYU_AC_FAN_LOW:  fan = 3; break;
    default:               fan = 5; break;
    }
    d[5] = (uint8_t)(fan << 5);
    uint8_t mode = 0;
    switch (st->mode) {
    case VAYU_AC_MODE_AUTO: mode = 0; break;
    case VAYU_AC_MODE_COOL: mode = 1; break;
    case VAYU_AC_MODE_DRY:  mode = 2; break;
    case VAYU_AC_MODE_HEAT: mode = 4; break;
    case VAYU_AC_MODE_FAN:  mode = 6; break;
    }
    d[7] = (uint8_t)((mode << 5) | (st->sleep_mode ? 0x80u : 0u));
    d[8] = st->turbo ? 0x40u : 0x00u;
    uint32_t sum = 0;
    for (int i = 0; i < 12; i++) sum += d[i];
    d[12] = (uint8_t)(sum & 0xffu);

    pulses_init(out, 38000u);
    if (pulses_pair(out, 3000u, 3000u) != 0) return -ENOSPC;
    if (pulses_pair(out, 3000u, 4300u) != 0) return -ENOSPC;
    for (int i = 0; i < 13; i++) {
        if (pulses_bits_msb(out, d[i], 8, 520u, 650u, 1650u) != 0) return -ENOSPC;
    }
    return pulses_pair(out, 520u, 20000u);
}

/* Daikin ARC compact 2-frame HVAC packet with exact byte-sum checksums */
static int
encode_ac_daikin(const vayu_ac_state_t *st, vayu_ir_pulses_t *out)
{
    uint8_t f1[8]  = { 0x11, 0xDA, 0x27, 0x00, 0xC5, 0x00, 0x00, 0xD7 };
    uint8_t f2[19] = { 0x11, 0xDA, 0x27, 0x00, 0x00, 0x00, 0x00, 0x00,
                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC1,
                       0x80, 0x00, 0x00 };
    int t = clamp_temp(st->temp_c, 18, 30);

    uint8_t mode = 3; /* Cool */
    switch (st->mode) {
    case VAYU_AC_MODE_AUTO: mode = 0; break;
    case VAYU_AC_MODE_DRY:  mode = 2; break;
    case VAYU_AC_MODE_COOL: mode = 3; break;
    case VAYU_AC_MODE_HEAT: mode = 4; break;
    case VAYU_AC_MODE_FAN:  mode = 6; break;
    }
    f2[5] = (uint8_t)((mode << 4) | 0x08u | (st->power ? 0x01u : 0x00u));
    f2[6] = (uint8_t)(t * 2);
    uint8_t fan = 0xA0; /* Auto */
    switch (st->fan) {
    case VAYU_AC_FAN_LOW:  fan = 0x30; break;
    case VAYU_AC_FAN_MED:  fan = 0x50; break;
    case VAYU_AC_FAN_HIGH: fan = 0x70; break;
    default:               fan = 0xA0; break;
    }
    f2[8] = (uint8_t)(fan | (st->swing ? 0x0Fu : 0x00u));
    f2[13] = st->turbo ? 0x01u : 0x00u;

    uint32_t s1 = 0, s2 = 0;
    for (int i = 0; i < 7; i++) s1 += f1[i];
    f1[7] = (uint8_t)(s1 & 0xffu);
    for (int i = 0; i < 18; i++) s2 += f2[i];
    f2[18] = (uint8_t)(s2 & 0xffu);

    pulses_init(out, 38000u);
    /* Frame 1 */
    if (pulses_pair(out, 3650u, 1620u) != 0) return -ENOSPC;
    for (int i = 0; i < 8; i++) {
        if (pulses_bits_lsb(out, f1[i], 8, 430u, 430u, 1300u) != 0) return -ENOSPC;
    }
    if (pulses_pair(out, 430u, 29000u) != 0) return -ENOSPC;
    /* Frame 2 */
    if (pulses_pair(out, 3650u, 1620u) != 0) return -ENOSPC;
    for (int i = 0; i < 19; i++) {
        if (pulses_bits_lsb(out, f2[i], 8, 430u, 430u, 1300u) != 0) return -ENOSPC;
    }
    return pulses_pair(out, 430u, 20000u);
}

int
vayu_ir_encode_ac(const vayu_ac_state_t *st, vayu_ir_pulses_t *out)
{
    if (st == NULL || out == NULL) {
        return -EINVAL;
    }
    switch (st->brand) {
    case VAYU_AC_BRAND_MIDEA:   return encode_ac_midea(st, out);
    case VAYU_AC_BRAND_GREE:    return encode_ac_gree(st, out);
    case VAYU_AC_BRAND_LG:      return encode_ac_lg(st, out);
    case VAYU_AC_BRAND_SAMSUNG: return encode_ac_samsung(st, out);
    case VAYU_AC_BRAND_HAIER:   return encode_ac_haier(st, out);
    case VAYU_AC_BRAND_DAIKIN:  return encode_ac_daikin(st, out);
    default:                    return -EINVAL;
    }
}

/* ---- Pronto Hex parser ---- */

int
vayu_ir_parse_pronto(const char *hex_str, vayu_ir_pulses_t *out)
{
    if (hex_str == NULL || out == NULL) {
        return -EINVAL;
    }
    uint16_t words[VAYU_IR_MAX_PULSES + 8];
    size_t nwords = 0;
    const char *p = hex_str;

    while (*p != '\0') {
        while (*p != '\0' && (isspace((unsigned char)*p) || *p == ',' || *p == ';')) {
            p++;
        }
        if (*p == '\0') break;
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 16);
        if (end == p || v > 0xffffUL) {
            return -EINVAL;
        }
        if (nwords >= sizeof(words) / sizeof(words[0])) {
            return -ENOSPC;
        }
        words[nwords++] = (uint16_t)v;
        p = end;
    }

    /* Pronto learned format: 0000 <freq_code> <seq1_pairs> <seq2_pairs> <pairs...> */
    if (nwords < 6 || words[0] != 0x0000u || words[1] == 0u) {
        return -EINVAL;
    }
    uint32_t seq1 = words[2];
    uint32_t seq2 = words[3];
    size_t total_items = (size_t)(seq1 + seq2) * 2u;
    if (total_items == 0 || 4u + total_items > nwords || total_items > VAYU_IR_MAX_PULSES) {
        return -EINVAL;
    }

    /* Pronto carrier period in us = freq_code * 0.241246; Hz = 4145146 / freq_code */
    uint32_t carrier_hz = (uint32_t)((4145146ULL + words[1] / 2u) / words[1]);
    if (carrier_hz < 10000u || carrier_hz > 100000u) {
        return -EINVAL;
    }
    pulses_init(out, carrier_hz);
    for (size_t i = 0; i < total_items; i++) {
        uint32_t ticks = words[4u + i];
        uint32_t us = (uint32_t)(((uint64_t)ticks * 1000000ULL + carrier_hz / 2u) / carrier_hz);
        if (us == 0) us = 1;
        if (pulses_add(out, us) != 0) return -ENOSPC;
    }
    return 0;
}

/* ---- Exact 1.92 MHz SPI waveform synthesizer ---- */

int
vayu_ir_render_spi(const vayu_ir_pulses_t *pulses, uint8_t *out_buf, size_t max_bytes)
{
    if (pulses == NULL || out_buf == NULL || pulses->count == 0 ||
        pulses->carrier_hz < 10000u || pulses->carrier_hz > (VAYU_IR_BIT_RATE / 2u)) {
        return -EINVAL;
    }
    uint32_t dnum = pulses->duty_num ? pulses->duty_num : 1u;
    uint32_t dden = pulses->duty_den ? pulses->duty_den : 3u;
    if (dnum > dden) {
        dnum = 1;
        dden = 2;
    }

    uint64_t total_us = 0;
    for (size_t i = 0; i < pulses->count; i++) {
        total_us += pulses->durations_us[i];
    }
    if (total_us == 0) {
        return -EINVAL;
    }

    /* 1.92 Mbit/s = 48/25 bits per us. Round up to whole 32-bit SPI words. */
    uint64_t total_bits = (total_us * VAYU_IR_BIT_RATE + 500000ULL) / 1000000ULL;
    uint64_t nwords = (total_bits + 31ULL) / 32ULL;
    uint64_t nbytes = nwords * 4ULL;
    size_t limit = max_bytes < VAYU_IR_MAX_BYTES ? max_bytes : VAYU_IR_MAX_BYTES;
    if (nbytes == 0 || nbytes > limit) {
        return -ENOSPC;
    }

    memset(out_buf, 0, (size_t)nbytes);

    /*
     * Bresenham phase accumulator for exact carrier frequency (e.g. 38000.0 Hz, 36700.0 Hz,
     * 40000.0 Hz) + cumulative us->bit boundary tracking (zero cumulative timing drift).
     *
     * Wire order matches vayu_ir.c:ir_fifo_word():
     *   bit 31 of each 32-bit word is transmitted FIRST;
     *   word is stored little-endian in out_buf[4*w + 0..3].
     */
    const uint64_t rate = VAYU_IR_BIT_RATE;
    const uint64_t carrier = pulses->carrier_hz;
    const uint64_t on_thresh = (rate * dnum) / dden;

    uint64_t cur_bit = 0;
    uint64_t cum_us = 0;
    uint32_t word = 0;
    uint32_t wpos = 0;
    size_t   widx = 0;

    for (size_t i = 0; i < pulses->count; i++) {
        bool is_mark = ((i & 1u) == 0);
        cum_us += pulses->durations_us[i];
        uint64_t target_bit = (cum_us * rate + 500000ULL) / 1000000ULL;
        if (target_bit > total_bits) {
            target_bit = total_bits;
        }
        uint64_t phase = 0; /* restart carrier phase cleanly at start of every mark */
        while (cur_bit < target_bit) {
            uint32_t bit_val = 0;
            if (is_mark) {
                bit_val = (phase < on_thresh) ? 1u : 0u;
                phase += carrier;
                if (phase >= rate) {
                    phase -= rate;
                }
            }
            word = (word << 1) | bit_val;
            wpos++;
            if (wpos == 32u) {
                size_t at = widx * 4u;
                out_buf[at + 0] = (uint8_t)(word & 0xffu);
                out_buf[at + 1] = (uint8_t)((word >> 8) & 0xffu);
                out_buf[at + 2] = (uint8_t)((word >> 16) & 0xffu);
                out_buf[at + 3] = (uint8_t)((word >> 24) & 0xffu);
                widx++;
                word = 0;
                wpos = 0;
            }
            cur_bit++;
        }
    }

    if (wpos != 0) {
        word <<= (32u - wpos); /* trailing padding bits = 0 (IR LED off) */
        size_t at = widx * 4u;
        out_buf[at + 0] = (uint8_t)(word & 0xffu);
        out_buf[at + 1] = (uint8_t)((word >> 8) & 0xffu);
        out_buf[at + 2] = (uint8_t)((word >> 16) & 0xffu);
        out_buf[at + 3] = (uint8_t)((word >> 24) & 0xffu);
        widx++;
    }

    return (int)(widx * 4u);
}

/* ---- /dev/vayu-ir hardware TX ---- */

bool
vayu_ir_hw_available(void)
{
    return access(VAYU_IR_DEV_PATH, W_OK) == 0;
}

int
vayu_ir_tx_spi(const uint8_t *buf, size_t nbytes)
{
    if (buf == NULL || nbytes == 0 || (nbytes & 3u) != 0 || nbytes > VAYU_IR_MAX_BYTES) {
        return -EINVAL;
    }
    int fd = open(VAYU_IR_DEV_PATH, O_WRONLY);
    if (fd < 0) {
        return -errno;
    }
    ssize_t wr;
    do {
        wr = write(fd, buf, nbytes);
    } while (wr < 0 && errno == EINTR);
    int saved_err = (wr < 0) ? errno : 0;
    close(fd);
    if (wr < 0) {
        return -saved_err;
    }
    if ((size_t)wr != nbytes) {
        return -EIO;
    }
    return 0;
}

int
vayu_ir_send_pulses(const vayu_ir_pulses_t *pulses, size_t *out_bytes_sent)
{
    uint8_t *buf = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    if (buf == NULL) {
        return -ENOMEM;
    }
    int nbytes = vayu_ir_render_spi(pulses, buf, VAYU_IR_MAX_BYTES);
    if (nbytes < 0) {
        free(buf);
        return nbytes;
    }
    if (out_bytes_sent != NULL) {
        *out_bytes_sent = (size_t)nbytes;
    }
    int rc = vayu_ir_tx_spi(buf, (size_t)nbytes);
    free(buf);
    return rc;
}

int
vayu_ir_send_code(const vayu_ir_code_t *code, uint8_t toggle_bit, size_t *out_bytes_sent)
{
    vayu_ir_pulses_t pulses;
    int rc = vayu_ir_encode_code(code, toggle_bit, &pulses);
    if (rc != 0) return rc;
    return vayu_ir_send_pulses(&pulses, out_bytes_sent);
}

int
vayu_ir_send_ac(const vayu_ac_state_t *st, size_t *out_bytes_sent)
{
    vayu_ir_pulses_t pulses;
    int rc = vayu_ir_encode_ac(st, &pulses);
    if (rc != 0) return rc;
    return vayu_ir_send_pulses(&pulses, out_bytes_sent);
}

int
vayu_ir_send_pronto(const char *hex_str, size_t *out_bytes_sent)
{
    vayu_ir_pulses_t pulses;
    int rc = vayu_ir_parse_pronto(hex_str, &pulses);
    if (rc != 0) return rc;
    return vayu_ir_send_pulses(&pulses, out_bytes_sent);
}

/* ---- Raw microsecond & Flipper Zero .ir parser ---- */

static uint8_t
bitrev8(uint8_t x)
{
    x = (uint8_t)(((x & 0xF0u) >> 4) | ((x & 0x0Fu) << 4));
    x = (uint8_t)(((x & 0xCCu) >> 2) | ((x & 0x33u) << 2));
    x = (uint8_t)(((x & 0xAAu) >> 1) | ((x & 0x55u) << 1));
    return x;
}

int
vayu_ir_parse_raw_us(const char *us_str, uint32_t carrier_hz, uint32_t duty_num, uint32_t duty_den,
                     vayu_ir_pulses_t *out)
{
    if (us_str == NULL || out == NULL) {
        return -EINVAL;
    }
    uint32_t hz = (carrier_hz >= 10000u && carrier_hz <= 100000u) ? carrier_hz : 38000u;
    pulses_init(out, hz);
    out->duty_num = duty_num ? duty_num : 1u;
    out->duty_den = duty_den ? duty_den : 3u;

    const char *p = us_str;
    uint64_t total_us = 0;
    /* Keep total duration <= 600 ms so SPI waveform always fits within 150,000 B (625 ms) */
    const uint64_t max_us = 600000ULL;

    while (*p != '\0') {
        while (*p != '\0' && (isspace((unsigned char)*p) || *p == ',' || *p == ';')) p++;
        if (*p == '\0') break;
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p) {
            return -EINVAL;
        }
        p = end;
        if (v == 0) v = 1;
        if (v > 200000UL) v = 200000UL;
        if (out->count >= VAYU_IR_MAX_PULSES || total_us + v > max_us) {
            break;
        }
        out->durations_us[out->count++] = (uint32_t)v;
        total_us += v;
    }
    if (out->count == 0) {
        return -EINVAL;
    }
    return 0;
}

static void
parse_hex_bytes4(const char *s, uint8_t b[4])
{
    b[0] = b[1] = b[2] = b[3] = 0;
    const char *p = s;
    for (int i = 0; i < 4 && *p != '\0'; i++) {
        while (*p != '\0' && isspace((unsigned char)*p)) p++;
        if (*p == '\0') break;
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 16);
        if (end == p) break;
        b[i] = (uint8_t)(v & 0xffu);
        p = end;
    }
}

static bool
trim_line_kv(const char *line, size_t len, const char *key, char *val_out, size_t val_cap)
{
    size_t klen = strlen(key);
    while (len > 0 && (*line == ' ' || *line == '\t')) { line++; len--; }
    if (len < klen || strncmp(line, key, klen) != 0) return false;
    const char *v = line + klen;
    size_t vlen = len - klen;
    while (vlen > 0 && (*v == ' ' || *v == '\t')) { v++; vlen--; }
    while (vlen > 0 && (v[vlen - 1] == '\r' || v[vlen - 1] == '\n' || v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) {
        vlen--;
    }
    if (vlen >= val_cap) vlen = val_cap - 1;
    memcpy(val_out, v, vlen);
    val_out[vlen] = '\0';
    return true;
}

typedef struct {
    bool     has_name;
    char     name[64];
    char     type[16];
    char     protocol[32];
    uint8_t  addr_b[4];
    uint8_t  cmd_b[4];
    uint32_t freq;
    uint32_t duty_num;
    uint32_t duty_den;
    char     raw_data[16384];
} flipper_block_t;

static bool
finalize_flipper_block(const flipper_block_t *blk, vayu_ir_flipper_sig_t *dst)
{
    if (!blk->has_name || blk->name[0] == '\0' || blk->type[0] == '\0') {
        return false;
    }
    memset(dst, 0, sizeof(*dst));
    size_t nlen = strlen(blk->name);
    if (nlen >= sizeof(dst->name)) nlen = sizeof(dst->name) - 1;
    memcpy(dst->name, blk->name, nlen);
    dst->name[nlen] = '\0';

    if (strcmp(blk->type, "raw") == 0) {
        if (blk->raw_data[0] == '\0') return false;
        dst->is_raw = true;
        return vayu_ir_parse_raw_us(blk->raw_data, blk->freq ? blk->freq : 38000u,
                                    blk->duty_num ? blk->duty_num : 1u,
                                    blk->duty_den ? blk->duty_den : 3u, &dst->raw) == 0;
    }

    if (strcmp(blk->type, "parsed") != 0) {
        return false;
    }
    dst->is_raw = false;
    const char *pr = blk->protocol;
    const uint8_t *a = blk->addr_b;
    const uint8_t *c = blk->cmd_b;

    if (strcmp(pr, "NEC") == 0) {
        dst->code.proto = VAYU_IR_PROTO_NEC;
        dst->code.addr = a[0];
        dst->code.cmd  = c[0];
        return true;
    }
    if (strcmp(pr, "NECext") == 0 || strcmp(pr, "NEC42") == 0 || strcmp(pr, "NEC42ext") == 0) {
        dst->code.proto = VAYU_IR_PROTO_NECX;
        dst->code.addr = (uint32_t)a[0] | ((uint32_t)a[1] << 8);
        dst->code.cmd  = c[0];
        return true;
    }
    if (strcmp(pr, "Samsung32") == 0) {
        /* Flipper stores Samsung32 LSB-first: a[0], a[0], c[0], ~c[0] -> convert to MSB32 */
        uint8_t ma = bitrev8(a[0]);
        uint8_t mc = bitrev8(c[0]);
        uint8_t mci = (uint8_t)(~mc);
        dst->code.proto = VAYU_IR_PROTO_SAMSUNG32;
        dst->code.addr = ((uint32_t)ma << 24) | ((uint32_t)ma << 16) | ((uint32_t)mc << 8) | mci;
        dst->code.cmd  = 0;
        return true;
    }
    if (strcmp(pr, "SIRC") == 0) {
        dst->code.proto = VAYU_IR_PROTO_SONY12;
        dst->code.addr = a[0] & 0x1fu;
        dst->code.cmd  = c[0] & 0x7fu;
        return true;
    }
    if (strcmp(pr, "SIRC15") == 0) {
        dst->code.proto = VAYU_IR_PROTO_SONY15;
        dst->code.addr = a[0];
        dst->code.cmd  = c[0] & 0x7fu;
        return true;
    }
    if (strcmp(pr, "SIRC20") == 0) {
        dst->code.proto = VAYU_IR_PROTO_SONY20;
        dst->code.addr  = a[0] & 0x1fu;
        dst->code.extra = (uint32_t)(((a[0] >> 5) & 0x07u) | ((a[1] & 0x1fu) << 3));
        dst->code.cmd   = c[0] & 0x7fu;
        return true;
    }
    if (strcmp(pr, "RC5") == 0 || strcmp(pr, "RC5X") == 0) {
        dst->code.proto = VAYU_IR_PROTO_RC5;
        dst->code.addr = a[0] & 0x1fu;
        dst->code.cmd  = c[0] & 0x7fu;
        return true;
    }
    if (strcmp(pr, "RC6") == 0) {
        dst->code.proto = VAYU_IR_PROTO_RC6;
        dst->code.addr = a[0];
        dst->code.cmd  = c[0];
        return true;
    }
    if (strcmp(pr, "Kaseikyo") == 0) {
        dst->code.proto = VAYU_IR_PROTO_PANASONIC;
        dst->code.addr  = (uint32_t)a[0] | ((uint32_t)a[1] << 8);
        dst->code.extra = (uint32_t)a[2] | ((uint32_t)a[3] << 8);
        dst->code.cmd   = c[0];
        return true;
    }
    if (strcmp(pr, "JVC") == 0) {
        dst->code.proto = VAYU_IR_PROTO_JVC;
        dst->code.addr = a[0];
        dst->code.cmd  = c[0];
        return true;
    }
    return false;
}

int
vayu_ir_parse_flipper_ir(const char *ir_text, vayu_ir_flipper_sig_t *out_sigs, size_t max_sigs)
{
    if (ir_text == NULL || out_sigs == NULL || max_sigs == 0) {
        return -EINVAL;
    }
    flipper_block_t *blk = (flipper_block_t *)calloc(1, sizeof(*blk));
    if (blk == NULL) {
        return -ENOMEM;
    }

    size_t count = 0;
    const char *p = ir_text;
    char val[16384];

    while (*p != '\0') {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);

        if (len > 0 && p[0] == '#') {
            if (blk->has_name && count < max_sigs) {
                if (finalize_flipper_block(blk, &out_sigs[count])) {
                    count++;
                }
            }
            memset(blk, 0, sizeof(*blk));
        } else if (trim_line_kv(p, len, "name:", val, sizeof(blk->name))) {
            if (blk->has_name && count < max_sigs) {
                if (finalize_flipper_block(blk, &out_sigs[count])) {
                    count++;
                }
                memset(blk, 0, sizeof(*blk));
            }
            blk->has_name = true;
            memcpy(blk->name, val, sizeof(blk->name));
        } else if (trim_line_kv(p, len, "type:", val, sizeof(blk->type))) {
            memcpy(blk->type, val, sizeof(blk->type));
        } else if (trim_line_kv(p, len, "protocol:", val, sizeof(blk->protocol))) {
            memcpy(blk->protocol, val, sizeof(blk->protocol));
        } else if (trim_line_kv(p, len, "address:", val, 64)) {
            parse_hex_bytes4(val, blk->addr_b);
        } else if (trim_line_kv(p, len, "command:", val, 64)) {
            parse_hex_bytes4(val, blk->cmd_b);
        } else if (trim_line_kv(p, len, "frequency:", val, 64)) {
            blk->freq = (uint32_t)strtoul(val, NULL, 10);
        } else if (trim_line_kv(p, len, "duty_cycle:", val, 64)) {
            double dc = strtod(val, NULL);
            if (dc > 0.05 && dc < 0.95) {
                blk->duty_num = (uint32_t)(dc * 100.0 + 0.5);
                blk->duty_den = 100u;
            }
        } else if (trim_line_kv(p, len, "data:", val, sizeof(blk->raw_data))) {
            memcpy(blk->raw_data, val, sizeof(blk->raw_data));
        }

        if (eol == NULL) break;
        p = eol + 1;
    }

    if (blk->has_name && count < max_sigs) {
        if (finalize_flipper_block(blk, &out_sigs[count])) {
            count++;
        }
    }
    free(blk);
    return (int)count;
}

int
vayu_ir_send_flipper_sig(const vayu_ir_flipper_sig_t *sig, uint8_t toggle_bit, size_t *out_bytes_sent)
{
    if (sig == NULL) return -EINVAL;
    if (sig->is_raw) {
        return vayu_ir_send_pulses(&sig->raw, out_bytes_sent);
    }
    return vayu_ir_send_code(&sig->code, toggle_bit, out_bytes_sent);
}

const char *
vayu_ir_proto_name(vayu_ir_proto_t proto)
{
    switch (proto) {
    case VAYU_IR_PROTO_NEC:       return "NEC";
    case VAYU_IR_PROTO_NECX:      return "NEC-Ext";
    case VAYU_IR_PROTO_NEC32:     return "NEC32";
    case VAYU_IR_PROTO_SAMSUNG32: return "Samsung32";
    case VAYU_IR_PROTO_SONY12:    return "Sony SIRC-12";
    case VAYU_IR_PROTO_SONY15:    return "Sony SIRC-15";
    case VAYU_IR_PROTO_SONY20:    return "Sony SIRC-20";
    case VAYU_IR_PROTO_RC5:       return "Philips RC5";
    case VAYU_IR_PROTO_RC6:       return "Philips RC6";
    case VAYU_IR_PROTO_PANASONIC: return "Panasonic";
    case VAYU_IR_PROTO_JVC:       return "JVC";
    case VAYU_IR_PROTO_CANON:     return "Canon RC-6";
    case VAYU_IR_PROTO_NIKON:     return "Nikon ML-L3";
    case VAYU_IR_PROTO_RAW_BURST: return "Raw Carrier";
    default:                      return "Unknown";
    }
}

const char *
vayu_ac_brand_name(vayu_ac_brand_t brand)
{
    switch (brand) {
    case VAYU_AC_BRAND_MIDEA:   return "Midea / Ballu / Electrolux";
    case VAYU_AC_BRAND_GREE:    return "Gree / Cooper&Hunter";
    case VAYU_AC_BRAND_LG:      return "LG";
    case VAYU_AC_BRAND_SAMSUNG: return "Samsung";
    case VAYU_AC_BRAND_HAIER:   return "Haier";
    case VAYU_AC_BRAND_DAIKIN:  return "Daikin";
    default:                    return "AC";
    }
}
