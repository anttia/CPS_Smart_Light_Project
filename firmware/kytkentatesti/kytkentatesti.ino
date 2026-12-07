/*
 * Kytkentätesti: käy luxlampun osat läpi yksi kerrallaan ja kertoo, mitkä toimivat ja
 * ovat kytketty oikein. Aja PC:ltä komennolla  python kytkentatesti.py  (lataa tämän
 * sketsin, näyttää tulokset ja palauttaa luxlampun firmwaren), tai lataa sketsi itse ja
 * avaa sarjamonitori nopeudella 9600.
 *
 * Kytkennät ovat samat kuin luxlampussa (firmware/luxlamppu/luxlamppu.ino):
 *   Grove PIR    SIG -> D2           Grove Light  SIG -> A0
 *   LED-nauha    DIN -> 330 ohm -> D6
 *   INA219       VCC -> 5V, GND -> GND, SDA -> A4, SCL -> A5
 *                VIN+ <- USB-breakoutin VBUS, VIN- -> LED-nauhan +5V
 *   Kaikkien osien GND yhteen (Arduino, USB-breakout, nauha, INA219).
 *
 * Testit järjestyksessä (jokaisesta tulee rivi  TULOS,<testi>,<tila>,<selitys>):
 *   i2c          A4/A5 eivät ole oikosulussa, ja väylältä löytyy INA219 (0x40)
 *   jannite      nauhan syöttöjännite (INA219 VIN-) on 4,5–5,5 V
 *   vakaus       jännite ei katkeile kahden sekunnin aikana (löysä kontakti)
 *   lepovirta    nauha ottaa lepovirtaa, eli +5V ja GND ovat virtapiirissä
 *   data         5 ensimmäistä LEDiä syttyvät datasta: virta kasvaa odotetusti (D6, 330 ohm, DIN)
 *   ledit        jokainen LED syttyy yksin: löytää kohdan, jossa data katkeaa
 *   resistanssi  syöttöjohtojen ja liitosten resistanssi kuormalla
 *   valoanturi   A0 ei kellu, ja anturi näkee nauhan valon
 *   pir          D2 käy ylhäällä 30 s:n aikana (heiluta kättä PIR:n edessä)
 * Tila on OK, VIKA, VAROITUS tai OHI (ohitettu, koska edellinen testi epäonnistui).
 * Lopuksi rivi  VALMIS,<ok>,<vika>,<varoitus>,<ohi>. Komento R ajaa testit uudelleen.
 *
 * Tämä on testityökalu, joten se käyttää Arduinon funktioita (delay, millis, Serial).
 * Nauhan WS2812-ajuri ja ADC-luku ovat samat kuin luxlampussa. Tekstit tulostetaan
 * F()-makrolla suoraan flash-muistista, koska Unon 2 kt:n RAM ei riitä niille.
 */
#include <Wire.h>
#include <Adafruit_INA219.h>

#define NUM_LEDS        35      // sama kuin luxlampussa: nauha on leikattu 35 LEDin mittaiseksi
#define INA_ADDR        0x40
#define DATA_LEDS       5       // datatestissä näin monta ensimmäistä LEDiä täysin valkoisena
#define LIGHT_LEVEL     60      // valkoisen taso (0–255) valoanturin testissä
#define MA_PER_LED      55      // yhden LEDin virta täysin valkoisena (mitattu 50–64 mA, 5,1 V)
#define PIR_WAIT_MS     30000UL // kuinka kauan PIR-testi odottaa liikettä

// Arduino IDE kirjoittaa funktioiden esittelyt ensimmäisen funktion eteen, joten
// paluutyyppinä käytetty rakenne määritellään ennen kaikkia funktioita.
struct Power { float v; float ma; };   // jännite (V) ja virta (mA)

#define PF(s) Serial.print(F(s))
#define P(...) Serial.print(__VA_ARGS__)

Adafruit_INA219 ina219(INA_ADDR);
static uint8_t leds[NUM_LEDS * 3];   // G, R, B
static uint8_t n_ok, n_fail, n_warn, n_skip;
static bool ina_ok;

