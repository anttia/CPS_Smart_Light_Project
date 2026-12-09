/*
 * Valoanturin kohina eri lukutavoilla, kun nauha on vakiokirkkaudella (VALIDOINTI.md).
 *
 * Sytyttää kaikki LEDit valkoisiksi tasoille 0, 20, 40, 60 ja 105 (105 = luxlampun suurin
 * taso virtabudjetilla) ja lukee anturia neljällä tavalla: yksi näyte, 32 näytettä
 * peräkkäin (3,3 ms, vanha luxlamppu), 80 näytettä 100 ms:n ajalta ja 250 näytettä 1 s:n
 * ajalta. Jokaisesta 40 lukua; tulostaa rivit taso,näytteitä,väli_us,ka,sd,min,max.
 * Lue tulokset esim. Arduino IDE:n sarjamonitorilla (9600). Lopuksi nauha sammuu.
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
    return (s * 4 + n / 2) / n;    // ×4: neljäsosayksiköt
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
    static const uint16_t gaps[] = {0, 0, 1146, 3896};   // 1 näyte, 3,3 ms, 100 ms, 1 s
    for (uint8_t li = 0; li < sizeof levels; li++) {
        for (uint16_t i = 0; i < sizeof leds; i++) leds[i] = levels[li];
        ws_show(); delay(500);
        for (uint8_t m = 0; m < 4; m++) {
            uint32_t sum = 0, sq = 0; uint16_t mn = 65535, mx = 0;
            for (uint8_t k = 0; k < 40; k++) {
                uint16_t v = avg(ns[m], gaps[m]);
                sum += v; sq += (uint32_t)v * v; if (v < mn) mn = v; if (v > mx) mx = v;
                delay(37 + k % 7);                     // eri vaihe PWM:ään nähden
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
