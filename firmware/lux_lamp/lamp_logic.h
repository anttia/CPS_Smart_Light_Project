/*
 * The lamp's logic without hardware: light filtering, I controller, state machine and animations.
 *
 * The file is plain C, so it can also be compiled and tested on a PC
 * (test/test_lamp_logic.c). The Arduino program lux_lamp.ino reads the sensors, calls
 * lamp_step() at each control interval and draws the strip according to lamp_led_pm().
 *
 * States:
 *   LAMP_ON       the controller keeps the light sensor reading at the target
 *   LAMP_GOODBYE  fade-out animation when no motion has been detected for the hold time
 *   LAMP_OFF      strip off, waiting for motion
 *   LAMP_WELCOME  wake-up animation when motion is detected again
 *
 * Warning: when warn_ms (default 15 s) of the hold time is left, the strip turns
 * amber as a sign that the lamp will turn off soon. The colour continues through
 * the fade-out animation, and motion restores white immediately.
 *
 * Animations (10 s): on wake-up the light spreads from the centre of the strip to the edges,
 * and each LED brightens smoothly when the leading edge of the light passes it. Turning off
 * is the same in reverse: the LEDs dim starting from the edges, and the centre goes dark last.
 * If motion is detected during the fade-out, the wake-up continues from the same point, so
 * the strip does not flash dark.
 */
#ifndef LAMP_LOGIC_H
#define LAMP_LOGIC_H

#include <stdint.h>

enum { LAMP_OFF = 0, LAMP_ON = 1, LAMP_GOODBYE = 2, LAMP_WELCOME = 3 };

#define LAMP_DEADBAND     8       // the controller does not react to an error smaller than this (ADC units):
                                  // larger than the noise of the filtered reading and half of the
                                  // effect of one LED step on the reading, so the control stops
#define LAMP_FULL_GAIN_ERR 64     // with an error larger than this the controller uses the full gain ki;
                                  // with a smaller one the gain shrinks in proportion to the error
#define LAMP_FILTER_DIV   16      // exponential light filter: a = 1/16 (time constant about 1.6 s)
#define LAMP_KI_DEFAULT   1       // the controller's default gain
#define LAMP_ANIM_MS      10000UL // animation duration (wake-up and fade-out)
#define LAMP_ANIM_MIN_PM  300     // wake up to at least 30 % brightness
#define LAMP_ANIM_EDGE_PM 400     // width of the light's leading edge in per mille of half the strip:
                                  // over how long a distance an LED brightens from zero to full

typedef struct {
    uint8_t  state;
    uint16_t target;          // target in light sensor units (0–1023)
    uint32_t hold_ms;         // hold time without motion before turning off
    uint32_t warn_ms;         // warning colour this long before turning off (0 = no warning)
    uint8_t  ki;              // the controller's largest gain: per mille of brightness per ADC unit per step
    int16_t  level_pm;        // the controller's brightness in per mille (0–1000 = 0–100 %)
    int32_t  level_q16;       // the same with 1/16 per mille resolution: small corrections accumulate
    int32_t  light_f16;       // filtered light sensor reading × 16; -1 = not read yet
    uint32_t last_motion_ms;
    uint32_t anim_start_ms;
    int16_t  anim_level_pm;   // the animation's brightness in per mille
} Lamp;

static inline void lamp_init(Lamp *l, uint32_t now) {
    l->state = LAMP_ON;
    l->target = 150;
    l->hold_ms = 60000UL;
    l->warn_ms = 15000UL;
    l->ki = LAMP_KI_DEFAULT;
    l->level_pm = 0;
    l->level_q16 = 0;
    l->light_f16 = -1;
    l->last_motion_ms = now;
    l->anim_start_ms = 0;
    l->anim_level_pm = 0;
}

/* Whether the warning colour is shown: in the control state during the last warn_ms of the
   hold time, and during the whole fade-out animation. If warn_ms is longer than the hold time,
   the warning starts immediately. */
static inline uint8_t lamp_warning(const Lamp *l, uint32_t now) {
    if (l->warn_ms == 0) return 0;
    if (l->state == LAMP_GOODBYE) return 1;
    if (l->state != LAMP_ON) return 0;
    uint32_t quiet = now - l->last_motion_ms;
    uint32_t start = l->warn_ms < l->hold_ms ? l->hold_ms - l->warn_ms : 0;
    return quiet > start;
}

