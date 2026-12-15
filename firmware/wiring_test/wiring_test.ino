/*
 * Wiring test: goes through the lux lamp's parts one at a time and tells which ones work and
 * are wired correctly. Run it from the PC with  python wiring_test.py  (uploads this
 * sketch, shows the results and restores the lux lamp firmware), or upload the sketch yourself
 * and open the serial monitor at 9600 baud.
 *
 * The wiring is the same as in the lux lamp (firmware/lux_lamp/lux_lamp.ino):
 *   Grove PIR    SIG -> D2           Grove Light  SIG -> A0
 *   LED strip    DIN -> 330 ohm -> D6
 *   INA219       VCC -> 5V, GND -> GND, SDA -> A4, SCL -> A5
 *                VIN+ <- VBUS of the USB breakout, VIN- -> LED strip +5V
 *   The GND of all parts connected together (Arduino, USB breakout, strip, INA219).
 *
 * Tests in order (each one gives the line  RESULT,<test>,<state>,<explanation>):
 *   i2c           A4/A5 are not shorted, and the INA219 (0x40) is found on the bus
 *   voltage       the strip's supply voltage (INA219 VIN-) is 4.5–5.5 V
 *   stability     the voltage does not drop out during two seconds (loose contact)
 *   idle_current  the strip draws idle current, i.e. +5V and GND are in the circuit
 *   data          the first 5 LEDs light up from the data: the current grows as expected (D6, 330 ohm, DIN)
 *   leds          every LED lights up on its own: finds the point where the data breaks
 *   resistance    the resistance of the supply wires and connections under load
 *   light_sensor  A0 is not floating, and the sensor sees the strip's light
 *   pir           D2 goes high within 30 s (wave your hand in front of the PIR)
 * The state is OK, FAIL, WARN or SKIP (skipped because an earlier test failed).
 * Finally the line  DONE,<ok>,<fail>,<warn>,<skip>. The command R runs the tests again.
 *
 * This is a test tool, so it uses the Arduino functions (delay, millis, Serial).
 * The strip's WS2812 driver and the ADC reading are the same as in the lux lamp. The texts are
 * printed with the F() macro straight from flash memory, because the Uno's 2 kB of RAM is not
 * enough for them.
 */
#include <Wire.h>
#include <Adafruit_INA219.h>

#define NUM_LEDS        35      // same as in the lux lamp: the strip has been cut to 35 LEDs
#define INA_ADDR        0x40
#define DATA_LEDS       5       // in the data test this many first LEDs are fully white
#define LIGHT_LEVEL     60      // white level (0–255) in the light sensor test
#define MA_PER_LED      55      // current of one fully white LED (measured 50–64 mA, 5.1 V)
#define PIR_WAIT_MS     30000UL // how long the PIR test waits for motion

// The Arduino IDE writes the function prototypes before the first function, so
// the struct used as a return type is defined before all functions.
struct Power { float v; float ma; };   // voltage (V) and current (mA)

#define PF(s) Serial.print(F(s))
#define P(...) Serial.print(__VA_ARGS__)

Adafruit_INA219 ina219(INA_ADDR);
static uint8_t leds[NUM_LEDS * 3];   // G, R, B
static uint8_t n_ok, n_fail, n_warn, n_skip;
static bool ina_ok;

/* ---------- Output: RESULT,<test>,<state>,<explanation> ---------- */
static void result(const __FlashStringHelper *test, const __FlashStringHelper *state) {
    const char *s = (const char *)state;
    if (!strcmp_P("OK", s)) n_ok++;
    else if (!strcmp_P("FAIL", s)) n_fail++;
    else if (!strcmp_P("WARN", s)) n_warn++;
    else n_skip++;
    PF("RESULT,"); P(test); P(','); P(state); P(',');
}
#define OK(t)    result(F(t), F("OK"))
#define FAIL(t)  result(F(t), F("FAIL"))
#define WARN(t)  result(F(t), F("WARN"))
#define SKIP(t)  result(F(t), F("SKIP"))
#define END()    Serial.println()

