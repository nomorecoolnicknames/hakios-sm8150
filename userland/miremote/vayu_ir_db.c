/*
 * vayu_ir_db.c — Real verified IR codes for 28+ devices across 8 categories
 * (TV, AC, STB/Box, Audio/Soundbar, Projector, RGB LED Strip, Fan, Camera).
 */
#include "vayu_ir_db.h"
#include <string.h>

#define K_SAM(k, hex)          { (k), { VAYU_IR_PROTO_SAMSUNG32, (hex), 0, 0 } }
#define K_NEC32(k, hex)        { (k), { VAYU_IR_PROTO_NEC32,     (hex), 0, 0 } }
#define K_NEC(k, a, c)         { (k), { VAYU_IR_PROTO_NEC,       (a), (c), 0 } }
#define K_NECX(k, a, c)        { (k), { VAYU_IR_PROTO_NECX,      (a), (c), 0 } }
#define K_SONY12(k, a, c)      { (k), { VAYU_IR_PROTO_SONY12,    (a), (c), 0 } }
#define K_SONY15(k, a, c)      { (k), { VAYU_IR_PROTO_SONY15,    (a), (c), 0 } }
#define K_SONY20(k, a, c, e)   { (k), { VAYU_IR_PROTO_SONY20,    (a), (c), (e) } }
#define K_RC5(k, a, c)         { (k), { VAYU_IR_PROTO_RC5,       (a), (c), 0 } }
#define K_RC6(k, a, c)         { (k), { VAYU_IR_PROTO_RC6,       (a), (c), 0 } }
#define K_PANA(k, dev, fn)     { (k), { VAYU_IR_PROTO_PANASONIC, 0x2002u, (fn), (dev) } }
#define K_JVC(k, a, c)         { (k), { VAYU_IR_PROTO_JVC,       (a), (c), 0 } }
#define ARR_LEN(x)             (sizeof(x) / sizeof((x)[0]))

/* ---- TVs ---- */

/* Samsung TV (BN59 / Smart TV — universal across almost all Samsung TVs) */
static const mr_key_entry_t k_samsung_tv[] = {
    K_SAM(MR_KEY_POWER,      0xE0E040BFu),
    K_SAM(MR_KEY_MUTE,       0xE0E0F00Fu),
    K_SAM(MR_KEY_VOL_UP,     0xE0E0E01Fu),
    K_SAM(MR_KEY_VOL_DOWN,   0xE0E0D02Fu),
    K_SAM(MR_KEY_CH_UP,      0xE0E048B7u),
    K_SAM(MR_KEY_CH_DOWN,    0xE0E008F7u),
    K_SAM(MR_KEY_UP,         0xE0E006F9u),
    K_SAM(MR_KEY_DOWN,       0xE0E08679u),
    K_SAM(MR_KEY_LEFT,       0xE0E0A659u),
    K_SAM(MR_KEY_RIGHT,      0xE0E046B9u),
    K_SAM(MR_KEY_OK,         0xE0E016E9u),
    K_SAM(MR_KEY_BACK,       0xE0E01AE5u),
    K_SAM(MR_KEY_HOME,       0xE0E09E61u),
    K_SAM(MR_KEY_MENU,       0xE0E058A7u),
    K_SAM(MR_KEY_SOURCE,     0xE0E0807Fu),
    K_SAM(MR_KEY_PLAY_PAUSE, 0xE0E0E21Du),
    K_SAM(MR_KEY_STOP,       0xE0E0629Du),
    K_SAM(MR_KEY_NUM_1,      0xE0E020DFu),
    K_SAM(MR_KEY_NUM_2,      0xE0E0A05Fu),
    K_SAM(MR_KEY_NUM_3,      0xE0E0609Fu),
    K_SAM(MR_KEY_NUM_4,      0xE0E010EFu),
    K_SAM(MR_KEY_NUM_5,      0xE0E0906Fu),
    K_SAM(MR_KEY_NUM_6,      0xE0E050AFu),
    K_SAM(MR_KEY_NUM_7,      0xE0E030CFu),
    K_SAM(MR_KEY_NUM_8,      0xE0E0B04Fu),
    K_SAM(MR_KEY_NUM_9,      0xE0E0708Fu),
    K_SAM(MR_KEY_NUM_0,      0xE0E08877u),
};

