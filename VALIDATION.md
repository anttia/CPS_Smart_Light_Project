# Validation

The test of every firmware change proves two things separately:

1. **The change works as it should.** Steps with numeric acceptance criteria are carried out on the board.
2. **The change benefits the device.** The same measurement is made **before** (main branch firmware) and **after** (the PR's firmware), and the difference is recorded as numbers. If the benefit cannot yet be measured from the device's behaviour, it is stated plainly what the change makes possible and with which measurement it will be verified later.

Before the test on the board the change is checked in two ways. The logic is tested on a PC (`firmware/lux_lamp/test/`). The firmware is run in a simulator (simavr) when possible. **A PR is not merged into the main branch before it has been tested on the board.** On the board the tester records the results in the PR and in the report's validation table (section 5.5).

All validation tools are in the folder `validation/`. Each script has its own test, which can be run without the device.

---

## Concept 1: Timer1 tick and interrupt (PR #1)

**What changed:** the timing comes from Timer1's 10 ms compare interrupt and not from the Arduino's `millis()` function. The interrupt routine increments a `volatile` counter, and the main loop reads the counter atomically.

**Metrics in the firmware:**
- The command `D,1` turns on the line `#diag,ticks,missed,max_latency_us,load_permille`, which is sent once a second. `D,0` turns it off. The dashboard skips #-lines.
  - *missed:* how many times the main loop did not have time to handle a tick before the next one
  - *max_latency_us:* the longest time from a tick to when the main loop starts handling it. The time is measured from TCNT1 with 4 µs resolution.
  - *load:* how large a share of the time the main loop spends working. The rest is waiting.
- Pin **D8 (PB0)** toggles on every interrupt. The result is a 50 Hz square wave, 10 ms high and 10 ms low.

### 1) Works: steps on the board

| # | Step | Accepted when |
| --- | --- | --- |
| 1 | Upload the PR's firmware. Start the dashboard and watch it for 2 min. | The data updates steadily (5 lines/s), and no red notice appears. The target slider changes the LED brightness. |
| 2 | Close the dashboard. Run `python validation/validate_timing.py --duration 600 --hold-time 20`. First stay out of the PIR's view until the strip has turned off, then return. Repeat for the whole measurement (in periods of about 1 min). Save the output as `after.txt`. | `ALL CRITERIA MET`: tick frequency 100 Hz ± 0.5 %, telemetry 5 lines/s ± 2 %, 0 missed ticks and largest latency below 10 ms. |
| 3 | Measure the duration of the fade-out animation with a stopwatch (the hold time is still 20 s). | 15 s ± 1 s |
| 4 | Measure the frequency of D8 with a multimeter's Hz range or an oscilloscope (ground to GND). | 50.0 Hz ± 0.5 %. On a scope the period is 20 ms and the duty cycle 50 %. |
| 5 | Press the Uno's reset button, so that the hold time returns to its default of 60 s. | – |

The script saves the raw log to the file `validation_timing_<date>.log`. The log can be analysed again with `--file`.

### 2) Benefit: before/after

**On the board:** upload the main branch (`main`) firmware and repeat step 2 in the same way. The old firmware has no #diag lines, so the script reports FAIL for them. It still measures the telemetry gaps with the PC clock. Save the output as `before.txt` and fill in the table:

| Metric | Before (`main`, millis) | After (PR #1) | Why it matters for the device |
| --- | --- | --- | --- |
| Standard deviation and maximum of the telemetry gap (`gap_std_ms`, `gap_max_ms`), animations included | *to be measured* | *to be measured* | When the main loop does not get stuck computing the animation, the measurements and the control happen on time. Prediction: in the old firmware during an animation one frame and the telemetry mean were each computed one LED at a time, i.e. 78 times a heavy computation, so the gaps stretch. |
| Animation duration with a stopwatch | *to be measured* | *to be measured* | The animation must last the designed 15 s and must not stutter. |
| CPU load in control mode and in animation | not measurable | *to be measured* (simavr: ~4 % / at most 36 %) | A new metric. The free share (~96 %) is the time that the next concept (sleep modes) can spend asleep. |
| Missed ticks during an animation | – | 0 (simavr) | |

**In the simulator (already done):**

| Metric | Before the speed-up | After | Meaning |
| --- | --- | --- | --- |
| Missed ticks during an animation | 153 in about 10 s | 0 | The metric revealed that computing an animation frame took over 10 ms. As a fix the whole strip is computed at once (`lamp_render_pm`), and a PC test verifies that the result is bit-for-bit the same. |
| CPU load during an animation | at most 81 % | at most 36 % | The computation is more than twice as light, so the animation stays at 50 frames per second. |
| Cost of the interrupt routine | – | 29 instructions, about 62 clock cycles ≈ 4 µs / 10 ms = 0.04 % | The routine is short, so the work is done in the main loop. |

In the simulator's figures the light sensor reads 0 and there is no INA219, so on the board the figures are slightly higher (I2C read 5 times a second).

**Honest assessment:** the timer itself does not change the lamp's behaviour in the user's eyes. Its benefit for the device is threefold. First, the timing is measurable and verifiable. Second, the measurement found the animation overload and helped fix it. Third, the timer is a wake-up source that the sleep mode needs. The energy benefit of the sleep mode is measured in concept 2 (with the method of Lab 3).

### In the simulator (without the device)

```
# compile so that the validation lines are on right from start-up
arduino-cli compile --fqbn arduino:avr:uno --build-property "compiler.cpp.extra_flags=-DDIAG_DEFAULT=1" --output-dir out firmware/lux_lamp
simavr -m atmega328p -f 16000000 out/lux_lamp.ino.elf > sim.out   # stop after about 75 s (Ctrl+C)
python validation/validate_timing.py --simavr < sim.out
```

The simulator does not know the PC clock, so the tick frequency is not checked. Instead it is checked that the validation line comes exactly every 100 ticks.

---

## Concept 2: PIR with a pin change interrupt

**What changed:** the PIR is no longer read by polling at the 100 ms control step. A change on pin D2 triggers an interrupt (`PCINT2_vect`), which records the start of motion. The main loop wakes the lamp on the next 10 ms tick (`lamp_motion()`).

**Metric in the firmware:** pin **D7 (PD7)** rises when the main loop has handled the PIR's rising edge, and falls when the PIR's signal falls. The delay from the PIR's edge to D7's edge is the latency of handling the motion.

### 1) Works: steps on the board

| # | Step | Accepted when |
| --- | --- | --- |
| 1 | Upload the PR's firmware and start the dashboard. Move in front of the PIR and then stay still. | The dashboard's "Motion" field and the motion area in the chart follow the PIR as before. |
| 2 | Set the hold time to 20 s (`python dashboard/dashboard.py --hold-time 20`). Leave, wait for the strip to turn off, and return. | The wake-up starts when the PIR detects motion. The same also in the middle of the fade-out animation: the light turns to brightening without a flash. |
| 3 | Connect the scope: channel 1 the PIR's SIG (D2), channel 2 D7, ground to GND. Trigger on channel 1's rising edge. Repeat the motion 20 times and record the largest latency (persistent display or cursors). | D7 rises every time, and the latency is at most one tick (10 ms) plus concept 1's largest latency from tick to work, i.e. in practice at most about 12 ms. |
| 4 | Run the timing validation as in concept 1 (`validate_timing.py --duration 600 --hold-time 20`). | The criteria are still met: the new interrupt does not cause missed ticks. |

### 2) Benefit: before/after

| Metric | Before (polling) | After (interrupt) | Why it matters for the device |
| --- | --- | --- | --- |
| Latency from the PIR's edge to handling the motion | 0–100 ms (the control step's period, calculated) | *to be measured* with a scope, expected at most 10 ms | The lamp reacts to motion in a tenth of the time. |
| Wake-up source for the sleep mode | none | pin change interrupt | Only an interrupt wakes from Power-down sleep. Polling does not work while the CPU sleeps. |

The before latency is calculated, because the old firmware has no marker pin: polling read the PIR once every 100 ms, so depending on when the edge happens the latency is 0–100 ms.

**Honest assessment:** the user does not notice the difference, because the PIR itself reacts to motion with a delay of about a second. The benefit of the change is that the motion is handled as an event and not by polling, the latency is measurable, and the interrupt is a wake-up source that the next concept (sleep modes) needs.

---

## Concept 3: message protocol, checksum and line number

**What changed:** at the end of every telemetry line there is a line number (0–255) and a checksum (`*HH`, the XOR of the bytes). The dashboard rejects lines whose sum does not match and counts lost lines from the gaps in the numbers. Before, a faulty line was recognised only from the number of fields and the value ranges, and lost lines were not noticed at all.

**Metric:** the "Serial link" line on the dashboard's System tab: verified, rejected and lost lines during this connection.

### Without the device (already done)

| Test | Result |
| --- | --- |
| `test_protocol.c`: every single bit error in the example line | 217/217 detected |
| `test_protocol.c`: two identical bits in two different bytes | not detected (a known limitation of XOR) |
| `dashboard/test_protocol.py`: intact, corrupted, lost (also the 255 → 0 wrap), restart, old format | all correct |

### 1) Works: steps on the board

| # | Step | Accepted when |
| --- | --- | --- |
| 1 | Upload the firmware and start the dashboard. | The Lamp tab works as before. On the System tab "Serial link" grows by about 5 lines per second. |
| 2 | Let the dashboard run for at least 1 h in ordinary use (move in front of the PIR now and then). Take a screenshot of the System tab. | 0 rejected and 0 lost, or the deviations are explained (e.g. unplugging the USB cable). |
| 3 | Press the Uno's reset button while the dashboard is running. | At most the lines of the reset moment are lost (about 2 s, i.e. about 10 lines), not hundreds: the numbering starts over at the V line. |

### 2) Benefit: before/after

| Metric | Before | After |
| --- | --- | --- |
| Detecting a corrupted line | only the field count and value ranges: a single changed digit got through | every single bit error is detected |
| Lost lines | not detected | counted from the gaps in the numbers and shown |
| Requirement of the final project instructions (4.5 and 7.4: error detection, lost messages) | not met | met, figures for the report from step 2 |

**Honest assessment:** on a USB serial link errors are rare, so the expected result is 0 rejected. The value is that it is now measured and not assumed, and that the dashboard does not show a corrupted measurement as correct.

---

## Warning colour before turning off

**What changed:** during the last `warn_ms` of the hold time (default 15 s, command `W`) the strip is amber, and the colour continues through the fade-out animation. Motion restores white immediately. The dashboard sends the warning time at the start of the connection (`--warning`) and shows a countdown on the Lamp tab.

**Without the device (already done):** `test_lamp_logic.c` / `test_warning`: the warning starts at 45 s with a 60 s hold time, motion removes it, it continues in the fade-out animation, the wake-up is white, and the value 0 turns the warning off.

| # | Step | Accepted when |
| --- | --- | --- |
| 1 | Start `python dashboard/dashboard.py --hold-time 60 --warning 15` and stay out of the PIR's view. | About 45 s after the last motion the strip turns amber, and the status line shows "Amber: off in … s". |
| 2 | Move in front of the PIR during the warning. | The strip returns to white immediately, and the countdown disappears. |
| 3 | Stay away until the hold time is over. | The fade-out animation is amber, and the strip turns off in about 15 s. |
| 4 | Return during the fade-out. | The wake-up is white without a flash. |

**Note on the control:** amber lights the sensor less than white, so during the warning the controller raises the brightness to keep the light level at the target. When white returns, the brightness drops back in a few seconds. This is the expected behaviour of closed-loop control, not a fault.


---

## Default hold time 60 s and 15 s animations

**What changed:** the default hold time is 60 s (previously 180 s) both in the firmware (`lamp_init`) and in the dashboard (`--hold-time`), and the wake-up and fade-out animations last 15 s (previously 30 s, `LAMP_ANIM_MS`). The dashboard's demo mode uses the same values.

**Without the device (already done):** `test_lamp_logic.c` uses the `LAMP_ANIM_MS` constant, so the hold and animation tests check the new 15 s duration.

| # | Step | Accepted when |
| --- | --- | --- |
| 1 | Upload the firmware and start `python dashboard/dashboard.py` without options. Stay out of the PIR's view and start a stopwatch at the last motion. | The status line reads "Hold time: 60 s". The strip turns amber at about 45 s and starts to fade out at 60 s. |
| 2 | Measure the duration of the fade-out animation. | The strip is dark at about 75 s (15 s ± 1 s from the start of the animation). |
| 3 | Return in front of the PIR and measure the duration of the wake-up. | The light spreads from the centre to the edges and the control continues in about 15 s without stuttering. |


---

## 10 s animations

**What changed:** the wake-up and fade-out animations got 50 % faster: the duration is 10 s (previously 15 s, `LAMP_ANIM_MS`). The dashboard's demo mode uses the same duration (`ANIM_S`).

**Without the device (already done):** `test_lamp_logic.c` passes with the 10 s duration. In the smoothness test the largest change in one LED in 20 ms is 8 per mille, which is below the limit of 10 per mille.

| # | Step | Accepted when |
| --- | --- | --- |
| 1 | Upload the firmware and start the dashboard. Stay out of the PIR's view until the hold time (60 s) is over. | The strip starts to fade out at 60 s and is dark at about 70 s (10 s ± 1 s). |
| 2 | Return in front of the PIR and measure the duration of the wake-up. | The light spreads from the centre to the edges and the control continues in about 10 s without stuttering. |

---

## Steadier control: the brightness no longer wavers

**Problem:** when the light sensor reading was at the target, the brightness kept swinging visibly. On the board with target 580 the brightness varied between 25 and 54 % and changed 280 times per minute (telemetry 5 lines/s, i.e. on almost every line).

**The cause was measured on the board** (9.12.2026, strip at a fixed brightness, sketch `firmware/light_sensor_noise`):

| Brightness step (0–105) | Reading | Single sample | 32 samples / 3.3 ms (old) | 80 samples / 100 ms | 250 samples / 1 s |
| --- | --- | --- | --- | --- | --- |
| 20 | 218 | sd 118 (38–551) | sd 16 | sd 12 | sd 4 |
| 40 | 598 | sd 174 (123–741) | sd 42–48 | sd 23 | sd 9 |
| 60 | 708 | sd 68 | sd 34–38 | sd 13 | – |

1. **The sensor sees the LEDs' own PWM flicker.** Single samples jump from almost zero to the maximum, and the variation contains slow drift (the LEDs' PWM oscillators are not in sync), so not even a 10 ms mean is enough: the noise drops only when the mean is taken over hundreds of milliseconds.
2. **The sensor's sensitivity is high and non-linear:** step 20 → 218, step 40 → 598, i.e. about 2 ADC units per per mille of brightness in the operating range. The old gain of 3 per mille per ADC unit therefore corrected about six times the error in one step: the light overshot the target, and the next step overcorrected in the other direction.
3. **There are only about 105 brightness steps** (current budget), and in the operating range one step changes the reading by up to 19 units. The dead band of ±3 was narrower than half a step, so the controller could not stop.