/* ---------- LED strip: WS2812 protocol, data D6 (PD6), 16 MHz ---------- */
static void ws_show(void) {
    uint8_t hi = PORTD | (1 << PD6);
    uint8_t lo = PORTD & ~(1 << PD6);
    uint8_t sreg = SREG;
    cli();
    for (uint16_t i = 0; i < sizeof leds; i++) {
        uint8_t b = leds[i], n = 8;
        asm volatile(
            "1: out %[port], %[hi]  \n\t"
            "   nop \n\t nop \n\t nop \n\t nop \n\t"
            "   sbrs %[b], 7        \n\t"
            "   out %[port], %[lo]  \n\t"
            "   nop \n\t nop \n\t nop \n\t nop \n\t nop \n\t nop \n\t"
            "   out %[port], %[lo]  \n\t"
            "   nop \n\t nop \n\t nop \n\t nop \n\t"
            "   lsl %[b]            \n\t"
            "   dec %[n]            \n\t"
            "   brne 1b             \n\t"
            : [b] "+r" (b), [n] "+r" (n)
            : [port] "I" (_SFR_IO_ADDR(PORTD)), [hi] "r" (hi), [lo] "r" (lo));
    }
    SREG = sreg;
    delayMicroseconds(300);
}

/* All LEDs white at level (0 = dark). */
static void strip_all(uint8_t level) {
    memset(leds, level, sizeof leds);
    ws_show();
}

/* Only LED i white at level. */
static void strip_one(uint16_t i, uint8_t level) {
    memset(leds, 0, sizeof leds);
    memset(&leds[3 * i], level, 3);
    ws_show();
}

/* ---------- INA219: averaged, because the LEDs flicker with their own PWM ---------- */
static Power measure(void) {
    Power p = {0, 0};
    for (uint8_t i = 0; i < 25; i++) {
        p.v += ina219.getBusVoltage_V();
        p.ma += ina219.getCurrent_mA();
        delay(8);
    }
    p.v /= 25;
    p.ma /= 25;
    return p;
}

/* ---------- ADC0 (A0) ---------- */
static uint16_t read_light(void) {
    ADMUX = (1 << REFS0);                                               // AVcc, ADC0
    ADCSRA = (1 << ADEN) | (1 << ADPS2) | (1 << ADPS1) | (1 << ADPS0);
    uint32_t sum = 0;
    for (uint8_t i = 0; i < 32; i++) {
        ADCSRA |= (1 << ADSC);
        while (ADCSRA & (1 << ADSC)) ;
        sum += ADC;
    }
    return sum / 32;
}

static void print_hex(uint8_t a) {
    PF("0x"); if (a < 16) P('0'); Serial.print(a, HEX);
}

/* ---------- Tests ---------- */
static void test_i2c(void) {
    // Before Wire.begin(): at rest the I2C lines are high. The internal pull-up is enough
    // for this check, and a line that is low means a short circuit or a stuck device.
    ina_ok = false;
    DDRC &= ~((1 << PC4) | (1 << PC5));
    PORTC |= (1 << PC4) | (1 << PC5);
    delay(5);
    bool sda = PINC & (1 << PC4), scl = PINC & (1 << PC5);
    if (!sda || !scl) {
        FAIL("i2c");
        if (!sda && !scl) PF("SDA (A4) and SCL (A5) are");
        else if (!sda) PF("SDA (A4) is");
        else PF("SCL (A5) is");
        PF(" low. The most common cause: the INA219 is missing VCC or GND, so the module's pull-up resistors "
           "pull the line down. Otherwise a short to GND or the SDA/SCL wires in the wrong pins");
        END();
        return;
    }
    Wire.begin();
    Wire.setWireTimeout(25000, true);
    uint8_t found[8], n_found = 0;
    bool has_ina = false;
    int8_t other_ina = -1;
    for (uint8_t a = 0x08; a < 0x78; a++) {
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0) {
            if (n_found < sizeof found) found[n_found++] = a;
            if (a == INA_ADDR) has_ina = true;
            else if (a >= 0x40 && a <= 0x4F) other_ina = a;
        }
    }
    if (has_ina && (ina_ok = ina219.begin())) {
        OK("i2c"); PF("INA219 responds at address 0x40");
    } else if (has_ina) {
        FAIL("i2c"); PF("0x40 acknowledges, but the INA219 does not initialise");
    } else if (other_ina >= 0) {
        FAIL("i2c"); PF("INA219 found at address "); print_hex(other_ina);
        PF(", but the firmware expects 0x40: remove the A0/A1 address jumpers");
    } else if (n_found) {
        FAIL("i2c"); PF("INA219 does not respond at address 0x40");
    } else {
        FAIL("i2c");
        PF("no devices found on the bus: check the INA219's VCC -> 5V, GND, SDA -> A4 and SCL -> A5 (are they crossed?)");
    }
    if (n_found) {
        PF(" (on the bus:");
        for (uint8_t i = 0; i < n_found; i++) { P(' '); print_hex(found[i]); }
        P(')');
    }
    END();
}

static Power idle;   // strip dark: the baseline for the data and resistance tests