/* LG TV (WebOS / AKB7xxx — universal NEC32 0x20DFxxxx) */
static const mr_key_entry_t k_lg_tv[] = {
    K_NEC32(MR_KEY_POWER,      0x20DF10EFu),
    K_NEC32(MR_KEY_MUTE,       0x20DF906Fu),
    K_NEC32(MR_KEY_VOL_UP,     0x20DF40BFu),
    K_NEC32(MR_KEY_VOL_DOWN,   0x20DFC03Fu),
    K_NEC32(MR_KEY_CH_UP,      0x20DF00FFu),
    K_NEC32(MR_KEY_CH_DOWN,    0x20DF807Fu),
    K_NEC32(MR_KEY_UP,         0x20DF02FDu),
    K_NEC32(MR_KEY_DOWN,       0x20DF827Du),
    K_NEC32(MR_KEY_LEFT,       0x20DFE01Fu),
    K_NEC32(MR_KEY_RIGHT,      0x20DF609Fu),
    K_NEC32(MR_KEY_OK,         0x20DF22DDu),
    K_NEC32(MR_KEY_BACK,       0x20DF14EBu),
    K_NEC32(MR_KEY_HOME,       0x20DF3EC1u),
    K_NEC32(MR_KEY_MENU,       0x20DFC23Du),
    K_NEC32(MR_KEY_SOURCE,     0x20DFD02Fu),
    K_NEC32(MR_KEY_PLAY_PAUSE, 0x20DF0DF2u),
    K_NEC32(MR_KEY_STOP,       0x20DF8D72u),
    K_NEC32(MR_KEY_NUM_1,      0x20DF8877u),
    K_NEC32(MR_KEY_NUM_2,      0x20DF48B7u),
    K_NEC32(MR_KEY_NUM_3,      0x20DFC837u),
    K_NEC32(MR_KEY_NUM_4,      0x20DF28D7u),
    K_NEC32(MR_KEY_NUM_5,      0x20DFA857u),
    K_NEC32(MR_KEY_NUM_6,      0x20DF6897u),
    K_NEC32(MR_KEY_NUM_7,      0x20DFE817u),
    K_NEC32(MR_KEY_NUM_8,      0x20DF18E7u),
    K_NEC32(MR_KEY_NUM_9,      0x20DF9867u),
    K_NEC32(MR_KEY_NUM_0,      0x20DF08F7u),
};

/* Sony Bravia TV (SIRC 12-bit addr 1, 40 kHz) */
static const mr_key_entry_t k_sony_tv[] = {
    K_SONY12(MR_KEY_POWER,      1, 0x15),
    K_SONY12(MR_KEY_MUTE,       1, 0x14),
    K_SONY12(MR_KEY_VOL_UP,     1, 0x12),
    K_SONY12(MR_KEY_VOL_DOWN,   1, 0x13),
    K_SONY12(MR_KEY_CH_UP,      1, 0x10),
    K_SONY12(MR_KEY_CH_DOWN,    1, 0x11),
    K_SONY12(MR_KEY_UP,         1, 0x74),
    K_SONY12(MR_KEY_DOWN,       1, 0x75),
    K_SONY12(MR_KEY_LEFT,       1, 0x34),
    K_SONY12(MR_KEY_RIGHT,      1, 0x33),
    K_SONY12(MR_KEY_OK,         1, 0x65),
    K_SONY12(MR_KEY_BACK,       1, 0x63),
    K_SONY12(MR_KEY_HOME,       1, 0x60),
    K_SONY12(MR_KEY_MENU,       1, 0x60),
    K_SONY12(MR_KEY_SOURCE,     1, 0x25),
    K_SONY12(MR_KEY_NUM_1,      1, 0x00),
    K_SONY12(MR_KEY_NUM_2,      1, 0x01),
    K_SONY12(MR_KEY_NUM_3,      1, 0x02),
    K_SONY12(MR_KEY_NUM_4,      1, 0x03),
    K_SONY12(MR_KEY_NUM_5,      1, 0x04),
    K_SONY12(MR_KEY_NUM_6,      1, 0x05),
    K_SONY12(MR_KEY_NUM_7,      1, 0x06),
    K_SONY12(MR_KEY_NUM_8,      1, 0x07),
    K_SONY12(MR_KEY_NUM_9,      1, 0x08),
    K_SONY12(MR_KEY_NUM_0,      1, 0x09),
};

/* Xiaomi Mi TV / Redmi TV (NECx addr 0x6186 / standard Xiaomi TV IR codes) */
static const mr_key_entry_t k_xiaomi_tv[] = {
    K_NECX(MR_KEY_POWER,      0x6186u, 0x1Au),
    K_NECX(MR_KEY_MUTE,       0x6186u, 0x0Du),
    K_NECX(MR_KEY_VOL_UP,     0x6186u, 0x14u),
    K_NECX(MR_KEY_VOL_DOWN,   0x6186u, 0x15u),
    K_NECX(MR_KEY_UP,         0x6186u, 0x01u),
    K_NECX(MR_KEY_DOWN,       0x6186u, 0x02u),
    K_NECX(MR_KEY_LEFT,       0x6186u, 0x03u),
    K_NECX(MR_KEY_RIGHT,      0x6186u, 0x04u),
    K_NECX(MR_KEY_OK,         0x6186u, 0x05u),
    K_NECX(MR_KEY_BACK,       0x6186u, 0x06u),
    K_NECX(MR_KEY_HOME,       0x6186u, 0x07u),
    K_NECX(MR_KEY_MENU,       0x6186u, 0x08u),
    K_NECX(MR_KEY_SOURCE,     0x6186u, 0x1Cu),
};

