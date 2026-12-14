/*
 * Lux lamp: a light sensor drives the LED strip with closed-loop control, a PIR turns the
 * lamp off and on with animations, and an INA219 measures the strip's power.
 *
 * Wiring (Arduino Uno R3):
 *   Grove PIR    SIG -> D2           Grove Light  SIG -> A0
 *   LED strip    DIN -> 330 ohm -> D6
 *   INA219       VCC -> 5V, GND -> GND, SDA -> A4, SCL -> A5
 *                VIN+ <- VBUS of the USB breakout, VIN- -> LED strip +5V
 *   The GND of all parts connected together (Arduino, USB breakout, strip, INA219).
 *
 * Operation (lamp_logic.h):
 *   - the controller keeps the light sensor reading at the target: the LED strip is the actuator
 *   - during the last 15 s of the hold time (command W) the strip is amber as a sign that
 *     the lamp will turn off soon; motion restores white immediately
 *   - when no motion has been detected for the hold time (default 60 s), the strip turns off
 *     with a 10 s animation: the LEDs dim from the edges towards the centre
 *   - when motion is detected again, the light spreads from the centre to the edges and
 *     brightens in 10 s, after which the control continues
 *
 * The PIR is read with a pin change interrupt (D2 = PCINT18): the start of motion is handled
 * on the next 10 ms tick and not only at the 100 ms control step. D7 goes high when the
 * main loop has handled the motion, and goes low when the PIR signal falls (for validation).
 *
 * Sends five times a second the line
 *     pir,light,brightness,target,state,voltage_mV,current_mA,power_mW,seq*HH
 * where state is 0 = off, 1 = control, 2 = fade-out animation, 3 = wake-up animation.
 * If the INA219 does not respond, its fields are -1. seq (0–255) grows on every line, and HH is
 * a checksum (see protocol.h): the dashboard rejects corrupted lines and counts lost ones.
 * At start-up it sends once the line  V,<build date> <build time>,
 * from which the dashboard sees which firmware version is on the board.
 *
 * Receives the commands from the dashboard:
 *     T,<0-1023>    target in light sensor units
 *     H,<1-3600>    hold time in seconds
 *     K,<1-50>      the controller's largest gain (per mille of brightness per ADC unit per step,
 *                   default 1); near the target the gain gets smaller, see lamp_logic.h
 *     W,<0-600>     duration of the warning colour in seconds before turning off (0 = no warning)
 *
 *     D,<0|1>       timing validation line off/on (see below)
 *
 * Validation (see VALIDATION.md): with the command D,1 the device sends once a second the line
 *     #diag,ticks,late,max_latency_us,load_permille
 * The dashboard skips #-lines; validation/validate_timing.py analyses them. In addition D8 (PB0)
 * toggles on every tick, so it shows a 50 Hz square wave on a scope or on a multimeter's
 * frequency range.
 *
 * "100 %" is the highest brightness that the current budget CURRENT_LIMIT_MA allows for white.
 *
 * The timing comes from our own Timer1 timer (CTC mode, 10 ms tick), not from the Arduino's
 * millis() function. The interrupt routine only increments the tick counter; the main loop
 * reads the counter atomically and runs the control, the animation and the telemetry from it.
 *
 * The light sensor (ADC) and the LED strip (WS2812 protocol) use the registers directly.
 * The INA219 is read for now with the Adafruit INA219 library; our own I2C driver comes
 * in phase 2. Install from the Arduino IDE's Library Manager: Adafruit INA219.
 */
#include <avr/interrupt.h>
#include <util/atomic.h>
#include <Wire.h>
#include <Adafruit_INA219.h>
#include "lamp_logic.h"
#include "protocol.h"

#define NUM_LEDS          35     // number of LEDs in the strip (the strip is cut to 35 LEDs)
#define CURRENT_LIMIT_MA  900    // current budget for the strip: USB breakout and a charger of at least 1 A
#define TICK_MS           10     // Timer1 tick: the program's basic unit of time
#define CONTROL_MS        100    // control interval
#define FRAME_MS          20     // animation update interval
#define SEND_INTERVAL_MS  200    // measurement line five times a second

// Task intervals in ticks. Every interval must be a multiple of the tick.
#define CONTROL_TICKS     (CONTROL_MS / TICK_MS)
#define FRAME_TICKS       (FRAME_MS / TICK_MS)
#define SEND_TICKS        (SEND_INTERVAL_MS / TICK_MS)
#if (CONTROL_MS % TICK_MS) || (FRAME_MS % TICK_MS) || (SEND_INTERVAL_MS % TICK_MS)
#error "Task intervals must be multiples of TICK_MS"
#endif