/* ---------- Tulostus: TULOS,<testi>,<tila>,<selitys> ---------- */
static void result(const __FlashStringHelper *test, const __FlashStringHelper *state) {
    const char *s = (const char *)state;
    if (!strcmp_P("OK", s)) n_ok++;
    else if (!strcmp_P("VIKA", s)) n_fail++;
    else if (!strcmp_P("VAROITUS", s)) n_warn++;
    else n_skip++;
    PF("TULOS,"); P(test); P(','); P(state); P(',');
}
#define OK(t)    result(F(t), F("OK"))
#define FAIL(t)  result(F(t), F("VIKA"))
#define WARN(t)  result(F(t), F("VAROITUS"))
#define SKIP(t)  result(F(t), F("OHI"))
#define END()    Serial.println()

/* ---------- LED-nauha: WS2812-protokolla, data D6 (PD6), 16 MHz ---------- */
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

/* Kaikki LEDit valkoisiksi tasolla level (0 = pimeä). */
static void strip_all(uint8_t level) {
    memset(leds, level, sizeof leds);
    ws_show();
}

/* Vain LED i valkoiseksi tasolla level. */
static void strip_one(uint16_t i, uint8_t level) {
    memset(leds, 0, sizeof leds);
    memset(&leds[3 * i], level, 3);
    ws_show();
}

/* ---------- INA219: keskiarvo, koska LEDit välkkyvät omalla PWM:llään ---------- */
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

/* ---------- Testit ---------- */
static void test_i2c(void) {
    // Ennen Wire.begin(): levossa I2C-linjat ovat ylhäällä. Sisäinen ylösveto riittää
    // tähän tarkistukseen, ja alhaalla oleva linja tarkoittaa oikosulkua tai jumissa
    // olevaa laitetta.
    ina_ok = false;
    DDRC &= ~((1 << PC4) | (1 << PC5));
    PORTC |= (1 << PC4) | (1 << PC5);
    delay(5);
    bool sda = PINC & (1 << PC4), scl = PINC & (1 << PC5);
    if (!sda || !scl) {
        FAIL("i2c");
        if (!sda && !scl) PF("SDA (A4) ja SCL (A5) ovat");
        else if (!sda) PF("SDA (A4) on");
        else PF("SCL (A5) on");
        PF(" alhaalla. Yleisin syy: INA219:ltä puuttuu VCC tai GND, jolloin moduulin ylösvetovastukset "
           "vetävät linjan alas. Muuten oikosulku GND:hen tai SDA/SCL-johdot väärissä pinneissä");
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
        OK("i2c"); PF("INA219 vastaa osoitteessa 0x40");
    } else if (has_ina) {
        FAIL("i2c"); PF("0x40 kuittaa, mutta INA219 ei alustu");
    } else if (other_ina >= 0) {
        FAIL("i2c"); PF("INA219 löytyi osoitteesta "); print_hex(other_ina);
        PF(", mutta firmware odottaa 0x40: poista A0/A1-osoitesiltaukset");
    } else if (n_found) {
        FAIL("i2c"); PF("INA219 ei vastaa osoitteessa 0x40");
    } else {
        FAIL("i2c");
        PF("väylältä ei löydy laitteita: tarkista INA219:n VCC -> 5V, GND, SDA -> A4 ja SCL -> A5 (ovatko ristissä?)");
    }
    if (n_found) {
        PF(" (väylällä:");
        for (uint8_t i = 0; i < n_found; i++) { P(' '); print_hex(found[i]); }
        P(')');
    }
    END();
}

static Power idle;   // nauha pimeänä: lähtötaso data- ja resistanssitestille

static bool test_voltage(void) {
    if (!ina_ok) { SKIP("jannite"); PF("INA219 ei vastaa, joten jännitettä ei voi mitata"); END(); return false; }
    strip_all(0);
    delay(100);
    idle = measure();
    bool ok = true;
    if (idle.v < 0.5) {
        FAIL("jannite"); P(idle.v); PF(" V: nauhalle ei tule jännitettä. Onko USB-breakout laturissa ja VBUS -> INA219 VIN+ kytketty?");
        ok = false;
    } else if (idle.v < 4.0) {
        FAIL("jannite"); P(idle.v); PF(" V: liian matala. Huono kontakti VBUS -> VIN+ -> VIN- -> nauhan +5V -ketjussa tai heikko laturi");
        ok = false;
    } else if (idle.v < 4.5 || idle.v > 5.5) {
        WARN("jannite"); P(idle.v); PF(" V: odotettu 4,5–5,5 V");
    } else {
        OK("jannite"); P(idle.v); PF(" V");
    }
    END();
    return ok;
}