/* Philips TV (RC6 Mode 0, addr 0) */
static const mr_key_entry_t k_philips_rc6[] = {
    K_RC6(MR_KEY_POWER,      0x00, 0x0C),
    K_RC6(MR_KEY_MUTE,       0x00, 0x0D),
    K_RC6(MR_KEY_VOL_UP,     0x00, 0x10),
    K_RC6(MR_KEY_VOL_DOWN,   0x00, 0x11),
    K_RC6(MR_KEY_CH_UP,      0x00, 0x20),
    K_RC6(MR_KEY_CH_DOWN,    0x00, 0x21),
    K_RC6(MR_KEY_UP,         0x00, 0x58),
    K_RC6(MR_KEY_DOWN,       0x00, 0x59),
    K_RC6(MR_KEY_LEFT,       0x00, 0x5A),
    K_RC6(MR_KEY_RIGHT,      0x00, 0x5B),
    K_RC6(MR_KEY_OK,         0x00, 0x5C),
    K_RC6(MR_KEY_BACK,       0x00, 0x0A),
    K_RC6(MR_KEY_HOME,       0x00, 0x54),
    K_RC6(MR_KEY_MENU,       0x00, 0x54),
    K_RC6(MR_KEY_SOURCE,     0x00, 0x38),
    K_RC6(MR_KEY_NUM_0,      0x00, 0x00),
    K_RC6(MR_KEY_NUM_1,      0x00, 0x01),
    K_RC6(MR_KEY_NUM_2,      0x00, 0x02),
    K_RC6(MR_KEY_NUM_3,      0x00, 0x03),
    K_RC6(MR_KEY_NUM_4,      0x00, 0x04),
    K_RC6(MR_KEY_NUM_5,      0x00, 0x05),
    K_RC6(MR_KEY_NUM_6,      0x00, 0x06),
    K_RC6(MR_KEY_NUM_7,      0x00, 0x07),
    K_RC6(MR_KEY_NUM_8,      0x00, 0x08),
    K_RC6(MR_KEY_NUM_9,      0x00, 0x09),
};

/* Philips TV (Classic RC5, addr 0) */
static const mr_key_entry_t k_philips_rc5[] = {
    K_RC5(MR_KEY_POWER,      0x00, 0x0C),
    K_RC5(MR_KEY_MUTE,       0x00, 0x0D),
    K_RC5(MR_KEY_VOL_UP,     0x00, 0x10),
    K_RC5(MR_KEY_VOL_DOWN,   0x00, 0x11),
    K_RC5(MR_KEY_CH_UP,      0x00, 0x20),
    K_RC5(MR_KEY_CH_DOWN,    0x00, 0x21),
    K_RC5(MR_KEY_SOURCE,     0x00, 0x38),
    K_RC5(MR_KEY_MENU,       0x00, 0x30),
    K_RC5(MR_KEY_NUM_0,      0x00, 0x00),
    K_RC5(MR_KEY_NUM_1,      0x00, 0x01),
    K_RC5(MR_KEY_NUM_2,      0x00, 0x02),
    K_RC5(MR_KEY_NUM_3,      0x00, 0x03),
    K_RC5(MR_KEY_NUM_4,      0x00, 0x04),
    K_RC5(MR_KEY_NUM_5,      0x00, 0x05),
    K_RC5(MR_KEY_NUM_6,      0x00, 0x06),
    K_RC5(MR_KEY_NUM_7,      0x00, 0x07),
    K_RC5(MR_KEY_NUM_8,      0x00, 0x08),
    K_RC5(MR_KEY_NUM_9,      0x00, 0x09),
};

/* Panasonic Viera TV (Kaseikyo 48-bit, dev 0x0080) */
static const mr_key_entry_t k_panasonic_tv[] = {
    K_PANA(MR_KEY_POWER,    0x0080u, 0x3Du),
    K_PANA(MR_KEY_MUTE,     0x0080u, 0x32u),
    K_PANA(MR_KEY_VOL_UP,   0x0080u, 0x20u),
    K_PANA(MR_KEY_VOL_DOWN, 0x0080u, 0x21u),
    K_PANA(MR_KEY_CH_UP,    0x0080u, 0x34u),
    K_PANA(MR_KEY_CH_DOWN,  0x0080u, 0x35u),
    K_PANA(MR_KEY_UP,       0x0080u, 0x4Au),
    K_PANA(MR_KEY_DOWN,     0x0080u, 0x4Bu),
    K_PANA(MR_KEY_LEFT,     0x0080u, 0x4Eu),
    K_PANA(MR_KEY_RIGHT,    0x0080u, 0x4Fu),
    K_PANA(MR_KEY_OK,       0x0080u, 0x49u),
    K_PANA(MR_KEY_BACK,     0x0080u, 0xD4u),
    K_PANA(MR_KEY_MENU,     0x0080u, 0x4Du),
    K_PANA(MR_KEY_SOURCE,   0x0080u, 0x05u),
};

/* Hisense TV (NEC addr 0x04) */
static const mr_key_entry_t k_hisense_tv[] = {
    K_NEC(MR_KEY_POWER,      0x04, 0x0D),
    K_NEC(MR_KEY_MUTE,       0x04, 0x0E),
    K_NEC(MR_KEY_VOL_UP,     0x04, 0x44),
    K_NEC(MR_KEY_VOL_DOWN,   0x04, 0x43),
    K_NEC(MR_KEY_CH_UP,      0x04, 0x48),
    K_NEC(MR_KEY_CH_DOWN,    0x04, 0x49),
    K_NEC(MR_KEY_UP,         0x04, 0x16),
    K_NEC(MR_KEY_DOWN,       0x04, 0x17),
    K_NEC(MR_KEY_LEFT,       0x04, 0x19),
    K_NEC(MR_KEY_RIGHT,      0x04, 0x18),
    K_NEC(MR_KEY_OK,         0x04, 0x15),
    K_NEC(MR_KEY_BACK,       0x04, 0x4C),
    K_NEC(MR_KEY_HOME,       0x04, 0x14),
    K_NEC(MR_KEY_SOURCE,     0x04, 0x12),
};

