/*
 * vayu_ir_db.h — Built-in offline IR remote preset database for Mi Пульт (MiRemote.app).
 */
#ifndef VAYU_IR_DB_H
#define VAYU_IR_DB_H

#include "vayu_ir_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MR_CAT_TV = 0,
    MR_CAT_AC,
    MR_CAT_STB,
    MR_CAT_AUDIO,
    MR_CAT_PROJECTOR,
    MR_CAT_LED,
    MR_CAT_FAN,
    MR_CAT_CAMERA,
    MR_CAT_COUNT
} mr_category_t;

typedef enum {
    MR_KEY_POWER = 0,
    MR_KEY_MUTE,
    MR_KEY_VOL_UP,
    MR_KEY_VOL_DOWN,
    MR_KEY_CH_UP,
    MR_KEY_CH_DOWN,
    MR_KEY_UP,
    MR_KEY_DOWN,
    MR_KEY_LEFT,
    MR_KEY_RIGHT,
    MR_KEY_OK,
    MR_KEY_BACK,
    MR_KEY_HOME,
    MR_KEY_MENU,
    MR_KEY_SOURCE,
    MR_KEY_PLAY_PAUSE,
    MR_KEY_STOP,
    MR_KEY_NUM_0,
    MR_KEY_NUM_1,
    MR_KEY_NUM_2,
    MR_KEY_NUM_3,
    MR_KEY_NUM_4,
    MR_KEY_NUM_5,
    MR_KEY_NUM_6,
    MR_KEY_NUM_7,
    MR_KEY_NUM_8,
    MR_KEY_NUM_9,
    /* Extra keys for LED / Fan / Camera */
    MR_KEY_LED_ON,
    MR_KEY_LED_OFF,
    MR_KEY_LED_BRI_UP,
    MR_KEY_LED_BRI_DN,
    MR_KEY_LED_RED,
    MR_KEY_LED_GREEN,
    MR_KEY_LED_BLUE,
    MR_KEY_LED_WHITE,
    MR_KEY_LED_ORANGE,
    MR_KEY_LED_CYAN,
    MR_KEY_LED_PURPLE,
    MR_KEY_LED_YELLOW,
    MR_KEY_LED_FLASH,
    MR_KEY_LED_STROBE,
    MR_KEY_LED_FADE,
    MR_KEY_LED_SMOOTH,
    MR_KEY_SHUTTER,
    MR_KEY_SHUTTER_2S,
    MR_KEY_COUNT
} mr_key_t;

typedef struct {
    mr_key_t        key;
    vayu_ir_code_t  code;
} mr_key_entry_t;

typedef struct {
    const char           *preset_id;    /* Stable ID for NSUserDefaults persistence */
    mr_category_t         category;
    const char           *brand;        /* e.g. "Samsung", "LG", "Xiaomi" */
    const char           *variant;      /* e.g. "TV (Основной)", "Mi TV / Mi Box" */
    bool                  is_ac;
    vayu_ac_brand_t       ac_brand;
    const mr_key_entry_t *keys;
    size_t                key_count;
} mr_preset_t;

const char *mr_category_name_ru(mr_category_t cat);
const char *mr_category_symbol(mr_category_t cat);
const char *mr_key_label_ru(mr_key_t key);

size_t mr_preset_count(void);
const mr_preset_t *mr_preset_at(size_t index);
const mr_preset_t *mr_preset_find_by_id(const char *preset_id);
const vayu_ir_code_t *mr_preset_lookup_key(const mr_preset_t *preset, mr_key_t key);

#ifdef __cplusplus
}
#endif

#endif /* VAYU_IR_DB_H */