static bool test_voltage(void) {
    if (!ina_ok) { SKIP("voltage"); PF("the INA219 does not respond, so the voltage cannot be measured"); END(); return false; }
    strip_all(0);
    delay(100);
    idle = measure();
    bool ok = true;
    if (idle.v < 0.5) {
        FAIL("voltage"); P(idle.v); PF(" V: no voltage reaches the strip. Is the USB breakout on a charger and VBUS -> INA219 VIN+ connected?");
        ok = false;
    } else if (idle.v < 4.0) {
        FAIL("voltage"); P(idle.v); PF(" V: too low. Bad contact in the VBUS -> VIN+ -> VIN- -> strip +5V chain or a weak charger");
        ok = false;
    } else if (idle.v < 4.5 || idle.v > 5.5) {
        WARN("voltage"); P(idle.v); PF(" V: expected 4.5–5.5 V");
    } else {
        OK("voltage"); P(idle.v); PF(" V");
    }
    END();
    return ok;
}

static void test_stability(bool powered) {
    if (!ina_ok) { SKIP("stability"); PF("the INA219 does not respond"); END(); return; }
    if (!powered) { SKIP("stability"); PF("the strip has no voltage"); END(); return; }
    float vmin = 99, vmax = 0;
    uint8_t drops = 0;
    for (uint8_t i = 0; i < 100; i++) {           // 2 s, a sample every 20 ms
        float v = ina219.getBusVoltage_V();
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
        if (v < 0.5) drops++;
        delay(20);
    }
    if (vmax - vmin > 0.5) FAIL("stability");
    else if (vmax - vmin > 0.15) WARN("stability");
    else OK("stability");
    P(vmin); PF("–"); P(vmax); PF(" V during two seconds");
    if (drops) { PF(", dropouts "); P(drops); PF(" / 100"); }
    if (vmax - vmin > 0.5)
        PF(": the voltage drops out. A loose wire or breadboard contact on the supply side (VBUS, VIN+, VIN-, strip +5V or GND)");
    else if (vmax - vmin > 0.15)
        PF(": the voltage fluctuates, check the contacts of the supply wires");
    END();
}

static bool test_idle_current(void) {
    bool ok = true;
    if (idle.ma < -5) {
        FAIL("idle_current"); P(idle.ma); PF(" mA: the current is negative, i.e. the INA219's VIN+ and VIN- are swapped");
        ok = false;
    } else if (idle.ma < 5) {
        FAIL("idle_current"); P(idle.ma); PF(" mA (voltage "); P(idle.v);
        PF(" V): the strip is not in the circuit. Check the strip's GND to the common ground and the strip's +5V -> INA219 VIN-");
        ok = false;
    } else if (idle.ma > 150) {
        WARN("idle_current"); P(idle.ma);
        PF(" mA: the dark strip's current is high. Were the LEDs left on (data?) or is there a short circuit?");
    } else {
        OK("idle_current"); P(idle.ma); PF(" mA when dark (WS2812 idle current, about 1 mA/LED)");
    }
    END();
    return ok;
}

static Power lit;    // the first DATA_LEDS LEDs fully white

/* The first DATA_LEDS LEDs to full white. At full level the LEDs do not flicker
   with their own PWM, so the INA219's single samples are correct.
   At a dim level (e.g. 20/255) the samples fall between the PWM pulses, and in
   testing the measured current was only about half of the real one. */
static void strip_first(uint8_t n) {
    memset(leds, 0, sizeof leds);
    memset(leds, 255, 3 * n);
    ws_show();
}

static bool test_data(bool in_circuit) {
    float expected = (float)DATA_LEDS * MA_PER_LED;
    strip_first(DATA_LEDS);
    delay(150);
    if (!in_circuit) {
        delay(1500);
        strip_all(0);
        SKIP("data");
        if (ina_ok) PF("the strip is not in the circuit, so the data cannot be tested");
        else PF("the INA219 does not respond: see whether the strip flashed white");
        END();
        return false;
    }
    lit = measure();
    strip_all(0);
    float delta = lit.ma - idle.ma;
    bool ok = true;
    if (delta < 0.25 * expected) { FAIL("data"); ok = false; }
    else if (delta < 0.6 * expected) WARN("data");
    else OK("data");
    PF("current grew by "); P(delta, 0); PF(" mA, expected about "); P(expected, 0); PF(" mA");
    if (delta < 0.25 * expected)
        PF(": the strip does not light up. Check DIN -> 330 ohm -> D6, that the wire is at the strip's input end "
           "(the arrows point away) and that the strip's GND is common with the Arduino");
    else if (delta < 0.6 * expected)
        PF(": some of the first LEDs do not light up, or the voltage sags under load");
    END();
    return ok;
}

