# CPS Smart Light

Final project for the Cyber-Physical Systems course: a smart lamp that keeps the lighting of a workspace at a set level.

**Demo video:** [watch on Google Drive](https://drive.google.com/file/d/1kmLGfeBf5g2GC2ol-a8JoQIIM2-fZsPH/view?usp=sharing)

- **Light sensor** measures the light, and the Arduino adjusts the LED strip brightness until the reading reaches the target.
- **Motion sensor (PIR)** turns the strip off when no one has been seen for a while, and turns it back on when motion is detected.
- **INA219** measures the strip's voltage, current and power.
- **Dashboard** shows the measurements on a computer, and a slider sets the light target.

![Dashboard](docs/images/dashboard.png)

## Hardware

Arduino Uno R3, Grove PIR motion sensor, Grove light sensor, addressable LED strip, INA219 current sensor and a separate 5 V power supply for the strip.

| Part | Arduino |
| --- | --- |
| PIR (SIG) | D2 |
| Light sensor (SIG) | A0 |
| LED strip (DIN) | 330 Ω → D6 |
| INA219 (SDA / SCL) | A4 / A5 |

The strip's power goes through the INA219 (VIN+ from the power supply, VIN− to the strip). Connect the GND of all parts together.

## Usage

1. **Firmware:** install the *Adafruit INA219* library in the Arduino IDE, open `firmware/lux_lamp/lux_lamp.ino` and upload it to the Arduino.
2. **Dashboard:**
   ```
   cd dashboard
   pip install -r requirements.txt
   python dashboard.py           # finds the Arduino port automatically
   python dashboard.py --demo    # try it without an Arduino
   ```

## Folders

| Folder | Contents |
| --- | --- |
| `firmware/lux_lamp/` | the lamp firmware for the Arduino and its tests |
| `dashboard/` | the dashboard (Python) |
| `validation/` | timing and strip power measurements on the board, see [VALIDATION.md](VALIDATION.md) |
| other `firmware/` folders | test sketches (LED strip, sensors, wiring test) |

## Tests

```
cd firmware/lux_lamp/test
gcc -std=c99 -Wall -Wextra -I.. test_lamp_logic.c -lm -o test && ./test
```
