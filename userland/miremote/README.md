# MiRemote (`com.hakios.miremote`) & `vayu_irsend`

Native iOS UIKit IR Blaster remote control app («Mi Пульт» v2.8.0) and CLI utility for Xiaomi POCO X3 Pro (`vayu`, Qualcomm SM8150) running bare-metal Apple XNU (iOS 16.5 and iOS 27).

## Hardware Path

- **SoC hardware:** SM8150 QUP0 SE1 SPI TX (`GPIO 114..117`, `qup1` SOUTH, 19.2 MHz TCXO root clock, 1.92 MHz SPI wire clock) driving the onboard infrared LED.
- **Bootloader (`xnuloader 2.9`):** `vayu_ir_clk=1 vayu_ir_pins=1` configures QUP0 SE1 clocks and pins.
- **XNU driver (`vayu_ir.c`):** `vayu_ir=1` (iOS 16.5) / `vayu_ir27=1` (iOS 27) exposes `/dev/vayu-ir` (`0666`). Raw 32-bit MSB-first SPI FIFO words are synthesized directly in userspace and written in a single `write(2)` call.

## Features

1. **Universal C11 IR Waveform Engine (`vayu_ir_proto.{h,c}`):**
   - Exact Bresenham phase-accumulator carrier modulation (`32.8 / 36 / 36.7 / 38 / 40 / 56 kHz`, 33.3% duty cycle, `<0.5%` carrier frequency error, zero cumulative phase drift) into SM8150 1.92 MHz SPI FIFO words (capped at `150 KB` / `600 ms` safety limit).
   - **Supported protocols:** NEC, NEC-Extended, NEC42, NEC32, Samsung32, Sony SIRC 12/15/20-bit (40 kHz 3× frames), Philips RC5 / RC5X / RC6 (auto toggle bit), Panasonic Kaseikyo 48-bit (XOR), JVC 16-bit, Canon RC-6, Nikon ML-L3, Pronto Hex (`0000 ...`), raw microsecond mark/space arrays, raw 38 kHz camera LED test burst, and **6 stateful HVAC AC encoders** with checksums (Midea/Ballu/Electrolux, Gree YB1F2, LG 28-bit, Samsung 112-bit, Haier 104-bit, Daikin ARC).
   - **Flipper Zero `.ir` parser (`vayu_ir_parse_flipper_ir`):** supports both `type: parsed` (including exact LSB→MSB bit reversal for `Samsung32`) and `type: raw` signals.
2. **Offline Built-In Database (`vayu_ir_db.{h,c}`):**
   - 33 curated presets across 8 categories (TV, AC, STB, Audio/Soundbar, Projectors, RGB LED strips, Fans, DSLR Cameras).
3. **Online Catalog — 9,001+ Real Remotes (`MiRemoteOnlineCustom.{h,m}`):**
   - Single-request cached GitHub tree index of [`Lucaslhm/Flipper-IRDB`](https://github.com/Lucaslhm/Flipper-IRDB) (`TVs`, `ACs`, `Audio`, `Projectors`, `Fans`, `LEDs`, etc.), live search, category filter, arbitrary HTTP/HTTPS `.ir` URL download, instant live IR preview, and 1-tap offline save.
4. **Custom Remotes Builder (`MiRemoteOnlineCustom.{h,m}`):**
   - Create custom remotes, add/test/delete custom buttons (`NEC32`, `Samsung32`, `NEC`, `NEC-Ext`, `Sony SIRC-12`, `RC5`, `RC6`, `Pronto Hex`, `Raw µs`), and import/export Flipper Zero `.ir` text via `UIPasteboard`.

## Host Unit Tests

```sh
clang -std=c11 -O2 -Wall -Wextra -Werror \
  vayu_ir_proto.c vayu_ir_db.c test_vayu_ir_proto.c -lm -o test_vayu_ir_proto
./test_vayu_ir_proto
```

All `4180/4180` protocol, carrier demodulator, AC checksum, Flipper `.ir` parser, and preset integrity checks pass with zero warnings.

## Building for iOS (Xcode SDK)

```sh
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
CC=$(xcrun --sdk iphoneos -f clang)

# iOS 16.5 (arm64)
"$CC" -target arm64-apple-ios16.0 -O2 -Wall -Wextra -Werror -isysroot "$SDK" \
  -fobjc-arc -fmodules -framework UIKit -framework Foundation -framework CoreGraphics \
  -framework QuartzCore -framework AudioToolbox -lm \
  vayu_ir_proto.c vayu_ir_db.c MiRemoteApp.m MiRemoteOnlineCustom.m \
  -o MiRemote.i16.app/MiRemote

# iOS 27 (arm64e.v1)
"$CC" -target arm64e-apple-ios16.0 -Wl,-not_for_dyld_shared_cache -O2 -Wall -Wextra -Werror \
  -isysroot "$SDK" -fobjc-arc -fmodules -framework UIKit -framework Foundation \
  -framework CoreGraphics -framework QuartzCore -framework AudioToolbox -lm \
  vayu_ir_proto.c vayu_ir_db.c MiRemoteApp.m MiRemoteOnlineCustom.m \
  -o MiRemote.i27.app/MiRemote

# CLI (vayu_irsend)
"$CC" -target arm64-apple-ios16.0 -std=c11 -O2 -Wall -Wextra -Werror -isysroot "$SDK" \
  vayu_ir_proto.c vayu_ir_db.c vayu_irsend.c -lm -o vayu_irsend
```

Sign with 4K-paged ad-hoc signature + `entitlements.plist` (`ldid -Sentitlements.plist -Cadhoc -Icom.hakios.miremote`).

## CLI Usage (`vayu_irsend`)

```sh
vayu_irsend status
vayu_irsend burst 38000 300
vayu_irsend nec32 0x20DF10EF
vayu_irsend samsung 0xE0E040BF
vayu_irsend ac midea on cool 22 auto
vayu_irsend flipper /path/to/remote.ir list
vayu_irsend flipper /path/to/remote.ir Power
```