/* Lights the LEDs one at a time to full white and measures whether the current grows.
   This finds the point where the data breaks (a broken LED, solder joint or cut strip),
   or a single LED that does not light up but passes the data on. */
static void test_leds(bool data_ok) {
    if (!data_ok) { SKIP("leds"); PF("the data test did not pass"); END(); return; }
    uint8_t lit_mask[(NUM_LEDS + 7) / 8] = {0};
    uint8_t n_lit = 0;
    int16_t last_lit = -1;
    float min_delta = 1e9, max_delta = 0;
    PF("INFO,Current increase (mA) when only LED n is lit white:");
    for (uint8_t i = 0; i < NUM_LEDS; i++) {
        strip_one(i, 255);
        delay(30);
        float ma = 0;
        for (uint8_t s = 0; s < 6; s++) { ma += ina219.getCurrent_mA(); delay(5); }
        float delta = ma / 6 - idle.ma;
        P(' '); P(i + 1); P(':'); P(delta, 0);
        if (delta > 15) {
            lit_mask[i / 8] |= 1 << (i % 8);
            n_lit++;
            last_lit = i;
            if (delta < min_delta) min_delta = delta;
            if (delta > max_delta) max_delta = delta;
        }
    }
    strip_all(0);
    END();
    if (n_lit == NUM_LEDS) {
        OK("leds"); PF("all "); P(NUM_LEDS); PF(" LEDs light up (one LED white +");
        P(min_delta, 0); P('-'); P(max_delta, 0); PF(" mA): the data passes through the whole strip");
    } else if (n_lit == last_lit + 1) {
        FAIL("leds");
        if (n_lit == 0) PF("not a single LED lights up on its own");
        else {
            PF("LEDs 1–"); P(n_lit); PF(" draw current through the INA219, LEDs "); P(n_lit + 1);
            PF("–"); P(NUM_LEDS); PF(" do not. Count the strip's LEDs: if there are "); P(n_lit);
            PF(", set NUM_LEDS = "); P(n_lit); PF(". If LEDs "); P(n_lit + 1);
            PF("– still light up, they get their power past the INA219 (e.g. a second +5V wire at the "
               "far end of the strip), and the INA219 does not measure the power of the whole strip. Otherwise the data breaks at LED "); P(n_lit + 1);
            PF(" (a broken LED, solder joint or a folded strip)");
        }
    } else {
        WARN("leds"); PF("these LEDs do not light up, but the data passes them (LED broken):");
        for (uint8_t i = 0; i < NUM_LEDS; i++)
            if (!(lit_mask[i / 8] & (1 << (i % 8)))) { P(' '); P(i + 1); }
    }
    END();
}

static void test_resistance(bool data_ok) {
    if (!data_ok) { SKIP("resistance"); PF("the data test did not pass"); END(); return; }
    float di = (lit.ma - idle.ma) / 1000.0;
    float r = (idle.v - lit.v) / di;               // ohms: supply wires, connections and the shunt
    if (r > 0.5) WARN("resistance"); else OK("resistance");
    P(r * 1000, 0); PF(" mohm: "); P(idle.v - lit.v); PF(" V drop at "); P(di * 1000, 0);
    PF(" mA, estimated "); P(r * 0.6); PF(" V at full current (600 mA)");
    if (r > 0.5)
        PF(". Too much resistance: take the strip's +5V and GND with short wires straight to the INA219's "
           "screw terminal and the common ground, not through the breadboard rail");
    END();
}

/* One ADC conversion right after A0 has briefly been driven to level high.
   A floating input remembers the level (pin capacitance), but the sensor's output restores
   its own voltage within microseconds. The Grove Light Sensor's output is an op-amp
   that withstands a 100 µs short circuit. */
static uint16_t read_after_forcing(bool high) {
    if (high) PORTC |= (1 << PC0); else PORTC &= ~(1 << PC0);
    DDRC |= (1 << PC0);
    delayMicroseconds(100);
    DDRC &= ~(1 << PC0);
    PORTC &= ~(1 << PC0);                          // no pull-up
    ADMUX = (1 << REFS0);
    ADCSRA = (1 << ADEN) | (1 << ADPS2) | (1 << ADPS1) | (1 << ADPS0);
    ADCSRA |= (1 << ADSC);
    while (ADCSRA & (1 << ADSC)) ;
    return ADC;
}