static void test_stability(bool powered) {
    if (!ina_ok) { SKIP("vakaus"); PF("INA219 ei vastaa"); END(); return; }
    if (!powered) { SKIP("vakaus"); PF("nauhalla ei ole jännitettä"); END(); return; }
    float vmin = 99, vmax = 0;
    uint8_t drops = 0;
    for (uint8_t i = 0; i < 100; i++) {           // 2 s, näyte 20 ms:n välein
        float v = ina219.getBusVoltage_V();
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
        if (v < 0.5) drops++;
        delay(20);
    }
    if (vmax - vmin > 0.5) FAIL("vakaus");
    else if (vmax - vmin > 0.15) WARN("vakaus");
    else OK("vakaus");
    P(vmin); PF("–"); P(vmax); PF(" V kahden sekunnin aikana");
    if (drops) { PF(", katkoja "); P(drops); PF(" / 100"); }
    if (vmax - vmin > 0.5)
        PF(": jännite katkeilee. Löysä johto tai breadboardin kontakti syöttöpuolella (VBUS, VIN+, VIN-, nauhan +5V tai GND)");
    else if (vmax - vmin > 0.15)
        PF(": jännite heiluu, tarkista syöttöjohtojen kontaktit");
    END();
}

static bool test_idle_current(void) {
    bool ok = true;
    if (idle.ma < -5) {
        FAIL("lepovirta"); P(idle.ma); PF(" mA: virta on negatiivinen, eli INA219:n VIN+ ja VIN- ovat ristissä");
        ok = false;
    } else if (idle.ma < 5) {
        FAIL("lepovirta"); P(idle.ma); PF(" mA (jännite "); P(idle.v);
        PF(" V): nauha ei ole virtapiirissä. Tarkista nauhan GND yhteiseen maahan ja nauhan +5V -> INA219 VIN-");
        ok = false;
    } else if (idle.ma > 150) {
        WARN("lepovirta"); P(idle.ma);
        PF(" mA: pimeän nauhan virta on suuri. Jäivätkö LEDit päälle (data?) tai onko oikosulkua?");
    } else {
        OK("lepovirta"); P(idle.ma); PF(" mA pimeänä (WS2812:n lepovirta, noin 1 mA/LED)");
    }
    END();
    return ok;
}

static Power lit;    // DATA_LEDS ensimmäistä LEDiä täysin valkoisina

/* Ensimmäiset DATA_LEDS LEDiä täyteen valkoiseen. Täydellä tasolla LEDit eivät
   välky omalla PWM:llään, joten INA219:n yksittäiset näytteet osuvat oikein.
   Himmeällä tasolla (esim. 20/255) näytteet osuvat PWM-pulssien väliin, ja
   mitattu virta jäi testissä noin puoleen todellisesta. */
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
        if (ina_ok) PF("nauha ei ole virtapiirissä, joten dataa ei voi testata");
        else PF("INA219 ei vastaa: katso, välähtikö nauha valkoisena");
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
    PF("virta kasvoi "); P(delta, 0); PF(" mA, odotettu noin "); P(expected, 0); PF(" mA");
    if (delta < 0.25 * expected)
        PF(": nauha ei syty. Tarkista DIN -> 330 ohm -> D6, että johto on nauhan sisääntulopäässä "
           "(nuolet osoittavat poispäin) ja että nauhan GND on yhteinen Arduinon kanssa");
    else if (delta < 0.6 * expected)
        PF(": osa ensimmäisistä LEDeistä ei syty, tai jännite notkahtaa kuormalla");
    END();
    return ok;
}

/* Sytyttää LEDit yksi kerrallaan täyteen valkoiseen ja mittaa, kasvaako virta.
   Näin löytyy kohta, jossa data katkeaa (rikkinäinen LED, juotos tai katkennut nauha),
   tai yksittäinen LED, joka ei syty mutta välittää datan eteenpäin. */
