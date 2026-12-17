/*
 * vayu_irsend.c — CLI companion tool for Mi Пульт (/dev/vayu-ir).
 *
 * Examples:
 *   vayu_irsend status
 *   vayu_irsend burst [hz] [ms]
 *   vayu_irsend nec32 0x20DF10EF
 *   vayu_irsend samsung 0xE0E040BF
 *   vayu_irsend sony12 1 0x15
 *   vayu_irsend ac midea on cool 22 auto
 *   vayu_irsend pronto "0000 006D 0022 ..."
 *   vayu_irsend preset tv_samsung_1 power
 */
#include "vayu_ir_db.h"
#include "vayu_ir_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void
usage(const char *prog)
{
    fprintf(stderr,
        "vayu_irsend — POCO X3 Pro IR blaster transmitter (/dev/vayu-ir)\n"
        "Usage:\n"
        "  %s status\n"
        "  %s list\n"
        "  %s burst [carrier_hz=38000] [ms=250]\n"
        "  %s nec32 <hex32>\n"
        "  %s samsung <hex32>\n"
        "  %s sony12 <addr> <cmd>\n"
        "  %s rc5 <addr> <cmd> [toggle=0]\n"
        "  %s rc6 <addr> <cmd> [toggle=0]\n"
        "  %s ac <midea|gree|lg|samsung|haier|daikin> <on|off> [cool|heat|dry|fan|auto] [temp=22] [auto|low|med|high]\n"
        "  %s pronto \"<pronto hex>\"\n"
        "  %s flipper <file.ir> <list|signal_name>\n"
        "  %s preset <preset_id> <power|vol+|vol-|ch+|ch-|mute|ok|home|back|source>\n",
        prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog);
}

static int
parse_preset_key(const char *s, mr_key_t *out)
{
    if (strcmp(s, "power") == 0)  { *out = MR_KEY_POWER; return 0; }
    if (strcmp(s, "mute") == 0)   { *out = MR_KEY_MUTE; return 0; }
    if (strcmp(s, "vol+") == 0)   { *out = MR_KEY_VOL_UP; return 0; }
    if (strcmp(s, "vol-") == 0)   { *out = MR_KEY_VOL_DOWN; return 0; }
    if (strcmp(s, "ch+") == 0)    { *out = MR_KEY_CH_UP; return 0; }
    if (strcmp(s, "ch-") == 0)    { *out = MR_KEY_CH_DOWN; return 0; }
    if (strcmp(s, "up") == 0)     { *out = MR_KEY_UP; return 0; }
    if (strcmp(s, "down") == 0)   { *out = MR_KEY_DOWN; return 0; }
    if (strcmp(s, "left") == 0)   { *out = MR_KEY_LEFT; return 0; }
    if (strcmp(s, "right") == 0)  { *out = MR_KEY_RIGHT; return 0; }
    if (strcmp(s, "ok") == 0)     { *out = MR_KEY_OK; return 0; }
    if (strcmp(s, "back") == 0)   { *out = MR_KEY_BACK; return 0; }
    if (strcmp(s, "home") == 0)   { *out = MR_KEY_HOME; return 0; }
    if (strcmp(s, "menu") == 0)   { *out = MR_KEY_MENU; return 0; }
    if (strcmp(s, "source") == 0) { *out = MR_KEY_SOURCE; return 0; }
    return -1;
}