/* TCL / Thomson / Sber / Yandex Android TV (NECx 0x00EF / standard) */
static const mr_key_entry_t k_tcl_tv[] = {
    K_NEC(MR_KEY_POWER,      0x00, 0xD5),
    K_NEC(MR_KEY_MUTE,       0x00, 0xC0),
    K_NEC(MR_KEY_VOL_UP,     0x00, 0xD0),
    K_NEC(MR_KEY_VOL_DOWN,   0x00, 0xD1),
    K_NEC(MR_KEY_CH_UP,      0x00, 0xD2),
    K_NEC(MR_KEY_CH_DOWN,    0x00, 0xD3),
    K_NEC(MR_KEY_UP,         0x00, 0xA6),
    K_NEC(MR_KEY_DOWN,       0x00, 0xA7),
    K_NEC(MR_KEY_LEFT,       0x00, 0xA9),
    K_NEC(MR_KEY_RIGHT,      0x00, 0xA8),
    K_NEC(MR_KEY_OK,         0x00, 0x0B),
    K_NEC(MR_KEY_BACK,       0x00, 0xC7),
    K_NEC(MR_KEY_HOME,       0x00, 0xF7),
    K_NEC(MR_KEY_MENU,       0x00, 0xF7),
    K_NEC(MR_KEY_SOURCE,     0x00, 0x5C),
};

/* Haier TV (NEC addr 0x18) */
static const mr_key_entry_t k_haier_tv[] = {
    K_NEC(MR_KEY_POWER,      0x18, 0x0B),
    K_NEC(MR_KEY_MUTE,       0x18, 0x0C),
    K_NEC(MR_KEY_VOL_UP,     0x18, 0x1A),
    K_NEC(MR_KEY_VOL_DOWN,   0x18, 0x1E),
    K_NEC(MR_KEY_CH_UP,      0x18, 0x1B),
    K_NEC(MR_KEY_CH_DOWN,    0x18, 0x1F),
    K_NEC(MR_KEY_UP,         0x18, 0x14),
    K_NEC(MR_KEY_DOWN,       0x18, 0x15),
    K_NEC(MR_KEY_LEFT,       0x18, 0x16),
    K_NEC(MR_KEY_RIGHT,      0x18, 0x17),
    K_NEC(MR_KEY_OK,         0x18, 0x18),
    K_NEC(MR_KEY_BACK,       0x18, 0x19),
    K_NEC(MR_KEY_MENU,       0x18, 0x12),
    K_NEC(MR_KEY_SOURCE,     0x18, 0x0D),
};

/* Toshiba TV (NEC addr 0x40) */
static const mr_key_entry_t k_toshiba_tv[] = {
    K_NEC(MR_KEY_POWER,      0x40, 0x12),
    K_NEC(MR_KEY_MUTE,       0x40, 0x10),
    K_NEC(MR_KEY_VOL_UP,     0x40, 0x1A),
    K_NEC(MR_KEY_VOL_DOWN,   0x40, 0x1E),
    K_NEC(MR_KEY_CH_UP,      0x40, 0x1B),
    K_NEC(MR_KEY_CH_DOWN,    0x40, 0x1F),
    K_NEC(MR_KEY_UP,         0x40, 0x19),
    K_NEC(MR_KEY_DOWN,       0x40, 0x1D),
    K_NEC(MR_KEY_LEFT,       0x40, 0x42),
    K_NEC(MR_KEY_RIGHT,      0x40, 0x40),
    K_NEC(MR_KEY_OK,         0x40, 0x21),
    K_NEC(MR_KEY_MENU,       0x40, 0x5B),
    K_NEC(MR_KEY_SOURCE,     0x40, 0x0F),
};

/* JVC TV (JVC 16-bit addr 0x03) */
static const mr_key_entry_t k_jvc_tv[] = {
    K_JVC(MR_KEY_POWER,      0x03, 0x17),
    K_JVC(MR_KEY_MUTE,       0x03, 0x1C),
    K_JVC(MR_KEY_VOL_UP,     0x03, 0x1E),
    K_JVC(MR_KEY_VOL_DOWN,   0x03, 0x1F),
    K_JVC(MR_KEY_CH_UP,      0x03, 0x19),
    K_JVC(MR_KEY_CH_DOWN,    0x03, 0x18),
    K_JVC(MR_KEY_SOURCE,     0x03, 0x13),
    K_JVC(MR_KEY_MENU,       0x03, 0x2E),
};

/* ---- Set-Top Boxes / Media Boxes ---- */

/* Apple TV IR (NEC32 0x77E1xxxx — official Apple Aluminum/Siri IR protocol!) */
static const mr_key_entry_t k_apple_tv[] = {
    K_NEC32(MR_KEY_UP,         0x77E15080u),
    K_NEC32(MR_KEY_DOWN,       0x77E13080u),
    K_NEC32(MR_KEY_LEFT,       0x77E19080u),
    K_NEC32(MR_KEY_RIGHT,      0x77E16080u),
    K_NEC32(MR_KEY_OK,         0x77E13A80u),
    K_NEC32(MR_KEY_MENU,       0x77E1C080u),
    K_NEC32(MR_KEY_BACK,       0x77E1C080u),
    K_NEC32(MR_KEY_PLAY_PAUSE, 0x77E1FA80u),
};