static void test_leds(bool data_ok) {
    if (!data_ok) { SKIP("ledit"); PF("datatesti ei mennyt läpi"); END(); return; }
    uint8_t lit_mask[(NUM_LEDS + 7) / 8] = {0};
    uint8_t n_lit = 0;
    int16_t last_lit = -1;
    float min_delta = 1e9, max_delta = 0;
    PF("INFO,Virran kasvu (mA), kun vain LED n palaa valkoisena:");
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
        OK("ledit"); PF("kaikki "); P(NUM_LEDS); PF(" LEDiä syttyvät (yksi LED valkoisena +");
        P(min_delta, 0); P('-'); P(max_delta, 0); PF(" mA): data kulkee koko nauhan läpi");
    } else if (n_lit == last_lit + 1) {
        FAIL("ledit");
        if (n_lit == 0) PF("yksikään LED ei syty yksin");
        else {
            PF("LEDit 1–"); P(n_lit); PF(" ottavat virtaa INA219:n kautta, LEDit "); P(n_lit + 1);
            PF("–"); P(NUM_LEDS); PF(" eivät. Laske nauhan LEDit: jos niitä on "); P(n_lit);
            PF(", aseta NUM_LEDS = "); P(n_lit); PF(". Jos LEDit "); P(n_lit + 1);
            PF("– palavat silti, ne saavat virtansa INA219:n ohi (esim. toinen +5V-johto nauhan "
               "loppupäässä), eikä INA219 mittaa koko nauhan tehoa. Muuten data katkeaa LEDin "); P(n_lit + 1);
            PF(" kohdalla (rikkinäinen LED, juotos tai taittunut nauha)");
        }
    } else {
        WARN("ledit"); PF("nämä LEDit eivät syty, mutta data kulkee niiden ohi (LED rikki):");
        for (uint8_t i = 0; i < NUM_LEDS; i++)
            if (!(lit_mask[i / 8] & (1 << (i % 8)))) { P(' '); P(i + 1); }
    }
    END();
}

static void test_resistance(bool data_ok) {
    if (!data_ok) { SKIP("resistanssi"); PF("datatesti ei mennyt läpi"); END(); return; }
    float di = (lit.ma - idle.ma) / 1000.0;
    float r = (idle.v - lit.v) / di;               // ohmia: syöttöjohdot, liitokset ja shuntti
    if (r > 0.5) WARN("resistanssi"); else OK("resistanssi");
    P(r * 1000, 0); PF(" mohm: "); P(idle.v - lit.v); PF(" V pudotus "); P(di * 1000, 0);
    PF(" mA:llä, arvio "); P(r * 0.6); PF(" V täydellä virralla (600 mA)");
    if (r > 0.5)
        PF(". Liikaa resistanssia: vie nauhan +5V ja GND lyhyillä johdoilla suoraan INA219:n "
           "ruuviliittimeen ja yhteiseen maahan, älä breadboardin kiskon kautta");
    END();
}

/* Yksi ADC-muunnos heti sen jälkeen, kun A0:aa on hetken ajettu tasoon high.
   Kelluva tulo muistaa tason (pinnin kapasitanssi), mutta anturin lähtö palauttaa
   oman jännitteensä mikrosekunneissa. Grove Light Sensorin lähtö on operaatiovahvistin,
   joka kestää 100 µs:n oikosulun. */
static uint16_t read_after_forcing(bool high) {
    if (high) PORTC |= (1 << PC0); else PORTC &= ~(1 << PC0);
    DDRC |= (1 << PC0);
    delayMicroseconds(100);
    DDRC &= ~(1 << PC0);
    PORTC &= ~(1 << PC0);                          // ei ylösvetoa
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
        FAIL("valoanturi"); PF("A0 kelluu: lukema seuraa sitä, mihin pinni viimeksi ajettiin ("); P(after_low);
        PF(" / "); P(after_high); PF("). Anturin SIG (keltainen) ei ole A0:ssa tai anturilta puuttuu VCC/GND");
        END();
        return;
    }
    if (!data_ok) {
        if (dark < 5 || dark > 1000) WARN("valoanturi"); else OK("valoanturi");
        PF("lukema "); P(dark);
        if (dark < 5) PF(": lähes nolla. Onko anturin VCC kytketty, vai onko huone pimeä?");
        else if (dark > 1000) PF(": lähes maksimi. Onko anturi kirkkaassa valossa, vai onko SIG oikosulussa 5V:hen?");
        else PF(". Nauhaa ei voitu sytyttää, joten valon havaitsemista ei testattu");
        END();
        return;
    }
    strip_all(LIGHT_LEVEL);
    delay(200);
    uint16_t bright = read_light();
    strip_all(0);
    if (bright > dark + 15) OK("valoanturi"); else WARN("valoanturi");
    PF("lukema pimeällä nauhalla "); P(dark); PF(", valaistulla "); P(bright);
    if (bright > dark + 15) PF(": anturi näkee nauhan valon");
    else if (dark < 5) PF(": lukema ei muutu ja on lähes nolla. Onko anturin VCC (punainen) kytketty?");
    else PF(": anturi ei näe nauhan valoa, joten säätö ei toimi. Käännä anturi nauhaa kohti");
    END();
}

