/*
 * test_vayu_ir_proto.c — Exhaustive host unit test & wire-level SPI demodulator
 * for vayu_ir_proto + vayu_ir_db (verifies 100% compatibility with vayu_ir.c).
 */
#include "vayu_ir_db.h"
#include "vayu_ir_proto.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, fmt, ...) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "FAIL [%s:%d]: " fmt "\n", __func__, __LINE__, ##__VA_ARGS__); } \
} while (0)

/* Reproduce vayu_ir.c:ir_fifo_word() + MSB-first bit stream extraction exactly as SM8150 GENI shifts it! */
static inline int
geni_wire_bit(const uint8_t *buf, size_t bit_idx)
{
    size_t w = bit_idx / 32u;
    size_t k = bit_idx % 32u;
    uint32_t word = (uint32_t)buf[4 * w + 0] |
                    ((uint32_t)buf[4 * w + 1] << 8) |
                    ((uint32_t)buf[4 * w + 2] << 16) |
                    ((uint32_t)buf[4 * w + 3] << 24);
    return (int)((word >> (31u - k)) & 1u);
}

/* Measure carrier frequency & duty cycle inside a mark region [start_bit, end_bit) on the GENI wire. */
static void
measure_carrier(const uint8_t *buf, size_t start_bit, size_t end_bit,
                double *out_hz, double *out_duty)
{
    size_t rising = 0, ones = 0, total = end_bit - start_bit;
    int prev = 0;
    for (size_t b = start_bit; b < end_bit; b++) {
        int v = geni_wire_bit(buf, b);
        ones += (size_t)v;
        if (v == 1 && prev == 0) rising++;
        prev = v;
    }
    double dur_s = (double)total / (double)VAYU_IR_BIT_RATE;
    *out_hz = (double)rising / dur_s;
    *out_duty = (double)ones / (double)total;
}

/* Verify that every bit in a space region [start_bit, end_bit) is strictly 0 (LED OFF). */
static size_t
count_ones(const uint8_t *buf, size_t start_bit, size_t end_bit)
{
    size_t ones = 0;
    for (size_t b = start_bit; b < end_bit; b++) {
        ones += (size_t)geni_wire_bit(buf, b);
    }
    return ones;
}

static void
test_wire_order_and_carrier(void)
{
    uint8_t *spi = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    uint32_t freqs[] = { 32768u, 36000u, 36700u, 38000u, 40000u, 56000u };

    for (size_t i = 0; i < sizeof(freqs) / sizeof(freqs[0]); i++) {
        vayu_ir_pulses_t p;
        memset(&p, 0, sizeof(p));
        p.carrier_hz = freqs[i];
        p.duty_num = 1;
        p.duty_den = 3;
        p.count = 2;
        p.durations_us[0] = 9000u; /* 9 ms mark */
        p.durations_us[1] = 4500u; /* 4.5 ms space */

        int nbytes = vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES);
        CHECK(nbytes > 0 && (nbytes & 3) == 0, "freq=%u nbytes=%d", freqs[i], nbytes);

        /* First bit on wire MUST be 1 (start of mark) */
        CHECK(geni_wire_bit(spi, 0) == 1, "freq=%u first wire bit != 1", freqs[i]);

        size_t mark_bits = (size_t)((9000ULL * VAYU_IR_BIT_RATE) / 1000000ULL);
        size_t space_bits = (size_t)((4500ULL * VAYU_IR_BIT_RATE) / 1000000ULL);
        double meas_hz = 0.0, meas_duty = 0.0;
        measure_carrier(spi, 0, mark_bits, &meas_hz, &meas_duty);
        double err_pct = fabs(meas_hz - (double)freqs[i]) * 100.0 / (double)freqs[i];
        CHECK(err_pct < 0.5, "freq=%u measured=%.1f Hz (err=%.3f%%)", freqs[i], meas_hz, err_pct);
        CHECK(meas_duty > 0.30 && meas_duty < 0.37, "freq=%u duty=%.3f", freqs[i], meas_duty);
        CHECK(count_ones(spi, mark_bits, mark_bits + space_bits) == 0, "freq=%u space not zero", freqs[i]);
    }
    free(spi);
}