static inline uint16_t lamp_light(const Lamp *l) {
    return l->light_f16 < 0 ? 0 : (uint16_t)(l->light_f16 / 16);
}

/* Starts an animation. The fade-out starts from the current brightness, the wake-up
   goes to at least LAMP_ANIM_MIN_PM brightness. */
static inline void lamp_start_anim(Lamp *l, uint8_t state, uint32_t now) {
    l->state = state;
    l->anim_start_ms = now;
    if (state == LAMP_GOODBYE) l->anim_level_pm = l->level_pm;
    else l->anim_level_pm = l->level_pm > LAMP_ANIM_MIN_PM ? l->level_pm : LAMP_ANIM_MIN_PM;
}

/* Motion interrupts the fade-out: the wake-up continues from the same phase and at the same
   brightness, so the strip's light does not jump. */
static inline void lamp_reverse_goodbye(Lamp *l, uint32_t now) {
    uint32_t elapsed = now - l->anim_start_ms;
    if (elapsed > LAMP_ANIM_MS) elapsed = LAMP_ANIM_MS;
    l->state = LAMP_WELCOME;
    l->anim_start_ms = now - (LAMP_ANIM_MS - elapsed);
}

/* Motion detected: the hold time starts over, and a fading or dark lamp starts to wake up.
   The firmware calls this as soon as the PIR interrupt has reported that motion started, and
   does not wait for the next control step. lamp_step() calls this as long as the PIR sees motion. */
static inline void lamp_motion(Lamp *l, uint32_t now) {
    l->last_motion_ms = now;
    if (l->state == LAMP_GOODBYE) lamp_reverse_goodbye(l, now);
    else if (l->state == LAMP_OFF) lamp_start_anim(l, LAMP_WELCOME, now);
}

/* The animation's phase in per mille: 0 = strip dark, 1000 = the whole strip at the animation's brightness. */
static inline int32_t lamp_anim_phase(const Lamp *l, uint32_t now) {
    uint32_t t = now - l->anim_start_ms;
    if (t > LAMP_ANIM_MS) t = LAMP_ANIM_MS;
    int32_t p = (int32_t)(t * 1000UL / LAMP_ANIM_MS);
    return l->state == LAMP_WELCOME ? p : 1000 - p;
}

/* Called at each control interval (100 ms). pir = 1 when motion is detected. */
static inline void lamp_step(Lamp *l, uint32_t now, uint8_t pir, uint16_t light_raw) {
    // The exponential filter (a = 1/16) smooths the slow variation of the LEDs' PWM flicker that
    // remains in the 100 ms mean (measured: standard deviation 23 ADC units at 40 % brightness)
    if (l->light_f16 < 0) l->light_f16 = (int32_t)light_raw * 16;
    else l->light_f16 += ((int32_t)light_raw * 16 - l->light_f16) / LAMP_FILTER_DIV;
    if (pir) l->last_motion_ms = now;

    switch (l->state) {
    case LAMP_ON:
        if (now - l->last_motion_ms > l->hold_ms) {
            lamp_start_anim(l, LAMP_GOODBYE, now);
            break;
        }
        {
            // I controller whose gain depends on the error: a large error is corrected quickly,
            // and the closer to the target, the slower. Step in 1/16 per mille:
            //   d = ki × e × min(|e|, E) / E × 16,   E = LAMP_FULL_GAIN_ERR
            // With small errors the step is proportional to the square of the error, so noise does
            // not move the light, but a large change (e.g. a ceiling light) is corrected at once.
            int32_t err = (int32_t)l->target - (int32_t)lamp_light(l);
            if (err > LAMP_DEADBAND || err < -LAMP_DEADBAND) {
                int32_t mag = err < 0 ? -err : err;
                if (mag > LAMP_FULL_GAIN_ERR) mag = LAMP_FULL_GAIN_ERR;
                int32_t q = l->level_q16 + (int32_t)l->ki * err * mag * 16 / LAMP_FULL_GAIN_ERR;
                if (q < 0) q = 0;
                if (q > 16000L) q = 16000L;          // limit = anti-windup
                l->level_q16 = q;
                l->level_pm = (int16_t)(q / 16);
            }
        }
        break;
    case LAMP_GOODBYE:
        if (pir) lamp_motion(l, now);
        else if (now - l->anim_start_ms >= LAMP_ANIM_MS) l->state = LAMP_OFF;
        break;
    case LAMP_OFF:
        if (pir) lamp_motion(l, now);
        break;
    case LAMP_WELCOME:
        if (now - l->anim_start_ms >= LAMP_ANIM_MS) {
            l->level_pm = l->anim_level_pm;     // the control continues from the animation's brightness
            l->level_q16 = (int32_t)l->level_pm * 16;
            l->state = LAMP_ON;
        }
        break;
    }
}