// Timer1: 16 MHz / prescaler 64 = 250 kHz, i.e. one step is 4 µs.
// 10 ms = 2500 steps, and the counter resets after the compare value: OCR1A = 2500 - 1.
#define TIMER1_PRESCALER  64UL
#define TIMER1_TOP        (F_CPU / TIMER1_PRESCALER * TICK_MS / 1000UL - 1)
#if TIMER1_TOP > 65535
#error "TIMER1_TOP does not fit in the 16-bit OCR1A register"
#endif
#define STEPS_PER_TICK    (TIMER1_TOP + 1)   // 2500 Timer1 steps (4 µs) per tick

#define TICK_MARK_PIN     PB0    // D8: the ISR toggles it on every tick (for validation)
#define MOTION_MARK_PIN   PD7    // D7: high when the main loop has handled the motion (for validation)
#define DIAG_TICKS        100    // validation line once a second

static uint8_t leds[NUM_LEDS * 3];   // G, R, B for each LED
static uint8_t max_level;            // white level (0–255) that corresponds to 100 %
static Lamp lamp;
static uint8_t last_pir = 0;         // PIR level at the main loop's latest tick

Adafruit_INA219 ina219;              // address 0x40
static bool ina_ok = false;

/* ---------- Timer: Timer1 CTC, 10 ms tick ---------- */

/* The tick counter is shared between the interrupt routine and the main loop:
   - volatile: the compiler reads the value from memory every time and does not keep it in a
     register, because the interrupt can change it at any moment.
   - volatile does not make the read atomic: the 8-bit AVR reads a 32-bit value as
     four bytes, and the interrupt can hit between the reads (a torn read). That is why
     the main loop reads the counter only with ticks_now(), with interrupts disabled.
   - a counter is better than a mere flag: if the main loop is late (e.g. the LED strip
     update disables interrupts for about 1.2 ms), no ticks are lost. */
static volatile uint32_t tick_count = 0;

/* Compare interrupt every 10 ms. The routine is short on purpose: it only records the
   tick, and the actual work is done in the main loop. The OCF1A flag is cleared in hardware
   when the interrupt routine starts. */
ISR(TIMER1_COMPA_vect) {
    tick_count++;
    PINB = (1 << TICK_MARK_PIN);              // writing 1 to PINx toggles the pin
}

/* Timer1 to CTC mode in the order of Lab 2. The Arduino's init() has set Timer1 to
   PWM mode (analogWrite D9/D10); this replaces the settings completely, so analogWrite on
   D9 and D10 is not available. The Arduino's Timer0 (millis) stays on for now for the
   Wire library's timeout, but the program does not use it. */
static void timer1_init(void) {
    uint8_t sreg = SREG;
    cli();
    TCCR1B = 0;                               // 1. stop the timer: CS12:CS10 = 000
    TCCR1A = 0;                               // 2. OC1A/OC1B disconnected from the pins, WGM11:10 = 00
    TCCR1B = (1 << WGM12);                    //    WGM13:12 = 01 -> mode 4, CTC, TOP = OCR1A
    TCNT1  = 0;                               // 3. counter to a known value
    OCR1A  = TIMER1_TOP;                      // 4. 2499 -> period 2500 × 4 µs = 10 ms
    TIFR1  = (1 << OCF1A);                    // 5. clear the old flag by writing 1
    TIMSK1 = (1 << OCIE1A);                   // 6. enable compare interrupt A
    TCCR1B |= (1 << CS11) | (1 << CS10);      // 7. prescaler 64 (CS12:CS10 = 011): starts
    SREG = sreg;                              // 8. global interrupt enable back
}

/* Number of ticks since start-up. ATOMIC_BLOCK disables interrupts for the read
   (cli) and restores SREG to its previous state, so the read cannot be torn. */
static uint32_t ticks_now(void) {
    uint32_t t;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        t = tick_count;
    }
    return t;
}

/* Time since start-up in Timer1 steps (4 µs): ticks × 2500 + TCNT1. If the compare has
   just happened but the interrupt routine has not yet run (interrupts disabled),
   TCNT1 has already reset and the OCF1A flag is set: then there is one more tick. */