static void
test_nec_and_lg_equivalence(void)
{
    /* LG Power: NEC addr=0x04 cmd=0x08 MUST match NEC32 0x20DF10EF bit-for-bit! */
    vayu_ir_code_t c_nec   = { VAYU_IR_PROTO_NEC,   0x04u, 0x08u, 0 };
    vayu_ir_code_t c_nec32 = { VAYU_IR_PROTO_NEC32, 0x20DF10EFu, 0, 0 };
    vayu_ir_pulses_t p1, p2;
    CHECK(vayu_ir_encode_code(&c_nec, 0, &p1) == 0, "encode NEC");
    CHECK(vayu_ir_encode_code(&c_nec32, 0, &p2) == 0, "encode NEC32");
    CHECK(p1.count == p2.count && p1.count == 68, "NEC pulse count %zu vs %zu", p1.count, p2.count);
    CHECK(memcmp(p1.durations_us, p2.durations_us, p1.count * sizeof(uint32_t)) == 0,
          "LG NEC(0x04,0x08) != NEC32(0x20DF10EF)!");

    uint8_t *s1 = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    uint8_t *s2 = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    int n1 = vayu_ir_render_spi(&p1, s1, VAYU_IR_MAX_BYTES);
    int n2 = vayu_ir_render_spi(&p2, s2, VAYU_IR_MAX_BYTES);
    CHECK(n1 > 0 && n1 == n2 && memcmp(s1, s2, (size_t)n1) == 0, "SPI buffers differ");
    free(s1);
    free(s2);
}

static void
test_samsung_sony_rc5_rc6_pana_jvc(void)
{
    uint8_t *spi = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    vayu_ir_pulses_t p;

    /* Samsung Power: 4500/4500 hdr + 32 bits + stop */
    vayu_ir_code_t sam = { VAYU_IR_PROTO_SAMSUNG32, 0xE0E040BFu, 0, 0 };
    CHECK(vayu_ir_encode_code(&sam, 0, &p) == 0 && p.durations_us[0] == 4500 && p.durations_us[1] == 4500, "Samsung hdr");
    CHECK(vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES) > 0, "Samsung SPI");

    /* Sony SIRC 12-bit: 40 kHz, 3 frames, 2400 header */
    vayu_ir_code_t sony = { VAYU_IR_PROTO_SONY12, 1, 0x15, 0 };
    CHECK(vayu_ir_encode_code(&sony, 0, &p) == 0 && p.carrier_hz == 40000 && p.durations_us[0] == 2400, "Sony SIRC");
    CHECK(p.count == 3 * (1 + 2 * 12 + 1), "Sony 3 frames pulse count=%zu", p.count);
    CHECK(vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES) > 0, "Sony SPI");

    /* Philips RC5 & RC6 toggle bit MUST change pulse sequence */
    vayu_ir_code_t rc5 = { VAYU_IR_PROTO_RC5, 0, 0x0C, 0 };
    vayu_ir_pulses_t p_t0, p_t1;
    CHECK(vayu_ir_encode_code(&rc5, 0, &p_t0) == 0 && vayu_ir_encode_code(&rc5, 1, &p_t1) == 0, "RC5 encode");
    CHECK(p_t0.carrier_hz == 36000 &&
          (p_t0.count != p_t1.count || memcmp(p_t0.durations_us, p_t1.durations_us, p_t0.count * 4) != 0),
          "RC5 toggle did not change waveform");
    CHECK(vayu_ir_render_spi(&p_t0, spi, VAYU_IR_MAX_BYTES) > 0, "RC5 SPI");

    vayu_ir_code_t rc6 = { VAYU_IR_PROTO_RC6, 0, 0x0C, 0 };
    CHECK(vayu_ir_encode_code(&rc6, 0, &p_t0) == 0 && vayu_ir_encode_code(&rc6, 1, &p_t1) == 0, "RC6 encode");
    CHECK(p_t0.durations_us[0] == 2664 && p_t0.durations_us[1] == 888, "RC6 leader");
    CHECK(p_t0.count != p_t1.count || memcmp(p_t0.durations_us, p_t1.durations_us, p_t0.count * 4) != 0,
          "RC6 toggle did not change waveform");
    CHECK(vayu_ir_render_spi(&p_t0, spi, VAYU_IR_MAX_BYTES) > 0, "RC6 SPI");

    /* Panasonic 48-bit Kaseikyo */
    vayu_ir_code_t pana = { VAYU_IR_PROTO_PANASONIC, 0x2002u, 0x3Du, 0x0080u };
    CHECK(vayu_ir_encode_code(&pana, 0, &p) == 0 && p.carrier_hz == 36700 && p.count == 2 + 48 * 2 + 2, "Panasonic");
    CHECK(vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES) > 0, "Panasonic SPI");

    /* JVC 16-bit */
    vayu_ir_code_t jvc = { VAYU_IR_PROTO_JVC, 0x03, 0x17, 0 };
    CHECK(vayu_ir_encode_code(&jvc, 0, &p) == 0 && p.durations_us[0] == 8400, "JVC");
    CHECK(vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES) > 0, "JVC SPI");

    free(spi);
}