**What changed:**
- The ADC converts freely (9.6 kHz), the interrupt `ADC_vect` sums the samples, and the control uses the mean over the whole 100 ms control interval (about 960 samples). The main loop no longer waits for conversions.
- A slower filter: exponential filter a = 1/16 (time constant about 1.6 s, previously 1/4).
- The controller's gain depends on the error: step = ki × e × min(|e|, 64) / 64. A large change is corrected quickly, but near the target the step is proportional to the square of the error, and noise does not move the light. The brightness is computed with 1/16 per mille resolution so that small steps accumulate. Default gain 3 → 1.
- Dead band ±3 → ±8.

**Without the device:** the new PC test `test_measured_noise` uses the reading curve, noise and 105 steps measured above. With the new controller the brightness settles in 4.8 s and stays on two adjacent steps (5 changes per minute). The old controller, simulated in Python with the same model, swung between steps 28 and 58, which matches what was measured on the board, so the model describes the phenomenon correctly.

**On the board** (`python validation/measure_control.py`, same lighting, 60 s after settling):

| Metric | Before | After |
| --- | --- | --- |
| Brightness, target 580 | 25–54 %, sd 5.3 % | 36–38 %, sd 0.4 % |
| Brightness changes | 280 / min | 5 / min |
| Filtered reading | 533–627, sd 17.5 | 570–591, sd 4.9 |
| Settling to within ±30 units | 0.5 s | 1.7 s |
| Brightness, target 300 | – | 23 %, no changes in 60 s |

