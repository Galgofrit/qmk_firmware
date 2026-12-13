#pragma once

// A failed OLED transfer blocks key scanning until it times out; the default
// 100 ms was long enough to drop key presses. The longest OLED transfer at the
// board's 400 kHz is ~3 ms.
#define OLED_I2C_TIMEOUT 20

// Encoder: slot Custom 0 is the MIDI mode (see keymap.c). Shown as "MID",
// enabled alongside the stock modes, and the default after an EEPROM reset.
#define ENC_DEFAULT_ENABLED_MODES 0x3F // VOL MED SCR BRT BKL MID
#define ENC_DEFAULT_MODE ENC_MODE_CUSTOM0
#define ENC_MODE_CUSTOM0_LABEL "MID"

// Extra screen mode (Fn + encoder press cycles Default > Clock > Bongo > Off).
#define SATISFACTION_OLED_KEYMAP_MODE
