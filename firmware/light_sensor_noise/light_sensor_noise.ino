/*
 * Light sensor noise with different ways of reading, with the strip at a constant brightness (VALIDATION.md).
 *
 * Lights all LEDs white at levels 0, 20, 40, 60 and 105 (105 = the lux lamp's highest
 * level within the current budget) and reads the sensor in four ways: one sample, 32 samples
 * in a row (3.3 ms, the old lux lamp), 80 samples over 100 ms and 250 samples over 1 s.
 * 40 readings of each; prints the lines level,samples,gap_us,mean,sd,min,max.
 * Read the results e.g. with the Arduino IDE's serial monitor (9600). Finally the strip turns off.
 */
#include <Arduino.h>
#define NUM_LEDS 35
static uint8_t leds[NUM_LEDS * 3];

static void ws_show(void) {
    uint8_t hi = PORTD | (1 << PD6), lo = PORTD & ~(1 << PD6);
    uint8_t sreg = SREG; cli();
    for (uint16_t i = 0; i < sizeof leds; i++) {
        uint8_t b = leds[i], n = 8;
        asm volatile(
            "1: out %[port], %[hi]  \n\t nop \n\t nop \n\t nop \n\t nop \n\t"
            "   sbrs %[b], 7 \n\t out %[port], %[lo] \n\t"
            "   nop \n\t nop \n\t nop \n\t nop \n\t nop \n\t nop \n\t"
            "   out %[port], %[lo] \n\t nop \n\t nop \n\t nop \n\t nop \n\t"
            "   lsl %[b] \n\t dec %[n] \n\t brne 1b \n\t"
            : [b] "+r" (b), [n] "+r" (n)
            : [port] "I" (_SFR_IO_ADDR(PORTD)), [hi] "r" (hi), [lo] "r" (lo));
    }
    SREG = sreg; delayMicroseconds(300);
}
static uint16_t adc_read(void) { ADCSRA |= (1 << ADSC); while (ADCSRA & (1 << ADSC)); return ADC; }
static uint16_t avg(uint8_t n, uint16_t gap_us) {
    uint32_t s = 0;
    for (uint8_t i = 0; i < n; i++) { s += adc_read(); if (gap_us) delayMicroseconds(gap_us); }
    return (s * 4 + n / 2) / n;    // ×4: quarter units
}
void setup() {
    Serial.begin(9600);
    DDRD |= (1 << PD6);
    ADMUX = (1 << REFS0);
    ADCSRA = (1 << ADEN) | (1 << ADPS2) | (1 << ADPS1) | (1 << ADPS0);
    DIDR0 = (1 << ADC0D);
}
void loop() {
    static const uint8_t levels[] = {0, 20, 40, 60, 105};
    static const uint8_t ns[] = {1, 32, 80, 250};
    static const uint16_t gaps[] = {0, 0, 1146, 3896};   // 1 sample, 3.3 ms, 100 ms, 1 s
    for (uint8_t li = 0; li < sizeof levels; li++) {
        for (uint16_t i = 0; i < sizeof leds; i++) leds[i] = levels[li];
        ws_show(); delay(500);
        for (uint8_t m = 0; m < 4; m++) {
            uint32_t sum = 0, sq = 0; uint16_t mn = 65535, mx = 0;
            for (uint8_t k = 0; k < 40; k++) {
                uint16_t v = avg(ns[m], gaps[m]);
                sum += v; sq += (uint32_t)v * v; if (v < mn) mn = v; if (v > mx) mx = v;
                delay(37 + k % 7);                     // a different phase relative to the PWM
            }
            float mean = sum / 40.0, sd = sqrt(sq / 40.0 - mean * mean);
            Serial.print(levels[li]); Serial.print(','); Serial.print(ns[m]); Serial.print(',');
            Serial.print(gaps[m]); Serial.print(','); Serial.print(mean / 4, 1); Serial.print(',');
            Serial.print(sd / 4, 2); Serial.print(','); Serial.print(mn / 4.0, 1); Serial.print(',');
            Serial.println(mx / 4.0, 1);
        }
    }
    Serial.println("DONE");
    for (uint16_t i = 0; i < sizeof leds; i++) leds[i] = 0;
    ws_show();
    while (1);
}