static void test_pir(void) {
    DDRD &= ~(1 << PD2);
    PORTD &= ~(1 << PD2);                          // kuten luxlampussa: ei ylösvetoa
    PF("KYSY,pir,"); Serial.println(PIR_WAIT_MS / 1000);
    // PIR toimii, jos D2 käy ylhäällä missä vaiheessa tahansa. Jos ihminen on jo anturin
    // edessä, D2 on ylhäällä heti alussa ja voi laskea ilman uutta nousua; sekin on toimiva
    // anturi (aiempi versio raportoi sen virheellisesti viaksi).
    bool start_high = PIND & (1 << PD2);
    bool saw_low = !start_high, rose = false;
    uint8_t prev = start_high;
    uint32_t t0 = millis(), t_rise = 0;
    while (millis() - t0 < PIR_WAIT_MS) {
        uint8_t now = (PIND & (1 << PD2)) ? 1 : 0;
        if (!now) saw_low = true;
        if (now && !prev) { rose = true; t_rise = millis() - t0; break; }
        if (start_high && saw_low) break;          // ylhäällä alussa ja laski: anturi toimii
        prev = now;
        delay(5);
    }
    if (rose) {
        OK("pir"); PF("liike havaittu "); P(t_rise / 1000.0, 1); PF(" s:n kohdalla");
    } else if (start_high && saw_low) {
        OK("pir"); PF("D2 oli ylhäällä testin alussa (liike havaittu jo ennen pyyntöä) ja laski sitten");
    } else if (start_high) {
        WARN("pir"); PF("D2 pysyi ylhäällä koko ajan: anturi näkee jatkuvaa liikettä, tai SIG on oikosulussa 5V:hen");
    } else {
        FAIL("pir"); PF("D2 ei noussut kertaakaan "); P(PIR_WAIT_MS / 1000);
        PF(" s:n aikana. Jos heilutit kättä anturin edessä, tarkista SIG (keltainen) -> D2, VCC ja GND. "
           "Anturi tarvitsee virran kytkemisen jälkeen noin 30 s lämpenemisaikaa");
    }
    END();
}

static void run_tests(void) {
    n_ok = n_fail = n_warn = n_skip = 0;
    strip_all(0);                                  // nauha voi näyttää vielä edellisen firmwaren kuvaa
    PF("INFO,Kytkentatesti alkaa ("); P(NUM_LEDS); PF(" LEDia)"); END();
    test_i2c();
    bool powered = test_voltage();
    test_stability(powered);
    bool in_circuit = false;
    if (powered) in_circuit = test_idle_current();
    else if (ina_ok) { SKIP("lepovirta"); PF("nauhalla ei ole jännitettä"); END(); }
    else { SKIP("lepovirta"); PF("INA219 ei vastaa"); END(); }
    bool data_ok = test_data(in_circuit);
    test_leds(data_ok);
    test_resistance(data_ok);
    test_light(data_ok);
    test_pir();
    strip_all(0);
    PF("VALMIS,"); P(n_ok); P(','); P(n_fail); P(','); P(n_warn); P(','); P(n_skip); END();
}

void setup() {
    Serial.begin(9600);
    DDRD |= (1 << PD6);
    PORTD &= ~(1 << PD6);
    delay(1500);                                   // PC ehtii avata portin
    run_tests();
}

void loop() {
    if (Serial.available() && Serial.read() == 'R') run_tests();
}