/* Brightness of LED i in per mille at time now (n = number of LEDs).
   In the animation the light's leading edge travels from the centre over the edges. An LED starts
   to brighten when the leading edge reaches it, and is fully bright when the leading edge has
   moved LAMP_ANIM_EDGE_PM further. The brightening is quadratic so that it
   looks even to the eye. In the 10 s animation the centre LED brightens
   in about 3 s and the light reaches the edges at about 7 s. */
static inline int16_t lamp_led_at(const Lamp *l, int32_t reach, uint16_t i, uint16_t n) {
    int32_t d = 2 * (int32_t)i - (int32_t)(n - 1);          // distance from the centre × 2
    if (d < 0) d = -d;
    d = n > 1 ? d * 1000 / (int32_t)(n - 1) : 0;            // 0 = at the centre, 1000 = at the edge
    int32_t f = (reach - d) * 1000 / LAMP_ANIM_EDGE_PM;
    if (f <= 0) return 0;
    if (f > 1000) f = 1000;
    f = f * f / 1000;
    return (int16_t)((int32_t)l->anim_level_pm * f / 1000);
}

/* Position of the light's leading edge in per mille of half the strip (the same for the whole frame). */
static inline int32_t lamp_anim_reach(const Lamp *l, uint32_t now) {
    return lamp_anim_phase(l, now) * (1000 + LAMP_ANIM_EDGE_PM) / 1000;
}

static inline int16_t lamp_led_pm(const Lamp *l, uint16_t i, uint16_t n, uint32_t now) {
    if (l->state == LAMP_ON) return l->level_pm;
    if (l->state == LAMP_OFF) return 0;
    return lamp_led_at(l, lamp_anim_reach(l, now), i, n);
}

/* The brightnesses of the whole strip at once into the array out[n]: the same result as lamp_led_pm()
   for every LED, but faster. The position of the leading edge is computed once per frame,
   and because the strip is symmetric around its centre, LEDs i and n-1-i get the same value
   from one computation. Returns the strip's mean brightness (= lamp_display_pm).
   Reason: the 8-bit AVR divides 32-bit numbers in software, and computed one LED at a time
   an animation frame took over 10 ms, so Timer1 ticks were missed. */
static inline int16_t lamp_render_pm(const Lamp *l, uint16_t n, uint32_t now, int16_t *out) {
    if (n == 0) return 0;
    if (l->state == LAMP_ON || l->state == LAMP_OFF) {
        int16_t v = l->state == LAMP_ON ? l->level_pm : 0;
        for (uint16_t i = 0; i < n; i++) out[i] = v;
        return v;
    }
    int32_t reach = lamp_anim_reach(l, now);
    int32_t sum = 0;
    for (uint16_t i = 0; i <= (n - 1) / 2; i++) {
        uint16_t j = n - 1 - i;
        int16_t v = lamp_led_at(l, reach, i, n);
        out[i] = out[j] = v;
        sum += (i == j) ? v : 2 * (int32_t)v;
    }
    return (int16_t)(sum / n);
}

/* The strip's mean brightness in per mille: reported to the dashboard. */
static inline int16_t lamp_display_pm(const Lamp *l, uint16_t n, uint32_t now) {
    if (l->state == LAMP_ON) return l->level_pm;
    if (l->state == LAMP_OFF || n == 0) return 0;
    int32_t sum = 0;
    for (uint16_t i = 0; i < n; i++) sum += lamp_led_pm(l, i, n, now);
    return (int16_t)(sum / n);
}

#endif