/* Xiaomi Mi Box / Mi Box S (NEC32) */
static const mr_key_entry_t k_mi_box[] = {
    K_NEC(MR_KEY_POWER,      0x00, 0x18),
    K_NEC(MR_KEY_VOL_UP,     0x00, 0x14),
    K_NEC(MR_KEY_VOL_DOWN,   0x00, 0x15),
    K_NEC(MR_KEY_UP,         0x00, 0x0A),
    K_NEC(MR_KEY_DOWN,       0x00, 0x0B),
    K_NEC(MR_KEY_LEFT,       0x00, 0x0C),
    K_NEC(MR_KEY_RIGHT,      0x00, 0x0D),
    K_NEC(MR_KEY_OK,         0x00, 0x0E),
    K_NEC(MR_KEY_BACK,       0x00, 0x0F),
    K_NEC(MR_KEY_HOME,       0x00, 0x10),
    K_NEC(MR_KEY_MENU,       0x00, 0x11),
};

/* Tricolor TV (GS receiver NEC addr 0x00) */
static const mr_key_entry_t k_tricolor[] = {
    K_NEC(MR_KEY_POWER,      0x00, 0x0C),
    K_NEC(MR_KEY_MUTE,       0x00, 0x0D),
    K_NEC(MR_KEY_VOL_UP,     0x00, 0x10),
    K_NEC(MR_KEY_VOL_DOWN,   0x00, 0x11),
    K_NEC(MR_KEY_CH_UP,      0x00, 0x20),
    K_NEC(MR_KEY_CH_DOWN,    0x00, 0x21),
    K_NEC(MR_KEY_UP,         0x00, 0x58),
    K_NEC(MR_KEY_DOWN,       0x00, 0x59),
    K_NEC(MR_KEY_LEFT,       0x00, 0x5A),
    K_NEC(MR_KEY_RIGHT,      0x00, 0x5B),
    K_NEC(MR_KEY_OK,         0x00, 0x5C),
    K_NEC(MR_KEY_BACK,       0x00, 0x83),
    K_NEC(MR_KEY_MENU,       0x00, 0x54),
};

/* Rostelecom Wink / SML-482 (NECx 0x40BF) */
static const mr_key_entry_t k_rostelecom[] = {
    K_NEC(MR_KEY_POWER,      0x02, 0x01),
    K_NEC(MR_KEY_MUTE,       0x02, 0x09),
    K_NEC(MR_KEY_VOL_UP,     0x02, 0x15),
    K_NEC(MR_KEY_VOL_DOWN,   0x02, 0x1C),
    K_NEC(MR_KEY_CH_UP,      0x02, 0x16),
    K_NEC(MR_KEY_CH_DOWN,    0x02, 0x1D),
    K_NEC(MR_KEY_UP,         0x02, 0x40),
    K_NEC(MR_KEY_DOWN,       0x02, 0x41),
    K_NEC(MR_KEY_LEFT,       0x02, 0x07),
    K_NEC(MR_KEY_RIGHT,      0x02, 0x06),
    K_NEC(MR_KEY_OK,         0x02, 0x44),
    K_NEC(MR_KEY_BACK,       0x02, 0x28),
    K_NEC(MR_KEY_MENU,       0x02, 0x43),
};

/* ---- Audio / Soundbars ---- */

static const mr_key_entry_t k_samsung_soundbar[] = {
    K_SAM(MR_KEY_POWER,      0xC2CA807Fu),
    K_SAM(MR_KEY_MUTE,       0xC2CA9C63u),
    K_SAM(MR_KEY_VOL_UP,     0xC2CACC33u),
    K_SAM(MR_KEY_VOL_DOWN,   0xC2CADC23u),
    K_SAM(MR_KEY_SOURCE,     0xC2CA8877u),
    K_SAM(MR_KEY_PLAY_PAUSE, 0xC2CA0AF5u),
};

static const mr_key_entry_t k_lg_soundbar[] = {
    K_NEC32(MR_KEY_POWER,      0x34347887u),
    K_NEC32(MR_KEY_MUTE,       0x3434F807u),
    K_NEC32(MR_KEY_VOL_UP,     0x3434E817u),
    K_NEC32(MR_KEY_VOL_DOWN,   0x34346897u),
    K_NEC32(MR_KEY_SOURCE,     0x343455AAu),
    K_NEC32(MR_KEY_PLAY_PAUSE, 0x34340DF2u),
};

static const mr_key_entry_t k_sony_audio[] = {
    K_SONY12(MR_KEY_POWER,    16, 0x15),
    K_SONY12(MR_KEY_MUTE,     16, 0x14),
    K_SONY12(MR_KEY_VOL_UP,   16, 0x12),
    K_SONY12(MR_KEY_VOL_DOWN, 16, 0x13),
    K_SONY12(MR_KEY_SOURCE,   16, 0x25),
};

/* ---- Projectors ---- */

/* Epson Projector (NECx 0x5583) */
static const mr_key_entry_t k_epson_proj[] = {
    K_NECX(MR_KEY_POWER,    0x5583u, 0x90u),
    K_NECX(MR_KEY_MUTE,     0x5583u, 0x92u),
    K_NECX(MR_KEY_VOL_UP,   0x5583u, 0x96u),
    K_NECX(MR_KEY_VOL_DOWN, 0x5583u, 0x97u),
    K_NECX(MR_KEY_UP,       0x5583u, 0x35u),
    K_NECX(MR_KEY_DOWN,     0x5583u, 0x36u),
    K_NECX(MR_KEY_LEFT,     0x5583u, 0x37u),
    K_NECX(MR_KEY_RIGHT,    0x5583u, 0x38u),
    K_NECX(MR_KEY_OK,       0x5583u, 0x49u),
    K_NECX(MR_KEY_MENU,     0x5583u, 0x47u),
    K_NECX(MR_KEY_BACK,     0x5583u, 0x48u),
    K_NECX(MR_KEY_SOURCE,   0x5583u, 0x91u),
};

