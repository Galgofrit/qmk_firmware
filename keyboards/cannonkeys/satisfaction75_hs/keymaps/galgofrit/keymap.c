#include QMK_KEYBOARD_H
#include "satisfaction_core.h"
#include "bongocat.h"

extern MidiDevice midi_device;

// Focusrite Control 2 MIDI map (Outputs tab):
// https://support.focusrite.com/hc/en-gb/articles/38789425032594
//   CC 61  Mix bus level (Mix A)  (0-127)  <- encoder (8i6 3rd gen has no software monitor level)
//   CC 75  Level, Monitors        (0-127)
//   CC 76  Level, Headphones 1    (0-127)
//   CC 78  Mute, Monitors         (0 off / 127 on)
//   CC 81  Dim, Monitors          (0 off / 127 on)
// Sent on midi_config.channel (default: channel 1). In FC2 set
// Preferences > Application > MIDI Control to this keyboard.

#define MIDI_CC_OFF 0
#define MIDI_CC_ON  127

#define FC2_CC_MIX_BUS_LEVEL 61
#define MIDI_HOP_SIZE 3

int MIDI_POSITION = 0;

// --- OLED fixes ---------------------------------------------------------------
// On this board's APM32 (STM32 clone), I2C transfers whose data is read by DMA
// straight from flash can time out (seen behind a powered hub; confirmed with
// on-device probes: same bytes from flash -> timeout, from RAM -> ok). QMK's
// OLED driver sends all its init/on/off command sequences from flash, so the
// screen never started. Fix: stage those commands in RAM before sending.
bool oled_send_cmd_P(const uint8_t *data, uint16_t size) {
    uint8_t buf[32];
    if (size > sizeof(buf)) {
        uprintf("oled: command too long for RAM staging (%u)\n", size);
        return false;
    }
    memcpy(buf, data, size);
    return oled_send_cmd(buf, size);
}

// Recovery for a screen that drops out later (e.g. a power glitch): re-run the
// full init whenever the screen wakes from sleep (it is dark then anyway).
// Never retry in a tight loop: a failed transfer blocks key scanning for up to
// OLED_I2C_TIMEOUT. Attempts are logged; watch with `qmk console`.

extern bool oled_initialized; // drivers/oled/oled_driver.c

#define OLED_UNINIT_RETRY_MS 10000

static bool oled_should_be_off(void) {
    return oled_mode == OLED_OFF && !clock_set_mode;
}

static void oled_reinit(const char *why) {
    if (oled_should_be_off()) return;
    bool ok = oled_init(OLED_ROTATION_0);
    uprintf("oled: reinit (%s) at %lums: %s\n", why, (unsigned long)timer_read32(), ok ? "ok" : "FAILED");
    if (ok) {
        oled_request_wakeup();
    }
}

// Runs inside oled_task() (only once the OLED has initialised at least once),
// right before the core's sleep/wake handling.
// --- Level bar ----------------------------------------------------------------
// Shown over whatever screen is active, for LEVEL_BAR_MS after a change:
//   MID mode: the level the keyboard sends to Focusrite Control 2. FC2 sends
//             nothing back, so after a replug it starts from 0 (see FC2's
//             "Enable pickup").
//   VOL mode: the macOS output volume, reported by the Mac encoder-sync
//             program (raw HID 0x0B 'L' 'V' 'L' <percent> <muted>).

#define LEVEL_BAR_MS 1300

static uint32_t level_bar_timer = 0;
static bool     level_bar_shown = false;
static uint8_t  level_bar_mode  = 0; // encoder mode the bar belongs to
static uint8_t  host_volume_pct = 0;
static bool     host_muted      = false;

static void show_level_bar(uint8_t mode) {
    level_bar_mode  = mode;
    level_bar_timer = timer_read32();
    level_bar_shown = true;
}

static void draw_level_bar(void) {
    bool    midi  = level_bar_mode == ENC_MODE_CUSTOM0;
    uint8_t pct   = midi ? (MIDI_POSITION * 100 + 63) / 127 : host_volume_pct;
    bool    muted = !midi && host_muted;

    oled_write_P(midi ? PSTR("Mix A") : PSTR("Volume"), false);
    if (muted) {
        oled_set_cursor(OLED_DISPLAY_WIDTH / OLED_FONT_WIDTH - 5, 0);
        oled_write_P(PSTR("Muted"), false);
    } else {
        oled_set_cursor(OLED_DISPLAY_WIDTH / OLED_FONT_WIDTH - 4, 0);
        oled_write(get_u8_str(pct, ' '), false);
        oled_write_char('%', false);
    }

    // Outlined bar on the bottom half: x 0..127, y 16..31. Empty when muted.
    const uint8_t x0 = 0, x1 = OLED_DISPLAY_WIDTH - 1, y0 = 16, y1 = OLED_DISPLAY_HEIGHT - 1;
    uint8_t fill = x0 + 2 + (muted ? 0 : (uint16_t)pct * (x1 - x0 - 3) / 100);
    for (uint8_t x = x0; x <= x1; x++) {
        oled_write_pixel(x, y0, true);
        oled_write_pixel(x, y1, true);
    }
    for (uint8_t y = y0; y <= y1; y++) {
        oled_write_pixel(x0, y, true);
        oled_write_pixel(x1, y, true);
    }
    for (uint8_t x = x0 + 2; x < fill; x++) {
        for (uint8_t y = y0 + 2; y <= y1 - 2; y++) {
            oled_write_pixel(x, y, true);
        }
    }
}