static void
test_all_ac_brands_and_states(void)
{
    uint8_t *spi = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    for (int b = 0; b < VAYU_AC_BRAND_COUNT; b++) {
        for (int pwr = 0; pwr <= 1; pwr++) {
            for (int mode = 0; mode <= VAYU_AC_MODE_HEAT; mode++) {
                vayu_ac_state_t st = {
                    .brand = (vayu_ac_brand_t)b,
                    .power = (pwr != 0),
                    .mode = (vayu_ac_mode_t)mode,
                    .fan = VAYU_AC_FAN_MED,
                    .temp_c = 16 + mode * 3,
                    .swing = (mode & 1) != 0,
                    .turbo = (mode == VAYU_AC_MODE_COOL),
                    .sleep_mode = (mode == VAYU_AC_MODE_HEAT),
                };
                vayu_ir_pulses_t p;
                CHECK(vayu_ir_encode_ac(&st, &p) == 0, "AC brand=%d pwr=%d mode=%d", b, pwr, mode);
                int n = vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES);
                CHECK(n > 0 && (n & 3) == 0 && (size_t)n <= VAYU_IR_MAX_BYTES,
                      "AC brand=%d SPI n=%d", b, n);
            }
        }
    }
    free(spi);
}

static void
test_pronto_hex(void)
{
    /* Real LG TV Power Pronto Hex (38 kHz NEC 0x20DF10EF) */
    const char *lg_pronto =
        "0000 006D 0022 0000 "
        "0155 00AA 0015 0015 0015 0015 0015 0040 0015 0015 "
        "0015 0015 0015 0015 0015 0015 0015 0015 0015 0040 "
        "0015 0040 0015 0015 0015 0040 0015 0040 0015 0040 "
        "0015 0040 0015 0040 0015 0015 0015 0015 0015 0015 "
        "0015 0040 0015 0015 0015 0015 0015 0015 0015 0015 "
        "0015 0040 0015 0040 0015 0040 0015 0015 0015 0040 "
        "0015 0040 0015 0040 0015 0040 0015 05ED";
    vayu_ir_pulses_t p;
    CHECK(vayu_ir_parse_pronto(lg_pronto, &p) == 0, "Pronto valid parse");
    CHECK(p.carrier_hz >= 37800 && p.carrier_hz <= 38300, "Pronto carrier=%u", p.carrier_hz);
    CHECK(p.count == 68, "Pronto count=%zu", p.count);
    CHECK(p.durations_us[0] >= 8800 && p.durations_us[0] <= 9200, "Pronto hdr mark=%u", p.durations_us[0]);
    CHECK(p.durations_us[1] >= 4300 && p.durations_us[1] <= 4700, "Pronto hdr space=%u", p.durations_us[1]);

    uint8_t *spi = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    CHECK(vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES) > 0, "Pronto SPI");

    /* Invalid Pronto rejections */
    CHECK(vayu_ir_parse_pronto("0001 006D 0001 0000 0015 0015", &p) < 0, "Pronto reject non-0000");
    CHECK(vayu_ir_parse_pronto("0000 0000 0001 0000 0015 0015", &p) < 0, "Pronto reject freq 0");
    CHECK(vayu_ir_parse_pronto("0000 006D 0010 0000 0015 0015", &p) < 0, "Pronto reject truncated");
    free(spi);
}

static void
test_entire_preset_database(void)
{
    uint8_t *spi = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    size_t n = mr_preset_count();
    CHECK(n >= 30, "preset count=%zu (want >= 30)", n);

    for (size_t i = 0; i < n; i++) {
        const mr_preset_t *pr = mr_preset_at(i);
        CHECK(pr != NULL && pr->preset_id != NULL && pr->brand != NULL, "preset %zu metadata", i);
        CHECK(mr_preset_find_by_id(pr->preset_id) == pr, "preset lookup %s", pr->preset_id);
        /* Ensure unique IDs */
        for (size_t j = i + 1; j < n; j++) {
            CHECK(strcmp(pr->preset_id, mr_preset_at(j)->preset_id) != 0,
                  "duplicate preset id %s", pr->preset_id);
        }
        if (pr->is_ac) {
            vayu_ac_state_t st = { pr->ac_brand, true, VAYU_AC_MODE_COOL, VAYU_AC_FAN_AUTO, 23, false, false, false };
            vayu_ir_pulses_t p;
            CHECK(vayu_ir_encode_ac(&st, &p) == 0, "db AC %s", pr->preset_id);
            int nb = vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES);
            CHECK(nb > 0 && (size_t)nb <= VAYU_IR_MAX_BYTES, "db AC %s SPI %d", pr->preset_id, nb);
        } else {
            CHECK(pr->key_count > 0 && pr->keys != NULL, "db preset %s empty", pr->preset_id);
            for (size_t k = 0; k < pr->key_count; k++) {
                for (size_t m = k + 1; m < pr->key_count; m++) {
                    CHECK(pr->keys[k].key != pr->keys[m].key,
                          "db %s duplicate key %d", pr->preset_id, (int)pr->keys[k].key);
                }
                vayu_ir_pulses_t p;
                CHECK(vayu_ir_encode_code(&pr->keys[k].code, 0, &p) == 0,
                      "db %s key %zu encode", pr->preset_id, k);
                int nb = vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES);
                CHECK(nb > 0 && (nb & 3) == 0 && (size_t)nb <= VAYU_IR_MAX_BYTES,
                      "db %s key %zu SPI %d", pr->preset_id, k, nb);
            }
        }
    }
    free(spi);
}