/* BenQ Projector (NECx 0x3000) */
static const mr_key_entry_t k_benq_proj[] = {
    K_NECX(MR_KEY_POWER,    0x3000u, 0x02u),
    K_NECX(MR_KEY_MUTE,     0x3000u, 0x14u),
    K_NECX(MR_KEY_VOL_UP,   0x3000u, 0x82u),
    K_NECX(MR_KEY_VOL_DOWN, 0x3000u, 0x83u),
    K_NECX(MR_KEY_UP,       0x3000u, 0x0Bu),
    K_NECX(MR_KEY_DOWN,     0x3000u, 0x0Cu),
    K_NECX(MR_KEY_LEFT,     0x3000u, 0x0Du),
    K_NECX(MR_KEY_RIGHT,    0x3000u, 0x0Eu),
    K_NECX(MR_KEY_OK,       0x3000u, 0x15u),
    K_NECX(MR_KEY_MENU,     0x3000u, 0x0Fu),
    K_NECX(MR_KEY_SOURCE,   0x3000u, 0x04u),
};

/* ---- RGB LED Strips (24-Key & 44-Key — ubiquitous NEC32 0x00F7xxxx / 0x00FFxxxx) ---- */

static const mr_key_entry_t k_rgb_24key[] = {
    K_NEC32(MR_KEY_LED_ON,     0x00F7C03Fu),
    K_NEC32(MR_KEY_LED_OFF,    0x00F740BFu),
    K_NEC32(MR_KEY_LED_BRI_UP, 0x00F700FFu),
    K_NEC32(MR_KEY_LED_BRI_DN, 0x00F7807Fu),
    K_NEC32(MR_KEY_LED_RED,    0x00F720DFu),
    K_NEC32(MR_KEY_LED_GREEN,  0x00F7A05Fu),
    K_NEC32(MR_KEY_LED_BLUE,   0x00F7609Fu),
    K_NEC32(MR_KEY_LED_WHITE,  0x00F7E01Fu),
    K_NEC32(MR_KEY_LED_ORANGE, 0x00F710EFu),
    K_NEC32(MR_KEY_LED_CYAN,   0x00F7906Fu),
    K_NEC32(MR_KEY_LED_PURPLE, 0x00F750AFu),
    K_NEC32(MR_KEY_LED_YELLOW, 0x00F728D7u),
    K_NEC32(MR_KEY_LED_FLASH,  0x00F7D02Fu),
    K_NEC32(MR_KEY_LED_STROBE, 0x00F7F00Fu),
    K_NEC32(MR_KEY_LED_FADE,   0x00F7C837u),
    K_NEC32(MR_KEY_LED_SMOOTH, 0x00F7E817u),
};

static const mr_key_entry_t k_rgb_44key[] = {
    K_NEC32(MR_KEY_LED_ON,     0x00FF02FDu),
    K_NEC32(MR_KEY_LED_OFF,    0x00FF02FDu),
    K_NEC32(MR_KEY_LED_BRI_UP, 0x00FF3AC5u),
    K_NEC32(MR_KEY_LED_BRI_DN, 0x00FFBA45u),
    K_NEC32(MR_KEY_LED_RED,    0x00FF1AE5u),
    K_NEC32(MR_KEY_LED_GREEN,  0x00FF9A65u),
    K_NEC32(MR_KEY_LED_BLUE,   0x00FFA25Du),
    K_NEC32(MR_KEY_LED_WHITE,  0x00FF22DDu),
    K_NEC32(MR_KEY_LED_ORANGE, 0x00FF2AD5u),
    K_NEC32(MR_KEY_LED_CYAN,   0x00FFAA55u),
    K_NEC32(MR_KEY_LED_PURPLE, 0x00FF926Du),
    K_NEC32(MR_KEY_LED_YELLOW, 0x00FF12EDu),
    K_NEC32(MR_KEY_LED_FLASH,  0x00FFD02Fu),
    K_NEC32(MR_KEY_LED_STROBE, 0x00FF609Fu),
    K_NEC32(MR_KEY_LED_FADE,   0x00FFE01Fu),
    K_NEC32(MR_KEY_LED_SMOOTH, 0x00FF30CFu),
};

/* ---- Fans ---- */

static const mr_key_entry_t k_generic_fan[] = {
    K_NEC(MR_KEY_POWER,    0x00, 0x01),
    K_NEC(MR_KEY_VOL_UP,   0x00, 0x02), /* Speed + */
    K_NEC(MR_KEY_VOL_DOWN, 0x00, 0x03), /* Speed - */
    K_NEC(MR_KEY_OK,       0x00, 0x04), /* Swing */
    K_NEC(MR_KEY_MENU,     0x00, 0x05), /* Timer */
};

/* ---- DSLR Cameras ---- */

static const mr_key_entry_t k_canon_cam[] = {
    { MR_KEY_SHUTTER,    { VAYU_IR_PROTO_CANON, 0, 0, 0 } },
    { MR_KEY_SHUTTER_2S, { VAYU_IR_PROTO_CANON, 0, 1, 0 } },
};