static uint32_t steps_now(void) {
    uint32_t t;
    uint16_t c;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        c = TCNT1;
        t = tick_count;
        if ((TIFR1 & (1 << OCF1A)) && c < STEPS_PER_TICK / 2) t++;
    }
    return t * STEPS_PER_TICK + c;
}

/* ---------- PIR: pin change interrupt on D2 (PD2 = PCINT18) ---------- */

/* The pin change interrupt fires on both edges of the pin, so the routine reads the pin's
   level and records only the rising edge, i.e. the start of motion. The main loop handles it
   on the next tick, at most 10 ms later; polling noticed the motion only at the 100 ms
   control step. Pin change was chosen instead of INT0, because only pin change or INT0's
   level trigger wakes from Power-down sleep, and the PIR's idle level is low. */
static volatile uint8_t pir_level = 0;   // PIR level after the latest change
static volatile uint8_t pir_rose = 0;    // motion started, and the main loop has not handled it yet

ISR(PCINT2_vect) {
    uint8_t level = (PIND & (1 << PD2)) ? 1 : 0;
    if (level && !pir_level) pir_rose = 1;
    pir_level = level;
}

/* Same order as in Lab 2: pin, initial level, pin mask, clear the old flag, enable the group. */
static void pir_init(void) {
    uint8_t sreg = SREG;
    cli();
    DDRD &= ~(1 << PD2);                      // PD2 as input
    PORTD &= ~(1 << PD2);                     // no internal pull-up: the Grove PIR drives the line itself
    pir_level = (PIND & (1 << PD2)) ? 1 : 0;  // initial level before enabling the interrupt
    PCMSK2 |= (1 << PCINT18);                 // from group 2 (PORTD) only D2
    PCIFR = (1 << PCIF2);                     // clear the old flag by writing 1
    PCICR |= (1 << PCIE2);                    // enable pin change group 2
    SREG = sreg;
}

/* ---------- Validation: timing metrics ---------- */
#ifndef DIAG_DEFAULT
#define DIAG_DEFAULT 0                // 1 = validation lines on from start-up (simulator)
#endif
static bool     diag_on = DIAG_DEFAULT;
static uint32_t diag_late = 0;        // times the main loop skipped a tick completely
static uint32_t diag_lat_max = 0;     // largest latency from tick to start of work (steps, 4 µs)
static uint32_t diag_busy = 0;        // time spent working during the window (steps)
static uint32_t diag_window = 0;      // the window's starting tick

static void diag_reset(uint32_t t) {
    diag_lat_max = 0;
    diag_busy = 0;
    diag_window = t;
}

static void send_diag(uint32_t t) {
    uint32_t span = (t - diag_window) * STEPS_PER_TICK;
    Serial.print(F("#diag,"));
    Serial.print(t);                                Serial.print(',');
    Serial.print(diag_late);                        Serial.print(',');
    Serial.print(diag_lat_max * 4);                 Serial.print(',');   // steps -> µs
    Serial.println(span ? diag_busy * 1000UL / span : 0);
}

/* ---------- LED strip: WS2812 protocol, data D6 (PD6), 16 MHz ---------- */
static void ws_show(void) {
    uint8_t hi = PORTD | (1 << PD6);
    uint8_t lo = PORTD & ~(1 << PD6);
    uint8_t sreg = SREG;
    cli();                                    // an interrupt in the middle of a bit would break the timing.
                                              // The Timer1 flag stays pending, and the tick
                                              // is handled right after this (late by ≤ 1.2 ms)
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
    SREG = sreg;
    delayMicroseconds(300);                   // reset: line low
}

/* The highest white level at which the strip's current stays within the budget. Estimate: each
   colour channel draws 20 mA at full brightness and each LED 1 mA of idle current. */
static uint8_t compute_max_level(void) {
    uint32_t idle_ma = NUM_LEDS;
    uint32_t full_ma = (uint32_t)NUM_LEDS * 60 + idle_ma;
    if (full_ma <= CURRENT_LIMIT_MA) return 255;
    if (CURRENT_LIMIT_MA <= idle_ma) return 0;
    return (uint8_t)((CURRENT_LIMIT_MA - idle_ma) * 255UL / (full_ma - idle_ma));
}

