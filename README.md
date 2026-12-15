# CPS Smart Light

Final project for the Cyber-Physical Systems course: a smart lamp that keeps the lighting of a workspace constant at a set level.

**Demo video:** [watch on Google Drive](https://drive.google.com/file/d/1kmLGfeBf5g2GC2ol-a8JoQIIM2-fZsPH/view?usp=sharing)

- **Light sensor** measures the light, and the Arduino adjusts the LED strip brightness until the reading reaches the target set on the dashboard.
- **Motion sensor (PIR)** turns the strip off when no one has been seen for a while, and turns it back on when motion is detected.
- **INA219** measures the strip's voltage, current and power.
- **Dashboard** shows the measurements on a computer, and a slider sets the light target.

![Dashboard](docs/images/dashboard.png)

## What the dashboard shows

### 1. Status and energy

![Status lines and energy counter](docs/images/dashboard_status.png)

- **Person detected now (07:56:24):** when the PIR motion sensor last saw someone.
- **Lamp state:** what the lamp is doing right now: *control* (holding the light at the target), *fade-out animation*, *off (no motion)* or *fade-in animation*. **Hold time** is how long the lamp stays on after the last motion (60 s). During the last 15 s the strip turns amber as a warning, and this line shows "Amber: off in N s".
- **Light / target / LED brightness / Motion:** the latest values from the Arduino. *Light* is the filtered light sensor reading in ADC units (0–1023), *target* is the light level the lamp aims for, and *LED brightness* is the strip's brightness in percent.
- **Voltage / Current / Power:** the LED strip's supply, measured by the INA219.
- **Pink number (top right):** the energy the strip has used since the dashboard was started. **% of max** compares it with a strip that would have shone at full white for the same time (3.16 W, measured on the board). Here the lamp used 65.9 % of that energy.
- **Bottom line:** the serial port and when the firmware on the board was built.

### 2. Light control

![Light sensor, target, LED brightness and motion](docs/images/dashboard_light.png)

| Colour | Meaning |
| --- | --- |
| Blue line | light sensor reading (left axis). The sensor sees both the lamp's own light and the light of the room. |
| Green dashed line | the target set with the slider (left axis) |
| Purple line | LED strip brightness in % (right axis). It moves in small steps, because the strip has a limited number of brightness levels. |
| Orange bands | moments when the PIR sensor detected motion |

How to read it: when the blue line is below the green line, the Arduino raises the purple line, and when the blue line is above it, the Arduino lowers it. This is the closed control loop. At the start and at the end of this example the loop has settled: the reading stays at the target (about 701) while the strip holds a steady 82 %. In between, the reading moved away from the target, and the lamp raised or lowered its brightness until the reading was back on the target. If the room gets brighter, for example when the ceiling lights are switched on, the purple line drops while the blue line stays on the target. This is where the energy saving comes from.

### 3. Strip power

![Strip power](docs/images/dashboard_power.png)

| Colour | Meaning |
| --- | --- |
| Thin pink line | measured power, 5 readings a second. Single readings jump up and down, because each INA219 reading lands either on or between the LEDs' fast on/off (PWM) pulses. |
| Thick pink line | moving average (10 s in the 2-minute view, a longer window for longer time ranges). It shows the real power trend. |

The box at the top left gives the mean power, the highest reading and the energy used in the visible time range. The power follows the purple brightness line of chart 2: about 2.5 W at 82 % brightness, and about 0.2 W when the strip is off.

### 4. Controls

![Time range buttons and target slider](docs/images/dashboard_controls.png)

- **Time range:** shows the last 2 minutes up to 12 hours. In the longer ranges each point is the mean of a 10-second period, and the power chart also shows a light band between the lowest and highest power of each period.
- **Target slider (0–1023):** sets the light target. The dashboard sends it to the Arduino (command `T`) and sends it again after 1 s until the Arduino's data shows the new target.
- **Use current reading:** sets the target to the light level the sensor sees right now.

### System tab

The second tab shows the firmware's own timing: how busy the main loop is (CPU load), the longest delay from a 10 ms timer tick to the work it starts (with the 10 ms limit as a red line), missed ticks, the motion sensor's reaction time and how many data lines arrive per second.

All received data is also saved to CSV files in `dashboard/measurements/`.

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

## Wiring test

`wiring_test.py` checks that every wire is in place and every part of the lamp works. It uploads a test sketch to the Arduino, checks the parts one at a time (INA219, strip supply, strip data, every LED, light sensor and PIR sensor), asks you to wave your hand in front of the PIR sensor, and prints a summary with OK, WARN or FAIL for each part. Finally it uploads the lamp firmware back and restarts the dashboard if it was running.

```
python wiring_test.py
```

![Wiring test output](docs/images/wiring_test.png)

In this run every part works. The one warning says that the strip's supply wires have too much resistance, and suggests connecting them straight to the INA219's screw terminal instead of through the breadboard rail.