bool oled_task_user(void) {
    if (oled_wakeup_requested && !is_oled_on()) {
        oled_reinit("wake");
    }

    if (level_bar_shown && (encoder_mode != level_bar_mode || timer_elapsed32(level_bar_timer) > LEVEL_BAR_MS)) {
        level_bar_shown = false;
        oled_request_repaint(); // back to the normal screen
    }
    if (!level_bar_shown) {
        return true;
    }

    // Taking over this frame, so handle the core's sleep/wake bookkeeping too.
    if (oled_task_needs_to_repaint()) {
        oled_clear();
        draw_level_bar();
    }
    return false;
}

void matrix_scan_user(void) {
    // oled_task() does nothing until the first successful init, so a screen
    // that never came up is retried from here: only on activity, rate-limited.
    static uint32_t last_try = 0;
    if (!oled_initialized && oled_wakeup_requested && timer_elapsed32(last_try) > OLED_UNINIT_RETRY_MS) {
        last_try = timer_read32();
        oled_reinit("never started");
    }
}

static uint8_t saved_encoder_mode = 0xFF; // last mode saved (or set by the host)

// Host commands over raw HID (VIA channel), command id 0x0B + magic bytes so
// no other VIA traffic can trigger them:
//   0x0B 'B' 'O' 'O' 'T'        reboot into the bootloader (flash.sh)
//   0x0B 'E' 'N' 'C' <0|1>      encoder to VOL (0) or MID (1), from the Mac
//                               output-device watcher (mac/). Only switches
//                               between those two, so a manually chosen mode
//                               (scroll, media, ...) or clock-set is left
//                               alone. Not saved: a reboot restores the last
//                               mode chosen by hand.
//   0x0B 'L' 'V' 'L' <pct> <mute> macOS output volume changed; shown as a
//                               level bar while the encoder is in VOL mode.
//   0x0B 'T' 'I' 'M' <years since 1980> <month> <day> <weekday 1-7>
//        <hour> <minute> <second>  set the RTC to the Mac's local time.
//                               Ignored while the clock is being set by hand.
bool via_command_kb(uint8_t *data, uint8_t length) {
    if (length >= 5 && data[0] == 0x0B && data[1] == 'B' && data[2] == 'O' && data[3] == 'O' && data[4] == 'T') {
        uprintf("Rebooting into bootloader (flash.sh)\n");
        reset_keyboard();
        return true;
    }
    if (length >= 5 && data[0] == 0x0B && data[1] == 'E' && data[2] == 'N' && data[3] == 'C') {
        uint8_t wanted = data[4] ? ENC_MODE_CUSTOM0 : ENC_MODE_VOLUME;
        bool    auto_mode = encoder_mode == ENC_MODE_VOLUME || encoder_mode == ENC_MODE_CUSTOM0;
        if (auto_mode && !clock_set_mode && encoder_mode != wanted) {
            pre_encoder_mode_change();
            encoder_mode = wanted;
            post_encoder_mode_change();
            saved_encoder_mode = wanted; // host-driven: don't persist on next turn
            oled_request_wakeup();
        }
        uprintf("encoder: host asked for %s -> now %s\n", data[4] ? "MID" : "VOL", encoder_mode == ENC_MODE_CUSTOM0 ? "MID" : encoder_mode == ENC_MODE_VOLUME ? "VOL" : "other (left alone)");
        return true;
    }
    if (length >= 6 && data[0] == 0x0B && data[1] == 'L' && data[2] == 'V' && data[3] == 'L') {
        host_volume_pct = MIN(data[4], 100);
        host_muted      = data[5];
        if (encoder_mode == ENC_MODE_VOLUME && !clock_set_mode) {
            show_level_bar(ENC_MODE_VOLUME);
            oled_request_wakeup();
        }
        return true;
    }
    if (length >= 11 && data[0] == 0x0B && data[1] == 'T' && data[2] == 'I' && data[3] == 'M') {
        if (!clock_set_mode && data[5] >= 1 && data[5] <= 12 && data[6] >= 1 && data[6] <= 31 && data[8] < 24 && data[9] < 60 && data[10] < 60) {
            RTCDateTime t = {0};
            t.year        = data[4];
            t.month       = data[5];
            t.day         = data[6];
            t.dayofweek   = data[7];
            t.millisecond = ((data[8] * 60UL + data[9]) * 60UL + data[10]) * 1000UL;
            rtcSetTime(&RTCD1, &t);
            rtcGetTime(&RTCD1, &last_timespec);
            oled_request_repaint();
            uprintf("clock: set to %04u-%02u-%02u %02u:%02u:%02u\n", 1980 + data[4], data[5], data[6], data[8], data[9], data[10]);
        }
        return true;
    }
    return false;
}

