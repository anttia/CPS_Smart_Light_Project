/*
 * LED strip test: the brightness varies 0–100 % and the colour changes after every round.
 *
 * Wiring (Arduino Uno R3 or ATmega328PB Xplained Mini):
 *   strip DIN -> 330 ohm -> D6
 *   strip GND -> GND
 *   strip +5V -> the Arduino's 5V (small current budget) or a separate 5 V power supply
 *                (then also the power supply's - to the Arduino's GND)
 *
 * "100 %" means the highest brightness that the current budget CURRENT_LIMIT_MA allows
 * for the colour. The Arduino's 5V pin gives about 350 mA, so white then stays
 * at about 13 % of the strip's full brightness. With a separate power supply the budget
 * can be raised up to what the power supply can handle.
 *
 * The code uses the registers directly without the Arduino functions, but it can be
 * uploaded with the Arduino IDE as an ordinary sketch.
 */
#ifndef F_CPU
#define F_CPU 16000000UL
#endif
#include <avr/io.h>
#include <util/delay.h>

#define NUM_LEDS          35     // number of LEDs in the strip (the strip is cut to 35 LEDs)
#define CURRENT_LIMIT_MA  900    // 900 = USB breakout and charger (at least 1 A); 350 = power from the Arduino's 5V pin; 1800 = 2 A charger, wires straight to the strip
#define FADE_MS           2500   // duration of brightening and dimming
#define FRAME_MS          20     // update interval

static uint8_t leds[NUM_LEDS * 3];   // G, R, B for each LED

static const uint8_t colors[][3] = { // R, G, B
    {255,   0,   0},   // red
    {  0, 255,   0},   // green
    {  0,   0, 255},   // blue
    {255, 255, 255},   // white
    {255, 140,   0},   // orange
    {  0, 255, 255},   // cyan
    {255,   0, 255},   // magenta
};
#define NUM_COLORS (sizeof colors / sizeof colors[0])

/* WS2812 protocol: data D6 (PD6), 16 MHz */
static void ws_show(void) {
    uint8_t hi = PORTD | (1 << PD6);
    uint8_t lo = PORTD & ~(1 << PD6);
    for (uint16_t i = 0; i < sizeof leds; i++) {
        uint8_t b = leds[i], n = 8;
        asm volatile(
            "1: out %[port], %[hi]  \n\t"     // the bit starts: line high
            "   nop \n\t nop \n\t nop \n\t nop \n\t"
            "   sbrs %[b], 7        \n\t"     // one bit: skip the next instruction
            "   out %[port], %[lo]  \n\t"     // zero bit: low after 375 ns
            "   nop \n\t nop \n\t nop \n\t nop \n\t nop \n\t nop \n\t"
            "   out %[port], %[lo]  \n\t"     // one bit: low after 812 ns
            "   nop \n\t nop \n\t nop \n\t nop \n\t"
            "   lsl %[b]            \n\t"
            "   dec %[n]            \n\t"
            "   brne 1b             \n\t"
            : [b] "+r" (b), [n] "+r" (n)
            : [port] "I" (_SFR_IO_ADDR(PORTD)), [hi] "r" (hi), [lo] "r" (lo));
    }
    _delay_us(300);                           // reset: line low
}

/* The highest brightness (0–255) at which the colour's current stays within the budget. Estimate: each
   colour channel draws 20 mA at full brightness and each LED 1 mA of idle current. */
static uint8_t max_level_for(const uint8_t *c) {
    uint32_t idle_ma = NUM_LEDS;
    uint32_t full_ma = (uint32_t)NUM_LEDS * (20UL * (c[0] + c[1] + c[2]) / 255) + idle_ma;
    if (full_ma <= CURRENT_LIMIT_MA) return 255;
    if (CURRENT_LIMIT_MA <= idle_ma) return 0;
    return (uint8_t)((CURRENT_LIMIT_MA - idle_ma) * 255UL / (full_ma - idle_ma));
}

static void show_color(const uint8_t *c, uint8_t level) {
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
        leds[3 * i]     = (uint16_t)c[1] * level / 255;   // G
        leds[3 * i + 1] = (uint16_t)c[0] * level / 255;   // R
        leds[3 * i + 2] = (uint16_t)c[2] * level / 255;   // B
    }
    ws_show();
}

int main(void) {
    DDRD |= (1 << PD6);                       // data as output
    PORTD &= ~(1 << PD6);
    _delay_ms(100);

    const uint16_t steps = FADE_MS / FRAME_MS;
    uint8_t ci = 0;
    for (;;) {
        const uint8_t *c = colors[ci];
        uint8_t max_level = max_level_for(c);
        for (uint16_t s = 0; s <= 2 * steps; s++) {
            uint16_t p = (s <= steps) ? s : 2 * steps - s;           // 0 -> steps -> 0
            uint16_t linear = (uint32_t)p * 255 / steps;             // 0–255 = 0–100 %
            uint8_t perceived = (uint32_t)linear * linear / 255;     // a change that looks even to the eye
            show_color(c, (uint16_t)perceived * max_level / 255);
            _delay_ms(FRAME_MS);
        }
        ci = (ci + 1) % NUM_COLORS;                                  // next colour
    }
}