static void test_light(bool data_ok) {
    uint16_t dark = read_light();
    uint16_t after_low = read_after_forcing(false);
    uint16_t after_high = read_after_forcing(true);
    delay(5);
    if (after_low < 60 && after_high > 960) {
        FAIL("light_sensor"); PF("A0 is floating: the reading follows where the pin was last driven ("); P(after_low);
        PF(" / "); P(after_high); PF("). The sensor's SIG (yellow) is not on A0 or the sensor is missing VCC/GND");
        END();
        return;
    }
    if (!data_ok) {
        if (dark < 5 || dark > 1000) WARN("light_sensor"); else OK("light_sensor");
        PF("reading "); P(dark);
        if (dark < 5) PF(": almost zero. Is the sensor's VCC connected, or is the room dark?");
        else if (dark > 1000) PF(": almost maximum. Is the sensor in bright light, or is SIG shorted to 5V?");
        else PF(". The strip could not be lit, so detecting light was not tested");
        END();
        return;
    }
    strip_all(LIGHT_LEVEL);
    delay(200);
    uint16_t bright = read_light();
    strip_all(0);
    if (bright > dark + 15) OK("light_sensor"); else WARN("light_sensor");
    PF("reading with the strip dark "); P(dark); PF(", lit "); P(bright);
    if (bright > dark + 15) PF(": the sensor sees the strip's light");
    else if (dark < 5) PF(": the reading does not change and is almost zero. Is the sensor's VCC (red) connected?");
    else PF(": the sensor does not see the strip's light, so the control does not work. Turn the sensor towards the strip");
    END();
}

static void test_pir(void) {
    DDRD &= ~(1 << PD2);
    PORTD &= ~(1 << PD2);                          // as in the lux lamp: no pull-up
    PF("ASK,pir,"); Serial.println(PIR_WAIT_MS / 1000);
    // The PIR works if D2 goes high at any point. If a person is already in front of the
    // sensor, D2 is high right at the start and can fall without a new rise; that is also a
    // working sensor (an earlier version wrongly reported it as a fault).
    bool start_high = PIND & (1 << PD2);
    bool saw_low = !start_high, rose = false;
    uint8_t prev = start_high;
    uint32_t t0 = millis(), t_rise = 0;
    while (millis() - t0 < PIR_WAIT_MS) {
        uint8_t now = (PIND & (1 << PD2)) ? 1 : 0;
        if (!now) saw_low = true;
        if (now && !prev) { rose = true; t_rise = millis() - t0; break; }
        if (start_high && saw_low) break;          // high at the start and then fell: the sensor works
        prev = now;
        delay(5);
    }
    if (rose) {
        OK("pir"); PF("motion detected at "); P(t_rise / 1000.0, 1); PF(" s");
    } else if (start_high && saw_low) {
        OK("pir"); PF("D2 was high at the start of the test (motion detected before the request) and then fell");
    } else if (start_high) {
        WARN("pir"); PF("D2 stayed high the whole time: the sensor sees continuous motion, or SIG is shorted to 5V");
    } else {
        FAIL("pir"); PF("D2 did not rise once in "); P(PIR_WAIT_MS / 1000);
        PF(" s. If you waved your hand in front of the sensor, check SIG (yellow) -> D2, VCC and GND. "
           "The sensor needs about 30 s to warm up after power is connected");
    }
    END();
}

static void run_tests(void) {
    n_ok = n_fail = n_warn = n_skip = 0;
    strip_all(0);                                  // the strip may still show the previous firmware's image
    PF("INFO,Wiring test starts ("); P(NUM_LEDS); PF(" LEDs)"); END();
    test_i2c();
    bool powered = test_voltage();
    test_stability(powered);
    bool in_circuit = false;
    if (powered) in_circuit = test_idle_current();
    else if (ina_ok) { SKIP("idle_current"); PF("the strip has no voltage"); END(); }
    else { SKIP("idle_current"); PF("the INA219 does not respond"); END(); }
    bool data_ok = test_data(in_circuit);
    test_leds(data_ok);
    test_resistance(data_ok);
    test_light(data_ok);
    test_pir();
    strip_all(0);
    PF("DONE,"); P(n_ok); P(','); P(n_fail); P(','); P(n_warn); P(','); P(n_skip); END();
}

void setup() {
    Serial.begin(9600);
    DDRD |= (1 << PD6);
    PORTD &= ~(1 << PD6);
    delay(1500);                                   // gives the PC time to open the port
    run_tests();
}

void loop() {
    if (Serial.available() && Serial.read() == 'R') run_tests();
}
