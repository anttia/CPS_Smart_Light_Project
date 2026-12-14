"""
Measures the largest and smallest power of the LED strip with the INA219.

The dashboard shows the energy used as a share of what the strip would use at full
brightness all the time. This script measures that full power (and, for comparison, the idle
power when the LEDs are dark) with the lux lamp's own firmware, so no separate test sketch is needed:

  1. Hold time to one hour (H,3600) and warning colour off (W,0), so that the lamp does not dim
     or change colour during the measurement.
  2. Target 1023 (T,1023): the light sensor does not reach it in an ordinary room, so the
     controller drives the brightness to 100 %. 100 % is the highest brightness the firmware's
     current budget (CURRENT_LIMIT_MA) allows, i.e. the lamp's real maximum.
  3. Target 0 (T,0): the controller drives the brightness to zero, and the strip draws only its
     idle current.

From each phase only the samples where the brightness has settled (100 % or 0 %) are used.
The INA219 takes a single sample in about 0.5 ms, and the WS2812 LEDs' own PWM changes faster
than that, so single samples are scattered. The mean of many samples is the true mean power.

Opening the serial port restarts the Uno, so the settings return to their defaults the next
time the dashboard opens the port.

Usage:
    python validation/measure_max_power.py               # finds the port, 60 s + 20 s
    python validation/measure_max_power.py --port COM4 --duration 120
"""
import argparse
import os
import statistics
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
import wiring_test as wt   # noqa: E402  (finding the port, closing and restarting the dashboard)

SETTLE_S = 3        # the brightness must stay at the target this long before samples are collected
START_TIMEOUT_S = 15


def parse_frame(raw):
    """Telemetry line 'pir,light,brightness,target,state,mV,mA,mW,seq*HH' -> dict or None."""
    line = raw.decode("ascii", errors="ignore").strip()
    data, star, checksum = line.rpartition("*")
    if not star or len(checksum) != 2:
        return None
    xor = 0
    for ch in data.encode("ascii"):
        xor ^= ch
    try:
        if int(checksum, 16) != xor:
            return None
        values = [int(v) for v in data.split(",")]
    except ValueError:
        return None
    if len(values) != 9:
        return None
    keys = ("pir", "light", "bright", "target", "state", "mv", "ma", "mw", "seq")
    return dict(zip(keys, values))


def collect(ser, command, bright, duration_s):
    """Sends the command and collects samples once the brightness has stayed at bright for SETTLE_S."""
    ser.write(command.encode("ascii") + b"\n")
    samples, stable_since = [], None
    deadline = time.time() + START_TIMEOUT_S
    while True:
        sample = parse_frame(ser.readline())
        now = time.time()
        if sample is None:
            if stable_since is None and now > deadline:
                sys.exit(f"The brightness did not settle at {bright} % within {START_TIMEOUT_S} s "
                         "(is the lux lamp firmware on the board?).")
            continue
        if sample["mw"] < 0:
            sys.exit("The INA219 does not respond: check the wiring (run wiring_test.py).")
        if sample["bright"] != bright:
            if stable_since is not None and samples:
                print(f"  brightness changed to {sample['bright']} %, starting over")
            stable_since, samples = None, []
            if now > deadline:
                sys.exit(f"The brightness did not settle at {bright} % within {START_TIMEOUT_S} s "
                         f"(now {sample['bright']} %).")
            continue
        if stable_since is None:
            stable_since = now
        if now - stable_since < SETTLE_S:
            continue
        samples.append(sample)
        if now - stable_since >= SETTLE_S + duration_s:
            return samples


def describe(name, samples):
    def stat(key):
        values = [s[key] for s in samples]
        return statistics.mean(values), statistics.pstdev(values), min(values), max(values)

    p, v, i = stat("mw"), stat("mv"), stat("ma")
    print(f"{name}: {len(samples)} samples")
    print(f"  power    {p[0] / 1000:6.3f} W   (std dev {p[1] / 1000:.3f} W, "
          f"range {p[2] / 1000:.3f}–{p[3] / 1000:.3f} W)")
    print(f"  current  {i[0]:6.0f} mA  (std dev {i[1]:.0f} mA)")
    print(f"  voltage  {v[0] / 1000:6.3f} V   (std dev {v[1] / 1000:.3f} V)")
    return p[0] / 1000


def main():
    parser = argparse.ArgumentParser(description="Largest and smallest power of the LED strip with the INA219")
    parser.add_argument("--port", help="serial port, e.g. COM4 or /dev/ttyUSB0")
    parser.add_argument("--duration", type=float, default=60, help="full power measurement time (s)")
    parser.add_argument("--idle", type=float, default=20, help="idle power measurement time (s)")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    dashboard_was_running = wt.stop_dashboard()
    port = args.port or wt.find_port(wt.find_cli())
    try:
        ser = wt.open_port(port)
        with ser:
            time.sleep(2.5)                            # opening the port restarts the Uno
            ser.reset_input_buffer()
            ser.write(b"H,3600\nW,0\n")
            print(f"Port {port}. Full brightness {args.duration:.0f} s...")
            full = describe("Full brightness (100 %)", collect(ser, "T,1023", 100, args.duration))
            print(f"LEDs dark {args.idle:.0f} s...")
            idle = describe("LEDs dark (0 %)", collect(ser, "T,0", 0, args.idle))
            ser.write(b"T,150\n")
        print()
        print(f"Adjustable range: {idle:.3f}–{full:.3f} W. Dashboard maximum: --max-power {full:.2f}")
    finally:
        if dashboard_was_running:
            wt.start_dashboard(port)


if __name__ == "__main__":
    main()
