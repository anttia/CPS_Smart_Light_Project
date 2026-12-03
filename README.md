# CPS Smart Light

Cyber-Physical Systems -kurssin lopputyö: älylamppu, joka pitää työpisteen valaistuksen halutulla tasolla.

- **Valoanturi** mittaa valoa, ja Arduino säätää LED-nauhan kirkkautta, kunnes lukema on tavoitteessa.
- **Liiketunnistin (PIR)** sammuttaa nauhan, kun ketään ei ole näkynyt hetkeen, ja sytyttää sen taas liikkeestä.
- **INA219** mittaa nauhan jännitteen, virran ja tehon.
- **Dashboard** näyttää mittaukset tietokoneella, ja liukusäätimellä asetetaan valon tavoite.

![Dashboard](docs/images/dashboard.png)

## Laitteet

Arduino Uno R3, Grove PIR -liiketunnistin, Grove-valoanturi, osoitettava LED-nauha, INA219-virtamittari ja erillinen 5 V:n virtalähde nauhalle.

| Osa | Arduino |
| --- | --- |
| PIR (SIG) | D2 |
| Valoanturi (SIG) | A0 |
| LED-nauha (DIN) | 330 Ω → D6 |
| INA219 (SDA / SCL) | A4 / A5 |

Nauhan virta kulkee INA219:n läpi (VIN+ virtalähteeltä, VIN− nauhalle). Kaikkien osien GND kytketään yhteen.

## Käyttö

1. **Firmware:** asenna Arduino IDE:hen kirjasto *Adafruit INA219*, avaa `firmware/luxlamppu/luxlamppu.ino` ja lataa se Arduinolle.
2. **Dashboard:**
   ```
   cd dashboard
   pip install -r requirements.txt
   python dashboard.py           # etsii Arduinon portin itse
   python dashboard.py --demo    # kokeilu ilman Arduinoa
   ```

## Kansiot

| Kansio | Sisältö |
| --- | --- |
| `firmware/luxlamppu/` | lampun ohjelma Arduinolle ja sen testit |
| `dashboard/` | dashboard (Python) |
| `validointi/` | ajoituksen mittaus laudalla, ks. [VALIDOINTI.md](VALIDOINTI.md) |
| `firmware/` muut kansiot | testiohjelmat (LED-nauha, anturit, kytkentätesti) |

## Testit

```
cd firmware/luxlamppu/test
gcc -std=c99 -Wall -Wextra -I.. test_lamp_logic.c -lm -o test && ./test
```