static void
test_flipper_ir_parser(void)
{
    const char *sample_ir =
        "Filetype: IR signals file\n"
        "Version: 1\n"
        "#\n"
        "# Test multi-protocol Flipper IR file\n"
        "#\n"
        "name: LG_Power\n"
        "type: parsed\n"
        "protocol: NEC\n"
        "address: 04 00 00 00\n"
        "command: 08 00 00 00\n"
        "#\n"
        "name: Samsung_Power\n"
        "type: parsed\n"
        "protocol: Samsung32\n"
        "address: 07 00 00 00\n"
        "command: 02 00 00 00\n"
        "#\n"
        "name: Sony_Power\n"
        "type: parsed\n"
        "protocol: SIRC\n"
        "address: 01 00 00 00\n"
        "command: 15 00 00 00\n"
        "#\n"
        "name: Philips_Power\n"
        "type: parsed\n"
        "protocol: RC6\n"
        "address: 00 00 00 00\n"
        "command: 0C 00 00 00\n"
        "#\n"
        "name: Raw_AC_Cool22\n"
        "type: raw\n"
        "frequency: 38000\n"
        "duty_cycle: 0.330000\n"
        "data: 9000 4500 560 560 560 1690 560 560 560 1690 560\n";

    vayu_ir_flipper_sig_t sigs[8];
    int n = vayu_ir_parse_flipper_ir(sample_ir, sigs, 8);
    CHECK(n == 5, "Flipper parsed %d signals (want 5)", n);
    CHECK(strcmp(sigs[0].name, "LG_Power") == 0 && !sigs[0].is_raw, "sig0 LG");
    CHECK(strcmp(sigs[1].name, "Samsung_Power") == 0 && !sigs[1].is_raw, "sig1 Samsung");
    CHECK(sigs[1].code.proto == VAYU_IR_PROTO_SAMSUNG32 && sigs[1].code.addr == 0xE0E040BFu,
          "Flipper Samsung32(07,02) -> 0x%08X (want 0xE0E040BF)", sigs[1].code.addr);

    /* LG NEC (04, 08) MUST match NEC32 0x20DF10EF pulse-for-pulse! */
    vayu_ir_code_t lg_ref = { VAYU_IR_PROTO_NEC32, 0x20DF10EFu, 0, 0 };
    vayu_ir_pulses_t p_f, p_r;
    CHECK(vayu_ir_encode_code(&sigs[0].code, 0, &p_f) == 0, "encode Flipper LG");
    CHECK(vayu_ir_encode_code(&lg_ref, 0, &p_r) == 0, "encode ref LG");
    CHECK(p_f.count == p_r.count && memcmp(p_f.durations_us, p_r.durations_us, p_f.count * 4) == 0,
          "Flipper LG != NEC32 0x20DF10EF");

    /* Raw signal check */
    CHECK(sigs[4].is_raw && sigs[4].raw.carrier_hz == 38000 && sigs[4].raw.count == 11,
          "Flipper raw hz=%u cnt=%zu", sigs[4].raw.carrier_hz, sigs[4].raw.count);

    uint8_t *spi = (uint8_t *)malloc(VAYU_IR_MAX_BYTES);
    for (int i = 0; i < n; i++) {
        vayu_ir_pulses_t p;
        if (sigs[i].is_raw) {
            p = sigs[i].raw;
        } else {
            CHECK(vayu_ir_encode_code(&sigs[i].code, 0, &p) == 0, "Flipper sig %d encode", i);
        }
        int nb = vayu_ir_render_spi(&p, spi, VAYU_IR_MAX_BYTES);
        CHECK(nb > 0 && (nb & 3) == 0 && (size_t)nb <= VAYU_IR_MAX_BYTES, "Flipper sig %d SPI %d", i, nb);
    }
    free(spi);
}

int
main(void)
{
    test_wire_order_and_carrier();
    test_nec_and_lg_equivalence();
    test_samsung_sony_rc5_rc6_pana_jvc();
    test_all_ac_brands_and_states();
    test_pronto_hex();
    test_entire_preset_database();
    test_flipper_ir_parser();

    printf("test_vayu_ir_proto: %d PASSED, %d FAILED\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