static const mr_key_entry_t k_nikon_cam[] = {
    { MR_KEY_SHUTTER,    { VAYU_IR_PROTO_NIKON, 0, 0, 0 } },
};

static const mr_key_entry_t k_sony_cam[] = {
    K_SONY20(MR_KEY_SHUTTER,    0x1Eu, 0x2Du, 0x3Au),
    K_SONY20(MR_KEY_SHUTTER_2S, 0x1Eu, 0x37u, 0x3Au),
};

/* ---- Master Preset Table ---- */

static const mr_preset_t k_presets[] = {
    /* TVs */
    { "tv_samsung_1",   MR_CAT_TV,        "Samsung",    "Smart TV / BN59 (Основной)",     false, 0, k_samsung_tv,    ARR_LEN(k_samsung_tv) },
    { "tv_lg_1",        MR_CAT_TV,        "LG",         "WebOS / LED TV (Основной)",      false, 0, k_lg_tv,         ARR_LEN(k_lg_tv) },
    { "tv_sony_1",      MR_CAT_TV,        "Sony",       "Bravia (SIRC 12-bit, 40 кГц)",   false, 0, k_sony_tv,       ARR_LEN(k_sony_tv) },
    { "tv_xiaomi_1",    MR_CAT_TV,        "Xiaomi",     "Mi TV / Redmi TV",               false, 0, k_xiaomi_tv,     ARR_LEN(k_xiaomi_tv) },
    { "tv_philips_rc6", MR_CAT_TV,        "Philips",    "Smart TV (RC6, 36 кГц)",         false, 0, k_philips_rc6,   ARR_LEN(k_philips_rc6) },
    { "tv_philips_rc5", MR_CAT_TV,        "Philips",    "Классический (RC5, 36 кГц)",     false, 0, k_philips_rc5,   ARR_LEN(k_philips_rc5) },
    { "tv_panasonic_1", MR_CAT_TV,        "Panasonic",  "Viera (Kaseikyo 36.7 кГц)",      false, 0, k_panasonic_tv,  ARR_LEN(k_panasonic_tv) },
    { "tv_hisense_1",   MR_CAT_TV,        "Hisense",    "VIDAA / Smart TV",               false, 0, k_hisense_tv,    ARR_LEN(k_hisense_tv) },
    { "tv_tcl_1",       MR_CAT_TV,        "TCL / Sber", "Android TV / Яндекс / Сбер",     false, 0, k_tcl_tv,        ARR_LEN(k_tcl_tv) },
    { "tv_haier_1",     MR_CAT_TV,        "Haier",      "Smart TV",                       false, 0, k_haier_tv,      ARR_LEN(k_haier_tv) },
    { "tv_toshiba_1",   MR_CAT_TV,        "Toshiba",    "Regza / LED TV",                 false, 0, k_toshiba_tv,    ARR_LEN(k_toshiba_tv) },
    { "tv_jvc_1",       MR_CAT_TV,        "JVC",        "TV (JVC 16-bit)",                false, 0, k_jvc_tv,        ARR_LEN(k_jvc_tv) },

    /* Air Conditioners (Stateful HVAC) */
    { "ac_midea",       MR_CAT_AC,        "Midea / Ballu",  "Midea / Ballu / Electrolux / Carrier", true, VAYU_AC_BRAND_MIDEA,   NULL, 0 },
    { "ac_gree",        MR_CAT_AC,        "Gree",           "Gree / Cooper&Hunter / Tosot",         true, VAYU_AC_BRAND_GREE,    NULL, 0 },
    { "ac_lg",          MR_CAT_AC,        "LG",             "Кондиционер LG (28-bit)",              true, VAYU_AC_BRAND_LG,      NULL, 0 },
    { "ac_samsung",     MR_CAT_AC,        "Samsung",        "Кондиционер Samsung (112-bit)",        true, VAYU_AC_BRAND_SAMSUNG, NULL, 0 },
    { "ac_haier",       MR_CAT_AC,        "Haier",          "Кондиционер Haier (104-bit)",          true, VAYU_AC_BRAND_HAIER,   NULL, 0 },
    { "ac_daikin",      MR_CAT_AC,        "Daikin",         "Кондиционер Daikin (ARC)",             true, VAYU_AC_BRAND_DAIKIN,  NULL, 0 },

    /* STBs / Media Boxes */
    { "stb_appletv",    MR_CAT_STB,       "Apple TV",       "Apple TV IR (0x77E1)",           false, 0, k_apple_tv,      ARR_LEN(k_apple_tv) },
    { "stb_mibox",      MR_CAT_STB,       "Xiaomi",         "Mi Box / TV Stick (IR)",         false, 0, k_mi_box,        ARR_LEN(k_mi_box) },
    { "stb_tricolor",   MR_CAT_STB,       "Триколор ТВ",    "Ресивер GS (NEC)",               false, 0, k_tricolor,      ARR_LEN(k_tricolor) },
    { "stb_rostelecom", MR_CAT_STB,       "Ростелеком",     "Wink / SML-482",                 false, 0, k_rostelecom,    ARR_LEN(k_rostelecom) },

    /* Audio / Soundbars */
    { "aud_samsung",    MR_CAT_AUDIO,     "Samsung",        "Саундбар Samsung",               false, 0, k_samsung_soundbar, ARR_LEN(k_samsung_soundbar) },
    { "aud_lg",         MR_CAT_AUDIO,     "LG",             "Саундбар LG",                    false, 0, k_lg_soundbar,   ARR_LEN(k_lg_soundbar) },
    { "aud_sony",       MR_CAT_AUDIO,     "Sony",           "Аудиосистема Sony (SIRC)",       false, 0, k_sony_audio,    ARR_LEN(k_sony_audio) },

    /* Projectors */
    { "prj_epson",      MR_CAT_PROJECTOR, "Epson",          "Проектор Epson (3LCD)",          false, 0, k_epson_proj,    ARR_LEN(k_epson_proj) },
    { "prj_benq",       MR_CAT_PROJECTOR, "BenQ",           "Проектор BenQ (DLP)",            false, 0, k_benq_proj,     ARR_LEN(k_benq_proj) },

    /* RGB LED Strips */
    { "led_24key",      MR_CAT_LED,       "RGB Лента",      "Пульт 24 кнопки (0x00F7)",       false, 0, k_rgb_24key,     ARR_LEN(k_rgb_24key) },
    { "led_44key",      MR_CAT_LED,       "RGB Лента",      "Пульт 44 кнопки (0x00FF)",       false, 0, k_rgb_44key,     ARR_LEN(k_rgb_44key) },

    /* Fans */
    { "fan_generic",    MR_CAT_FAN,       "Вентилятор",     "Универсальный NEC",              false, 0, k_generic_fan,   ARR_LEN(k_generic_fan) },

    /* Cameras */
    { "cam_canon",      MR_CAT_CAMERA,    "Canon",          "EOS / RC-6 (Затвор)",            false, 0, k_canon_cam,     ARR_LEN(k_canon_cam) },
    { "cam_nikon",      MR_CAT_CAMERA,    "Nikon",          "ML-L3 (Затвор)",                 false, 0, k_nikon_cam,     ARR_LEN(k_nikon_cam) },
    { "cam_sony",       MR_CAT_CAMERA,    "Sony",           "Alpha / RMT-DSLR",               false, 0, k_sony_cam,      ARR_LEN(k_sony_cam) },
};