int
main(int argc, char **argv)
{
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "status") == 0) {
        bool avail = vayu_ir_hw_available();
        printf("vayu_irsend: %s is %s (presets=%zu)\n",
               VAYU_IR_DEV_PATH, avail ? "AVAILABLE" : "UNAVAILABLE", mr_preset_count());
        return avail ? 0 : 1;
    }
    if (strcmp(cmd, "list") == 0) {
        for (size_t i = 0; i < mr_preset_count(); i++) {
            const mr_preset_t *p = mr_preset_at(i);
            printf("%-16s  %-14s  %-14s  %s%s\n",
                   p->preset_id, mr_category_name_ru(p->category), p->brand, p->variant,
                   p->is_ac ? " [HVAC]" : "");
        }
        return 0;
    }

    size_t sent = 0;
    int rc = -22;
    if (strcmp(cmd, "burst") == 0) {
        uint32_t hz = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 38000u;
        uint32_t ms = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 250u;
        vayu_ir_code_t c = { VAYU_IR_PROTO_RAW_BURST, hz, ms, 0 };
        rc = vayu_ir_send_code(&c, 0, &sent);
    } else if (strcmp(cmd, "nec32") == 0 && argc >= 3) {
        vayu_ir_code_t c = { VAYU_IR_PROTO_NEC32, (uint32_t)strtoul(argv[2], NULL, 16), 0, 0 };
        rc = vayu_ir_send_code(&c, 0, &sent);
    } else if (strcmp(cmd, "samsung") == 0 && argc >= 3) {
        vayu_ir_code_t c = { VAYU_IR_PROTO_SAMSUNG32, (uint32_t)strtoul(argv[2], NULL, 16), 0, 0 };
        rc = vayu_ir_send_code(&c, 0, &sent);
    } else if (strcmp(cmd, "sony12") == 0 && argc >= 4) {
        vayu_ir_code_t c = { VAYU_IR_PROTO_SONY12, (uint32_t)strtoul(argv[2], NULL, 0),
                             (uint32_t)strtoul(argv[3], NULL, 0), 0 };
        rc = vayu_ir_send_code(&c, 0, &sent);
    } else if ((strcmp(cmd, "rc5") == 0 || strcmp(cmd, "rc6") == 0) && argc >= 4) {
        vayu_ir_code_t c = { strcmp(cmd, "rc5") == 0 ? VAYU_IR_PROTO_RC5 : VAYU_IR_PROTO_RC6,
                             (uint32_t)strtoul(argv[2], NULL, 0),
                             (uint32_t)strtoul(argv[3], NULL, 0), 0 };
        uint8_t tog = argc > 4 ? (uint8_t)(strtoul(argv[4], NULL, 0) & 1u) : 0u;
        rc = vayu_ir_send_code(&c, tog, &sent);
    } else if (strcmp(cmd, "ac") == 0 && argc >= 4) {
        vayu_ac_state_t st;
        memset(&st, 0, sizeof(st));
        if (strcmp(argv[2], "midea") == 0) st.brand = VAYU_AC_BRAND_MIDEA;
        else if (strcmp(argv[2], "gree") == 0) st.brand = VAYU_AC_BRAND_GREE;
        else if (strcmp(argv[2], "lg") == 0) st.brand = VAYU_AC_BRAND_LG;
        else if (strcmp(argv[2], "samsung") == 0) st.brand = VAYU_AC_BRAND_SAMSUNG;
        else if (strcmp(argv[2], "haier") == 0) st.brand = VAYU_AC_BRAND_HAIER;
        else if (strcmp(argv[2], "daikin") == 0) st.brand = VAYU_AC_BRAND_DAIKIN;
        else { fprintf(stderr, "unknown AC brand: %s\n", argv[2]); return 2; }
        st.power = (strcmp(argv[3], "on") == 0);
        st.mode = VAYU_AC_MODE_COOL;
        st.temp_c = 22;
        st.fan = VAYU_AC_FAN_AUTO;
        if (argc > 4) {
            if (strcmp(argv[4], "auto") == 0) st.mode = VAYU_AC_MODE_AUTO;
            else if (strcmp(argv[4], "cool") == 0) st.mode = VAYU_AC_MODE_COOL;
            else if (strcmp(argv[4], "dry") == 0) st.mode = VAYU_AC_MODE_DRY;
            else if (strcmp(argv[4], "fan") == 0) st.mode = VAYU_AC_MODE_FAN;
            else if (strcmp(argv[4], "heat") == 0) st.mode = VAYU_AC_MODE_HEAT;
        }
        if (argc > 5) st.temp_c = atoi(argv[5]);
        if (argc > 6) {
            if (strcmp(argv[6], "low") == 0) st.fan = VAYU_AC_FAN_LOW;
            else if (strcmp(argv[6], "med") == 0) st.fan = VAYU_AC_FAN_MED;
            else if (strcmp(argv[6], "high") == 0) st.fan = VAYU_AC_FAN_HIGH;
        }
        rc = vayu_ir_send_ac(&st, &sent);
    } else if (strcmp(cmd, "pronto") == 0 && argc >= 3) {
        rc = vayu_ir_send_pronto(argv[2], &sent);
    } else if (strcmp(cmd, "flipper") == 0 && argc >= 4) {
        FILE *fp = fopen(argv[2], "rb");
        if (!fp) { perror("open .ir"); return 1; }
        fseek(fp, 0, SEEK_END);
        long flen = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (flen <= 0 || flen > 4 * 1024 * 1024) { fclose(fp); fprintf(stderr, "bad .ir size\n"); return 1; }
        char *txt = (char *)malloc((size_t)flen + 1);
        if (!txt || fread(txt, 1, (size_t)flen, fp) != (size_t)flen) { fclose(fp); free(txt); return 1; }
        txt[flen] = '\0';
        fclose(fp);
        vayu_ir_flipper_sig_t *sigs = (vayu_ir_flipper_sig_t *)calloc(128, sizeof(*sigs));
        int n = vayu_ir_parse_flipper_ir(txt, sigs, 128);
        free(txt);
        if (strcmp(argv[3], "list") == 0) {
            for (int i = 0; i < n; i++) {
                printf("%2d: %-24s  %s\n", i, sigs[i].name,
                       sigs[i].is_raw ? "RAW" : vayu_ir_proto_name(sigs[i].code.proto));
            }
            free(sigs);
            return 0;
        }
        int found = -1;
        for (int i = 0; i < n; i++) {
            if (strcmp(sigs[i].name, argv[3]) == 0) { found = i; break; }
        }
        if (found < 0) {
            fprintf(stderr, "signal '%s' not found in %s (%d signals)\n", argv[3], argv[2], n);
            free(sigs);
            return 2;
        }
        rc = vayu_ir_send_flipper_sig(&sigs[found], 0, &sent);
        free(sigs);
    } else if (strcmp(cmd, "preset") == 0 && argc >= 4) {
        const mr_preset_t *p = mr_preset_find_by_id(argv[2]);
        mr_key_t k = MR_KEY_POWER;
        if (!p || parse_preset_key(argv[3], &k) != 0) {
            fprintf(stderr, "unknown preset or key\n");
            return 2;
        }
        const vayu_ir_code_t *c = mr_preset_lookup_key(p, k);
        if (!c) {
            fprintf(stderr, "key not in preset\n");
            return 2;
        }
        rc = vayu_ir_send_code(c, 0, &sent);
    } else {
        usage(argv[0]);
        return 2;
    }

    if (rc == 0) {
        printf("vayu_irsend: OK (%zu bytes written to %s)\n", sent, VAYU_IR_DEV_PATH);
        return 0;
    }
    fprintf(stderr, "vayu_irsend: FAILED (rc=%d, %s, rendered=%zu bytes)\n",
            rc, strerror(-rc), sent);
    return 1;
}
