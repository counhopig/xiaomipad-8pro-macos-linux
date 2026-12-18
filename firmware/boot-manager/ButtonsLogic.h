/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure hardware-key decode and debounce state machine for UEFI menu navigation.
 * Hardware reference: Linux sm8750-xiaomi-piano.dts (pmk8550_pon KPDPWR + RESIN, pm8550_gpios
 * GPIO6), drivers/input/misc/pm8941-pwrkey.c and drivers/pinctrl/qcom/pinctrl-spmi-gpio.c.
 */
#ifndef PIANO_BUTTONS_LOGIC_H
#define PIANO_BUTTONS_LOGIC_H

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __UINT8_TYPE__
typedef __UINT8_TYPE__  btn_u8;
typedef __UINT16_TYPE__ btn_u16;
typedef __UINT32_TYPE__ btn_u32;
#else
typedef unsigned char   btn_u8;
typedef unsigned short  btn_u16;
typedef unsigned int    btn_u32;
#endif

#define PIANO_BTN_POWER     0x01U
#define PIANO_BTN_VOL_UP    0x02U
#define PIANO_BTN_VOL_DOWN  0x04U
#define PIANO_BTN_VOL_BOTH  (PIANO_BTN_VOL_UP | PIANO_BTN_VOL_DOWN)

/* Logical menu input events emitted by piano_buttons_step(). */
enum piano_btn_event {
    PIANO_BTN_EVENT_NONE  = 0,
    PIANO_BTN_EVENT_UP    = 1,
    PIANO_BTN_EVENT_DOWN  = 2,
    PIANO_BTN_EVENT_ENTER = 3,
    PIANO_BTN_EVENT_ESC   = 4
};

/* Board bit masks populated from boards/piano/board.toml [input]. */
struct piano_btn_board {
    btn_u8 pon_power_bit;
    btn_u8 pon_vol_up_bit;
    btn_u8 pon_vol_down_bit;
    btn_u8 gpio_vol_down_bit;
    btn_u8 gpio_vol_up_bit;
};

/*
 * Two consecutive 20 ms polls (40 ms, matching Linux gpio_keys / pm8941-pwrkey
 * debounce) settle a state change. Power releases after >= 50 ticks (1.0 s at 20 ms,
 * before PMK8550 PON hardware S1/S2 reset) do not emit Enter.
 */
#define PIANO_BTN_DEBOUNCE_SAMPLES  2U
#define PIANO_BTN_POWER_HOLD_TICKS  50U

struct piano_btn_state {
    btn_u8  stable;
    btn_u8  candidate;
    btn_u8  samples;
    btn_u8  power_armed;
    btn_u8  escape_chord;
    btn_u32 power_ticks;
};

/*
 * Decode PON INT_RT_STS (active-high) and PMIC GPIO INT_RT_STS (active-low,
 * GPIO_ACTIVE_LOW in sm8750-xiaomi-piano.dts) into PIANO_BTN_* bits.
 */
static inline btn_u8 piano_buttons_decode(
    btn_u8 pon_rt_sts,
    btn_u8 gpio_rt_sts,
    const struct piano_btn_board *board)
{
    btn_u8 keys = 0;
    if (board->pon_power_bit != 0 && (pon_rt_sts & board->pon_power_bit) != 0) {
        keys |= PIANO_BTN_POWER;
    }
    if ((board->pon_vol_up_bit != 0 && (pon_rt_sts & board->pon_vol_up_bit) != 0) ||
        (board->gpio_vol_up_bit != 0 && (gpio_rt_sts & board->gpio_vol_up_bit) == 0)) {
        keys |= PIANO_BTN_VOL_UP;
    }
    if ((board->pon_vol_down_bit != 0 && (pon_rt_sts & board->pon_vol_down_bit) != 0) ||
        (board->gpio_vol_down_bit != 0 && (gpio_rt_sts & board->gpio_vol_down_bit) == 0)) {
        keys |= PIANO_BTN_VOL_DOWN;
    }
    return keys;
}

/*
 * Seed the state machine with the keys already held when UEFI starts so keys held
 * across power-on or stage 0 menu entry never fire spurious events in UEFI.
 */
static inline void piano_buttons_init(struct piano_btn_state *st, btn_u8 initial_keys)
{
    st->stable       = initial_keys;
    st->candidate    = initial_keys;
    st->samples      = PIANO_BTN_DEBOUNCE_SAMPLES;
    st->power_armed  = 0;
    st->escape_chord = (initial_keys & PIANO_BTN_VOL_BOTH) == PIANO_BTN_VOL_BOTH ? 1U : 0U;
    st->power_ticks  = 0;
}

static inline enum piano_btn_event piano_buttons_step(struct piano_btn_state *st, btn_u8 sampled_keys)
{
    if ((st->stable & PIANO_BTN_POWER) != 0 && st->power_armed) {
        ++st->power_ticks;
    }

    if (sampled_keys != st->candidate) {
        st->candidate = sampled_keys;
        st->samples   = 1U;
        return PIANO_BTN_EVENT_NONE;
    }

    if (st->samples < PIANO_BTN_DEBOUNCE_SAMPLES) {
        ++st->samples;
    }
    if (st->samples < PIANO_BTN_DEBOUNCE_SAMPLES || sampled_keys == st->stable) {
        return PIANO_BTN_EVENT_NONE;
    }

    btn_u8 pressed  = (btn_u8)(sampled_keys & ~st->stable);
    btn_u8 released = (btn_u8)(st->stable & ~sampled_keys);
    st->stable      = sampled_keys;

    enum piano_btn_event ev = PIANO_BTN_EVENT_NONE;

    if ((sampled_keys & PIANO_BTN_VOL_BOTH) == PIANO_BTN_VOL_BOTH) {
        if (!st->escape_chord) {
            ev = PIANO_BTN_EVENT_ESC;
        }
        st->escape_chord = 1U;
        st->power_armed  = 0;
        return ev;
    }

    if (st->escape_chord) {
        if ((sampled_keys & PIANO_BTN_VOL_BOTH) == 0) {
            st->escape_chord = 0;
        }
        return PIANO_BTN_EVENT_NONE;
    }

    if ((pressed & PIANO_BTN_VOL_UP) != 0) {
        ev = PIANO_BTN_EVENT_UP;
    } else if ((pressed & PIANO_BTN_VOL_DOWN) != 0) {
        ev = PIANO_BTN_EVENT_DOWN;
    }

    if ((pressed & PIANO_BTN_POWER) != 0) {
        st->power_armed = 1U;
        st->power_ticks = 0;
    }

    if ((released & PIANO_BTN_POWER) != 0) {
        if (st->power_armed && st->power_ticks < PIANO_BTN_POWER_HOLD_TICKS && ev == PIANO_BTN_EVENT_NONE) {
            ev = PIANO_BTN_EVENT_ENTER;
        }
        st->power_armed = 0;
        st->power_ticks = 0;
    }

    return ev;
}

#ifdef __cplusplus
}
#endif

#endif /* PIANO_BUTTONS_LOGIC_H */