// Colours per channel (G, R, B) in 1/256ths: factor 256 = full. A multiplication and a shift >> 8
// is much faster on the 8-bit AVR than a division, which would slow down the animation.
static const uint16_t WHITE_GRB[3] = {256, 256, 256};
static const uint16_t WARN_GRB[3]  = {115, 256, 0};    // amber: red full, green 45 %, no blue
static int16_t led_pm[NUM_LEDS];     // LED brightnesses in per mille (lamp_render_pm)
static int16_t display_pm = 0;       // the strip's mean brightness from the latest render

/* Draws the strip according to the lamp's state. Returns true if any LED changed.
   lamp_render_pm computes the whole strip at once; computed one LED at a time an animation
   frame took over 10 ms and Timer1 ticks were missed (see VALIDATION.md). */
static bool render(uint32_t now) {
    bool changed = false;
    display_pm = lamp_render_pm(&lamp, NUM_LEDS, now, led_pm);
    // Colour per channel: white, or amber as a warning
    // that the lamp will turn off soon. Amber draws less current than white,
    // so the current budget still holds.
    const uint16_t *color = lamp_warning(&lamp, now) ? WARN_GRB : WHITE_GRB;
    int16_t prev_pm = -1;
    uint8_t g = 0, r = 0, b = 0;
    for (uint16_t i = 0; i < NUM_LEDS; i++) {
        if (led_pm[i] != prev_pm) {           // same value as the previous one: no computation
            prev_pm = led_pm[i];
            uint16_t level = (uint32_t)prev_pm * max_level / 1000;   // 0–255
            g = (level * color[0]) >> 8;
            r = (level * color[1]) >> 8;
            b = (level * color[2]) >> 8;
        }
        uint8_t *led = &leds[3 * i];
        if (led[0] != g || led[1] != r || led[2] != b) changed = true;
        led[0] = g; led[1] = r; led[2] = b;
    }
    if (changed) ws_show();                   // the strip is updated only on changes
    return changed;
}

/* ---------- Light sensor: ADC0 (A0), free-running conversion and interrupt ----------
   The sensor sees the LEDs' own PWM flicker: at 40 % brightness single samples vary
   between 123 and 741, and a series of 32 samples over 3.3 ms swung by ±40 units
   (measured 9.12.2026). That is why the ADC converts all the time, the interrupt sums the
   samples, and the control uses the mean over the whole 100 ms control interval (about 960 samples). */
static volatile uint32_t adc_sum = 0;     // sum of the samples since the previous read
static volatile uint16_t adc_count = 0;   // number of samples

ISR(ADC_vect) {
    adc_sum += ADC;                       // about 4 µs, at 9.6 kHz about 4 % of the CPU
    adc_count++;
}

static void adc_init(void) {
    ADMUX  = (1 << REFS0);                // reference AVcc, channel ADC0
    ADCSRB = 0;                           // ADTS2:0 = 000: free running
    DIDR0  = (1 << ADC0D);                // A0's digital input buffer off
    ADCSRA = (1 << ADEN) | (1 << ADATE) | (1 << ADIE)                // enable, auto
           | (1 << ADPS2) | (1 << ADPS1) | (1 << ADPS0);             // trigger, interrupt,
                                                                      // prescaler 128 -> 125 kHz
    ADCSRA |= (1 << ADSC);                // start the first conversion; the next ones start by themselves
}                                         // every 13 clock cycles: 125 kHz / 13 = 9.6 kHz

/* Mean since the previous call. The sum and the count are read and cleared atomically,
   so that the interrupt does not change them in between (a 32-bit read takes several instructions). */
static uint16_t read_light(void) {
    static uint16_t last = 0;
    uint32_t sum;
    uint16_t n;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        sum = adc_sum;
        n = adc_count;
        adc_sum = 0;
        adc_count = 0;
    }
    if (n) last = (uint16_t)((sum + n / 2) / n);
    return last;
}

/* ---------- Commands from the dashboard ---------- */
static void handle_command(const char *line) {
    if (line[1] != ',') return;
    long v = atol(line + 2);
    switch (line[0]) {
    case 'T': if (v >= 0 && v <= 1023) lamp.target = (uint16_t)v; break;
    case 'H': if (v >= 1 && v <= 3600) lamp.hold_ms = (uint32_t)v * 1000UL; break;
    case 'K': if (v >= 1 && v <= 50) lamp.ki = (uint8_t)v; break;
    case 'W': if (v >= 0 && v <= 600) lamp.warn_ms = (uint32_t)v * 1000UL; break;
    case 'D': diag_on = (v != 0); diag_reset(ticks_now()); break;
    }
}