void keyboard_post_init_user(void) {
    saved_encoder_mode = encoder_mode;
    // Keep the MIDI mode selectable (Fn + encoder) even if saved settings
    // predate it or it was switched off in VIA.
    if (!(enabled_encoder_modes & (1 << ENC_MODE_CUSTOM0))) {
        enabled_encoder_modes |= (1 << ENC_MODE_CUSTOM0);
        write_custom_config(&enabled_encoder_modes, EEPROM_ENABLED_ENCODER_MODES_OFFSET, 1);
    }

    uprintf("oled: boot init %s\n", oled_initialized ? "ok" : "FAILED");
}

// Bongo cat screen mode.
void oled_render_keymap_mode(void) {
    render_bongocat();
}

enum custom_keycodes {
    ENCODER_DFLT_STR = SAFE_RANGE,
};

bool process_record_user(uint16_t keycode, keyrecord_t *record) {
    if (record->event.pressed) {
        bongocat_keypress();
    }
    switch (keycode) {
        case ENCODER_DFLT_STR:
            if (record->event.pressed) {
                write_custom_config(&encoder_mode, EEPROM_DEFAULT_ENCODER_OFFSET, 1);
                eeconfig_enable();
            }
            /* else { */
                /* midi_send_cc(&midi_device, midi_config.channel, 80, MIDI_CC_OFF); */
            /* } */
            return true;
    }
    return true;
};

bool encoder_update_user(uint8_t index, bool clockwise) {
    // Remember a manually chosen mode across reboots. Uses its own copy rather
    // than the core's previous_encoder_mode, which clock-set mode relies on,
    // and never saves clock-set mode itself.
    if (encoder_mode != saved_encoder_mode && encoder_mode != ENC_MODE_CLOCK_SET) {
        write_custom_config(&encoder_mode, EEPROM_DEFAULT_ENCODER_OFFSET, 1);
        saved_encoder_mode = encoder_mode;
    }


    // Fn + turn is the core's mode switch: don't also send MIDI.
    if (encoder_mode != ENC_MODE_CUSTOM0 || get_highest_layer(layer_state) != 0)
        return true;

    if (index == 0) {
        if (clockwise) {
            if (MIDI_POSITION >= 127 - MIDI_HOP_SIZE) {
                MIDI_POSITION = 127;
            } else {
                MIDI_POSITION += MIDI_HOP_SIZE;
            }
            midi_send_cc(&midi_device, midi_config.channel, FC2_CC_MIX_BUS_LEVEL, MIDI_POSITION);
        } else {
            if (MIDI_POSITION <= MIDI_HOP_SIZE) {
                MIDI_POSITION = 0;
            } else {
                MIDI_POSITION -= MIDI_HOP_SIZE;
            }
            midi_send_cc(&midi_device, midi_config.channel, FC2_CC_MIX_BUS_LEVEL, MIDI_POSITION);
        }
        show_level_bar(ENC_MODE_CUSTOM0);
        return true;
    }
    return false;
}

const uint16_t PROGMEM keymaps[][MATRIX_ROWS][MATRIX_COLS] = {
  [0] = LAYOUT_all(
    KC_ESC,   KC_F1,    KC_F2,    KC_F3,    KC_F4,    KC_F5,    KC_F6,    KC_F7,    KC_F8,    KC_F9,    KC_F10,   KC_F11,   KC_F12,   ENC_PRESS,
    KC_GRV,   KC_1,     KC_2,     KC_3,     KC_4,     KC_5,     KC_6,     KC_7,     KC_8,     KC_9,     KC_0,     KC_MINS,  KC_EQL,   KC_BSPC,  KC_DEL,
    KC_TAB,   KC_Q,     KC_W,     KC_E,     KC_R,     KC_T,     KC_Y,     KC_U,     KC_I,     KC_O,     KC_P,     KC_LBRC,  KC_RBRC,  KC_BSLS,  KC_DEL,
    KC_CAPS,  KC_A,     KC_S,     KC_D,     KC_F,     KC_G,     KC_H,     KC_J,     KC_K,     KC_L,     KC_SCLN,  KC_QUOT,            KC_ENTER, KC_PGUP,
    KC_LSFT,            KC_Z,     KC_X,     KC_C,     KC_V,     KC_B,     KC_N,     KC_M,     KC_COMM,  KC_DOT,   KC_SLSH,  KC_RSFT,  KC_UP,    KC_PGDN,
    KC_LCTL,  KC_LALT,  KC_LGUI,                      KC_SPC,                                 MO(1),    KC_RCTL,  KC_RALT,  KC_LEFT,  KC_DOWN,  KC_RGHT
  ),
  [1] = LAYOUT_all(
    _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, OLED_TOGG,
    _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______,
    _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, CLOCK_SET,
    _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______,          _______, _______,
    _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______, _______,
    QK_BOOT, _______, _______,                   _______,                            _______, _______, _______, _______, _______, _______
  )
};