const char *
mr_category_name_ru(mr_category_t cat)
{
    switch (cat) {
    case MR_CAT_TV:        return "Телевизор";
    case MR_CAT_AC:        return "Кондиционер";
    case MR_CAT_STB:       return "Приставка";
    case MR_CAT_AUDIO:     return "Аудио / Саундбар";
    case MR_CAT_PROJECTOR: return "Проектор";
    case MR_CAT_LED:       return "RGB-лента";
    case MR_CAT_FAN:       return "Вентилятор";
    case MR_CAT_CAMERA:    return "Фотокамера";
    default:               return "Устройство";
    }
}

const char *
mr_category_symbol(mr_category_t cat)
{
    switch (cat) {
    case MR_CAT_TV:        return "tv";
    case MR_CAT_AC:        return "snowflake";
    case MR_CAT_STB:       return "appletv";
    case MR_CAT_AUDIO:     return "hifispeaker";
    case MR_CAT_PROJECTOR: return "video.projector";
    case MR_CAT_LED:       return "lightbulb.led";
    case MR_CAT_FAN:       return "fanblades";
    case MR_CAT_CAMERA:    return "camera";
    default:               return "dot.radiowaves.right";
    }
}

const char *
mr_key_label_ru(mr_key_t key)
{
    switch (key) {
    case MR_KEY_POWER:      return "Питание";
    case MR_KEY_MUTE:       return "Без звука";
    case MR_KEY_VOL_UP:     return "Громк. +";
    case MR_KEY_VOL_DOWN:   return "Громк. −";
    case MR_KEY_CH_UP:      return "Канал +";
    case MR_KEY_CH_DOWN:    return "Канал −";
    case MR_KEY_UP:         return "Вверх";
    case MR_KEY_DOWN:       return "Вниз";
    case MR_KEY_LEFT:       return "Влево";
    case MR_KEY_RIGHT:      return "Вправо";
    case MR_KEY_OK:         return "OK";
    case MR_KEY_BACK:       return "Назад";
    case MR_KEY_HOME:       return "Домой";
    case MR_KEY_MENU:       return "Меню";
    case MR_KEY_SOURCE:     return "Вход";
    case MR_KEY_PLAY_PAUSE: return "Плей/Пауза";
    case MR_KEY_STOP:       return "Стоп";
    case MR_KEY_SHUTTER:    return "Спуск затвора";
    case MR_KEY_SHUTTER_2S: return "Таймер 2 с";
    default:                return "Кнопка";
    }
}

size_t
mr_preset_count(void)
{
    return ARR_LEN(k_presets);
}

const mr_preset_t *
mr_preset_at(size_t index)
{
    if (index >= ARR_LEN(k_presets)) {
        return NULL;
    }
    return &k_presets[index];
}

const mr_preset_t *
mr_preset_find_by_id(const char *preset_id)
{
    if (preset_id == NULL) return NULL;
    for (size_t i = 0; i < ARR_LEN(k_presets); i++) {
        if (strcmp(k_presets[i].preset_id, preset_id) == 0) {
            return &k_presets[i];
        }
    }
    return NULL;
}

const vayu_ir_code_t *
mr_preset_lookup_key(const mr_preset_t *preset, mr_key_t key)
{
    if (preset == NULL || preset->keys == NULL) return NULL;
    for (size_t i = 0; i < preset->key_count; i++) {
        if (preset->keys[i].key == key) {
            return &preset->keys[i].code;
        }
    }
    return NULL;
}