static void read_serial(void) {
    static char buf[16];
    static uint8_t len = 0;
    while (Serial.available()) {
        char c = Serial.read();
        if (c == '\n' || c == '\r') {
            if (len > 0) {
                buf[len] = '\0';
                handle_command(buf);
                len = 0;
            }
        } else if (len < sizeof buf - 1) {
            buf[len++] = c;
        } else {
            len = 0;                          // line too long: discarded
        }
    }
}

static void send_telemetry(void) {
    long mv = -1, ma = -1, mw = -1;
    if (ina_ok) {
        mv = lround(ina219.getBusVoltage_V() * 1000);
        ma = lround(ina219.getCurrent_mA());
        mw = lround(ina219.getPower_mW());
    }
    static uint8_t seq = 0;                   // line number: gaps show lost lines
    long fields[] = { last_pir, lamp_light(&lamp), (display_pm + 5) / 10, lamp.target,
                      lamp.state, mv, ma, mw, seq++ };
    char line[72];                            // 9 fields × at most 7 characters + "*HH"
    char *p = line;
    for (uint8_t i = 0; i < sizeof fields / sizeof fields[0]; i++) {
        if (i) *p++ = ',';
        ltoa(fields[i], p, 10);
        p += strlen(p);
    }
    frame_close(line);                        // appends "*HH"
    Serial.println(line);
}

void setup() {
    Serial.begin(9600);
    DDRD |= (1 << PD6);                       // strip data as output
    PORTD &= ~(1 << PD6);
    DDRD |= (1 << MOTION_MARK_PIN);           // motion marker D7 as output
    PORTD &= ~(1 << MOTION_MARK_PIN);
    DDRB |= (1 << TICK_MARK_PIN);             // tick marker D8 as output
    adc_init();

    Wire.begin();
    Wire.setWireTimeout(25000, true);         // I2C does not hang if the INA219 is missing
    ina_ok = ina219.begin();
    Wire.setWireTimeout(25000, true);

    max_level = compute_max_level();
    timer1_init();
    pir_init();
    lamp_init(&lamp, ticks_now() * TICK_MS);
    ws_show();                                // all LEDs off

    Serial.print(F("V,"));                    // build time: the dashboard shows which version is on the board
    Serial.print(F(__DATE__));
    Serial.print(' ');
    Serial.println(F(__TIME__));
}

/* The main loop advances in Timer1 ticks. Times are computed as tick differences with unsigned
   arithmetic. lamp_logic.h uses milliseconds: now = ticks × 10 ms. The value
   wraps around about every 49.7 days like millis(), but the differences stay
   correct, because lamp_logic.h only compares differences of times. */
void loop() {
    static uint32_t last_tick = 0, last_control = 0, last_frame = 0, last_send = 0;
    read_serial();

    uint32_t t = ticks_now();
    if (t == last_tick) return;               // no new tick: nothing to do
    uint32_t work_start = steps_now();
    if (t - last_tick > 1) diag_late++;       // a tick in between was not handled in time
    last_tick = t;
    uint32_t now = t * TICK_MS;
    uint32_t latency = work_start - t * STEPS_PER_TICK;
    if (latency > diag_lat_max) diag_lat_max = latency;

    // PIR: the interrupt has recorded the start of motion, and it is handled right on this tick.
    // The flag is read and cleared in the same atomic block, so that a new edge is not lost in between.
    uint8_t rose;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        rose = pir_rose;
        pir_rose = 0;
        last_pir = pir_level;
    }
    if (rose) {
        lamp_motion(&lamp, now);              // wake-up or hold time reset immediately
        render(now);
        PORTD |= (1 << MOTION_MARK_PIN);
    }
    if (!last_pir) PORTD &= ~(1 << MOTION_MARK_PIN);

    if (t - last_control >= CONTROL_TICKS) {
        last_control = t;
        lamp_step(&lamp, now, last_pir, read_light());
        render(now);
    }
    if ((lamp.state == LAMP_GOODBYE || lamp.state == LAMP_WELCOME) && t - last_frame >= FRAME_TICKS) {
        last_frame = t;
        render(now);                          // the animation advances 50 times a second
    }
    if (t - last_send >= SEND_TICKS) {
        last_send = t;
        send_telemetry();
    }
    if (diag_on) {
        diag_busy += steps_now() - work_start;
        if (t - diag_window >= DIAG_TICKS) {
            send_diag(t);
            diag_reset(t);
        }
    }
}
