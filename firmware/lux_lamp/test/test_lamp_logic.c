/*
 * Test of lamp_logic.h on a PC in a simulated room.
 *
 *   gcc -std=c99 -Wall -Wextra -I.. test_lamp_logic.c -lm -o test && ./test
 *
 * Simulated light sensor: reading = ambient light + g * LED brightness (%) + noise,
 * where g is the lamp's gain (ADC units per brightness percent).
 */
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "lamp_logic.h"

#define N_LEDS 35   /* same as NUM_LEDS in lux_lamp.ino */
static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { printf("  ERROR: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

static double avg_pct(const Lamp *l, uint32_t now) {
    long sum = 0;
    for (int i = 0; i < N_LEDS; i++) sum += lamp_led_pm(l, i, N_LEDS, now);
    return sum / (double)N_LEDS / 10.0;
}

static uint16_t sensor(double ambient, double g, double pct) {
    double v = ambient + g * pct + ((rand() % 5) - 2);      // noise ±2
    if (v < 0) v = 0;
    if (v > 1023) v = 1023;
    return (uint16_t)v;
}

/* Control: does the reading settle at the target and stay there without oscillating?
   The target is chosen so that it is reached at 60 % brightness. */
static void test_control(double g) {
    Lamp l; lamp_init(&l, 0);
    l.target = (uint16_t)(30 + 60 * g);
    double lo = 1e9, hi = -1e9;
    int settled_at = -1;
    for (uint32_t t = 0; t <= 60000; t += 100) {
        uint16_t s = sensor(30, g, avg_pct(&l, t));
        lamp_step(&l, t, 1, s);
        int err = (int)lamp_light(&l) - (int)l.target;
        if (settled_at < 0 && abs(err) <= LAMP_DEADBAND + 2) settled_at = (int)t;
        if (t >= 40000) { if (l.level_pm < lo) lo = l.level_pm; if (l.level_pm > hi) hi = l.level_pm; }
    }
    double swing = (hi - lo) / 10.0;
    printf("g = %.1f, target %u: settled in %.1f s, brightness at the end %.1f %% (swing %.1f %%-points), reading %u\n",
           g, l.target, settled_at / 1000.0, l.level_pm / 10.0, swing, lamp_light(&l));
    CHECK(settled_at >= 0 && settled_at <= 15000, "g=%.1f did not settle in 15 s", g);
    CHECK(abs((int)lamp_light(&l) - (int)l.target) <= LAMP_DEADBAND + 3, "g=%.1f reading %u not at the target", g, lamp_light(&l));
    CHECK(swing <= 5.0, "g=%.1f brightness swings %.1f %%-points", g, swing);
}

/* Situation measured on the board (9.12.2026): the sensor sees the LEDs' PWM flicker, so the
   100 ms mean is noisy, and because of the current budget the strip has only about 105 brightness steps.
   The reading as a function of the brightness step and the standard deviation of the 100 ms mean were measured:
     step      0    20    40    60   105
     reading  12   218   598   708   735
     std dev   1    12    23    13     2
   With the old controller (gain 3, dead band 3, filter 1/4) the brightness on the board swung
   at target 580 between 24 and 54 % and changed on almost every sample. */
static double interp(const double *x, const double *y, int n, double v) {
    if (v <= x[0]) return y[0];
    for (int i = 1; i < n; i++)
        if (v <= x[i]) return y[i - 1] + (y[i] - y[i - 1]) * (v - x[i - 1]) / (x[i] - x[i - 1]);
    return y[n - 1];
}

static double gauss(void) {                 /* Box–Muller, standard deviation 1 */
    double u1 = (rand() + 1.0) / (RAND_MAX + 2.0), u2 = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}

static void test_measured_noise(void) {
    static const double step[] = {0, 20, 40, 60, 105}, light[] = {12, 218, 598, 708, 735},
                        noise[] = {1, 12, 23, 13, 2};
    const int max_level = 105;               /* compute_max_level(): 35 LEDs, 900 mA */
    Lamp l; lamp_init(&l, 0);
    l.target = 580;
    int lo = 1000, hi = -1, changes = 0, prev = -1, settled_at = -1;
    for (uint32_t t = 0; t <= 120000; t += 100) {
        int led = l.level_pm * max_level / 1000;            /* same rounding as render() */
        double v = interp(step, light, 5, led) + gauss() * interp(step, noise, 5, led);
        lamp_step(&l, t, 1, (uint16_t)(v < 0 ? 0 : v > 1023 ? 1023 : v));
        if (settled_at < 0 && abs((int)interp(step, light, 5, led) - 580) <= 30) settled_at = (int)t;
        if (t >= 60000) {
            if (led < lo) lo = led;
            if (led > hi) hi = led;
            if (prev >= 0 && led != prev) changes++;
        }
        prev = led;
    }
    printf("measured noise, target 580: settled in %.1f s, brightness steps in the last minute %d–%d "
           "(%d changes)\n", settled_at / 1000.0, lo, hi, changes);
    CHECK(settled_at >= 0 && settled_at <= 10000, "did not settle in 10 s");
    CHECK(hi - lo <= 2, "brightness swings %d steps", hi - lo);
    CHECK(changes <= 30, "brightness changed %d times per minute", changes);
}

/* A target the lamp cannot reach: the brightness stays at 100 % and returns as soon as the target is lowered. */
static void test_unreachable(void) {
    Lamp l; lamp_init(&l, 0);
    for (uint32_t t = 0; t <= 30000; t += 100) {
        if (t == 20000) l.target = 60;
        lamp_step(&l, t, 1, sensor(30, 0.5, avg_pct(&l, t)));
        if (t == 19900) {
            printf("unreachable target 150 (maximum about 80): brightness %.1f %%\n", l.level_pm / 10.0);
            CHECK(l.level_pm == 1000, "brightness is not 100 %%");
        }
    }
    printf("target lowered to 60: brightness %.1f %%, reading %u\n", l.level_pm / 10.0, lamp_light(&l));
    CHECK(abs((int)lamp_light(&l) - 60) <= LAMP_DEADBAND + 3, "did not return to the target (anti-windup)");
}

/* The ambient light rises above the target: the controller must turn the lamp off. */
static void test_bright_room(void) {
    Lamp l; lamp_init(&l, 0);
    double ambient = 30;
    for (uint32_t t = 0; t <= 60000; t += 100) {
        if (t == 30000) ambient = 220;                  // ceiling lights on
        lamp_step(&l, t, 1, sensor(ambient, 2.0, avg_pct(&l, t)));
    }
    printf("ceiling lights on: brightness %.1f %%, reading %u\n", l.level_pm / 10.0, lamp_light(&l));
    CHECK(l.level_pm == 0, "the lamp did not turn off in a bright room");
}

/* Hold time, fade-out and wake-up animation. */
static void test_presence(void) {
    Lamp l; lamp_init(&l, 0);
    l.hold_ms = 30000;
    uint32_t goodbye = 0, off = 0, welcome = 0, on = 0;
    uint8_t prev = l.state;
    for (uint32_t t = 0; t <= 200000; t += 100) {
        uint8_t pir = (t < 60000 || t >= 150000) ? 1 : 0;   // the person returns at 150 s
        lamp_step(&l, t, pir, sensor(30, 2.0, avg_pct(&l, t)));
        if (l.state != prev) {
            if (l.state == LAMP_GOODBYE) goodbye = t;
            if (l.state == LAMP_OFF) off = t;
            if (l.state == LAMP_WELCOME) welcome = t;
            if (l.state == LAMP_ON) on = t;
            prev = l.state;
        }
    }
    printf("motion ended 60.0 s: fade-out %.1f s, off %.1f s; motion again 150.0 s: wake-up %.1f s, control %.1f s\n",
           goodbye / 1000.0, off / 1000.0, welcome / 1000.0, on / 1000.0);
    CHECK(goodbye >= 90000 && goodbye <= 90200, "fade-out at the wrong time");
    CHECK(off >= goodbye + LAMP_ANIM_MS && off <= goodbye + LAMP_ANIM_MS + 200, "the strip did not turn off after the animation");
    CHECK(welcome == 150000, "the wake-up did not start from motion");
    CHECK(on >= welcome + LAMP_ANIM_MS && on <= welcome + LAMP_ANIM_MS + 200, "the control did not continue after the animation");
    CHECK(l.state == LAMP_ON, "the lamp is not on at the end");
}

/* Animation pattern: the light spreads from the centre to the edges and brightens smoothly. */
static void test_animation(void) {
    Lamp l; lamp_init(&l, 0);
    l.level_pm = 500;
    lamp_start_anim(&l, LAMP_WELCOME, 0);
    int lit_start = 0, lit_mid = 0, full_end = 0;
    for (int i = 0; i < N_LEDS; i++) {
        lit_start += lamp_led_pm(&l, i, N_LEDS, 0) > 0;
        lit_mid += lamp_led_pm(&l, i, N_LEDS, LAMP_ANIM_MS / 2) > 0;
        full_end += lamp_led_pm(&l, i, N_LEDS, LAMP_ANIM_MS) == 500;
    }
    int center = lamp_led_pm(&l, N_LEDS / 2, N_LEDS, LAMP_ANIM_MS / 2) > 0;
    int edge = lamp_led_pm(&l, 0, N_LEDS, LAMP_ANIM_MS / 2) > 0;
    printf("wake-up animation: lit LEDs at the start %d, halfway %d, fully bright at the end %d / %d\n",
           lit_start, lit_mid, full_end, N_LEDS);
    CHECK(lit_start == 0 && full_end == N_LEDS && lit_mid > 0 && lit_mid < N_LEDS, "the pattern does not advance");
    CHECK(center && !edge, "halfway the centre should be lit and the edge not");

    /* Smoothness: no LED may change much between 20 ms frames, and the strip's
       mean brightness grows all the time. The mean brightness is printed every 5 s. */
    int max_step = 0, monotonic = 1, prev_avg = -1;
    printf("mean brightness (%% of the animation's brightness):");
    for (uint32_t t = 0; t <= LAMP_ANIM_MS; t += 20) {
        for (int i = 0; i < N_LEDS; i++) {
            int step = lamp_led_pm(&l, i, N_LEDS, t + 20 > LAMP_ANIM_MS ? LAMP_ANIM_MS : t + 20) - lamp_led_pm(&l, i, N_LEDS, t);
            if (abs(step) > max_step) max_step = abs(step);
        }
        int avg = lamp_display_pm(&l, N_LEDS, t);
        if (avg < prev_avg) monotonic = 0;
        prev_avg = avg;
        if (t % 5000 == 0) printf(" %u s: %d", t / 1000, avg * 100 / 500);
    }
    printf("\nlargest change in one LED in 20 ms: %d per mille\n", max_step);
    /* The limit of 10 per mille is about 2.5 steps of the WS2812's 255 in one 20 ms frame
       (animation brightness 500): still smooth to the eye. Measured 8 with the 10 s animation. */
    CHECK(max_step <= 10, "the brightness changes too steeply");
    CHECK(monotonic, "the mean brightness does not grow steadily");
}

/* Motion during the fade-out: the wake-up continues from the same point without a jump. */
static void test_reverse(void) {
    Lamp l; lamp_init(&l, 0);
    l.level_pm = 600;
    lamp_start_anim(&l, LAMP_GOODBYE, 0);
    uint32_t t = LAMP_ANIM_MS / 3;
    int before = lamp_display_pm(&l, N_LEDS, t);
    lamp_step(&l, t, 1, 100);
    int after = lamp_display_pm(&l, N_LEDS, t);
    int later = lamp_display_pm(&l, N_LEDS, t + 2000);
    printf("motion a third into the fade-out: brightness %d -> %d per mille, 2 s later %d\n", before, after, later);
    CHECK(l.state == LAMP_WELCOME, "did not switch to wake-up");
    CHECK(abs(after - before) <= 2, "the brightness jumped");
    CHECK(later > after, "the brightness does not grow during the wake-up");
}

/* lamp_render_pm() computes the whole strip at once, faster; the result must be exactly
   the same as with lamp_led_pm() one LED at a time, in all states and with different strip lengths. */
static void test_render_matches(void) {
    printf("Fast whole-strip computation = one LED at a time\n");
    uint16_t lengths[] = {1, 2, 3, 35, 38, 39, 60};
    uint8_t states[] = {LAMP_OFF, LAMP_ON, LAMP_GOODBYE, LAMP_WELCOME};
    int16_t out[60];
    long compared = 0;
    for (int a = 0; a < 6; a++) {
        uint16_t n = lengths[a];
        for (int b = 0; b < 4; b++) {
            Lamp l;
            lamp_init(&l, 0);
            l.level_pm = 640;
            lamp_start_anim(&l, states[b], 0);
            l.state = states[b];
            for (uint32_t t = 0; t <= LAMP_ANIM_MS; t += 250) {
                int16_t avg = lamp_render_pm(&l, n, t, out);
                for (uint16_t i = 0; i < n; i++, compared++)
                    CHECK(out[i] == lamp_led_pm(&l, i, n, t),
                          "n=%u state=%u t=%lu LED %u: %d != %d", n, states[b], (unsigned long)t, i,
                          out[i], lamp_led_pm(&l, i, n, t));
                CHECK(avg == lamp_display_pm(&l, n, t), "n=%u t=%lu mean %d != %d",
                      n, (unsigned long)t, avg, lamp_display_pm(&l, n, t));
            }
        }
    }
    printf("  compared %ld LED values\n", compared);
}

/* lamp_motion(): the PIR interrupt wakes the lamp immediately, without a control step. */
static void test_motion_event(void) {
    Lamp l; lamp_init(&l, 0);
    l.hold_ms = 30000;
    l.state = LAMP_OFF;
    lamp_motion(&l, 5000);
    printf("motion in the dark: state %u, animation started %lu ms\n", l.state, (unsigned long)l.anim_start_ms);
    CHECK(l.state == LAMP_WELCOME && l.anim_start_ms == 5000, "the dark lamp did not start to wake up immediately");

    lamp_init(&l, 0);
    l.hold_ms = 30000;
    lamp_motion(&l, 25000);                         // in the control state motion only resets the hold time
    lamp_step(&l, 50000, 0, 100);
    CHECK(l.state == LAMP_ON, "the hold time did not start over from motion");
    lamp_step(&l, 55100, 0, 100);
    CHECK(l.state == LAMP_GOODBYE, "the fade-out did not start after the hold time");

    lamp_motion(&l, 56000);                         // during the fade-out motion reverses the animation
    CHECK(l.state == LAMP_WELCOME, "the fading lamp did not start to wake up");
}

/* Warning colour: the last warn_ms of the hold time and the fade-out animation, motion restores white. */
static void test_warning(void) {
    Lamp l; lamp_init(&l, 0);
    l.hold_ms = 60000;                              // 60 s as in test use, warning default 15 s
    CHECK(!lamp_warning(&l, 44000), "warning too early");
    CHECK(lamp_warning(&l, 45100), "the warning did not start 15 s before turning off");
    lamp_motion(&l, 50000);
    CHECK(!lamp_warning(&l, 50000), "motion did not remove the warning");
    lamp_step(&l, 110100, 0, 100);                  // hold time over: the fade-out animation starts
    CHECK(l.state == LAMP_GOODBYE && lamp_warning(&l, 110100), "the warning colour did not continue in the fade-out");
    lamp_motion(&l, 115000);                        // motion during the fade-out: wake up in white
    CHECK(l.state == LAMP_WELCOME && !lamp_warning(&l, 115000), "the wake-up was not white");

    lamp_init(&l, 0);
    l.hold_ms = 10000;
    CHECK(lamp_warning(&l, 100), "a warning longer than the hold time did not start immediately");
    l.warn_ms = 0;
    CHECK(!lamp_warning(&l, 9000), "the warning was not turned off by the value 0");
    printf("warning colour: starts 15 s before turning off, continues in the fade-out, motion removes it\n");
}

int main(void) {
    srand(1);
    double gains[] = {0.5, 1.0, 2.0, 4.0, 6.0};
    for (int i = 0; i < 5; i++) test_control(gains[i]);
    test_measured_noise();
    test_unreachable();
    test_bright_room();
    test_presence();
    test_animation();
    test_reverse();
    test_render_matches();
    test_motion_event();
    test_warning();
    printf(failures ? "\n%d tests failed\n" : "\nAll tests passed\n", failures);
    return failures ? 1 : 0;
}