**Timing** (`validate_timing.py --duration 60`): all criteria are met, 0 missed ticks, largest latency 2.9 ms. The main loop's load is 2.7 % on average, because it no longer waits for 32 conversions (3.3 ms) at every control interval. The ADC interrupt takes about 4 % of the CPU, and it is not counted in the main loop's load.

**Cost:** settling is slightly slower (1.7 s vs. 0.5 s), and the filter's time constant is about 1.6 s. This does not show in the lighting, because the change is made smoothly anyway.

---

## Energy used and share of the maximum

**What changed:** in the top right corner of the Lamp tab the energy used since this start-up is shown in large text, together with its share of what the strip would use at full brightness over the same time:

    share = E_measured / (P_max × t)

E_measured is the integral of the INA219's power. t is the time over which the power has been measured: at most 2 s is counted from a gap in the connection, as for the energy. P_max is the reference (`--max-power`, default 3.16 W).

**P_max was measured on the board** on 9.12.2026 with the script `validation/measure_max_power.py`. The script drives the lux lamp's brightness with its own firmware to 100 % (target 1023) and then to 0 % (target 0) and computes the mean of each settled period (35 LEDs, current budget 900 mA):

| Brightness | Samples | Power (mean) | Single samples | Current | Voltage |
| --- | --- | --- | --- | --- | --- |
| 100 % | 300 (60 s) | 3.161 W | 2.00–4.44 W | 702 mA | 4.51 V |
| 0 % (LEDs dark) | 101 (20 s) | 0.194 W | 0.190–0.196 W | 37 mA | 5.18 V |

The single samples are scattered even at full brightness, because the current budget limits the LED level below 255, so the WS2812 LEDs' own PWM is active. The INA219's sample of about 0.5 ms sometimes hits a pulse and sometimes falls between pulses. That is why the dashboard's "max" (the largest single sample) can show about 4.4 W, even though the mean power and the energy correspond to 3.16 W.

The idle power of 0.19 W is 6 % of the full power, so even when dark the strip uses something: switching it off completely (e.g. a MOSFET in the supply) would save that too.
