"""
Control stability on the board: does the brightness stay put when the light sensor reading is on target?

The script sets the target (T), keeps the lamp on (H,3600, warning colour off W,0),
waits for it to settle and then collects telemetry. Results:
  - the range and standard deviation of the brightness (%)
  - how many times per minute the brightness changed (telemetry 5 lines/s, so at most 300)
  - the range and standard deviation of the filtered light reading
  - settling time: when the reading first came within ±30 units of the target

Run the same measurement with the old and the new firmware in the same lighting (before/after).

Usage:
    python validation/measure_control.py                     # target 580, 60 s
    python validation/measure_control.py --target 300 --duration 120 --port COM4
"""
import argparse
import os
import statistics
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
import wiring_test as wt   # noqa: E402  (port, closing and starting the dashboard)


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


def main():
    parser = argparse.ArgumentParser(description="Control stability: brightness wavering at the target")
    parser.add_argument("--port", help="serial port, e.g. COM4 or /dev/ttyUSB0")
    parser.add_argument("--target", type=int, default=580, help="target in light sensor units")
    parser.add_argument("--duration", type=float, default=60, help="measurement time after settling (s)")
    parser.add_argument("--settle", type=float, default=15, help="skipped from the start (s)")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    dashboard_was_running = wt.stop_dashboard()
    port = args.port or wt.find_port(wt.find_cli())
    try:
        with wt.open_port(port) as ser:
            time.sleep(2.5)                                # the Uno restarts
            ser.reset_input_buffer()
            ser.write(f"H,3600\nW,0\nT,{args.target}\n".encode("ascii"))
            start = time.time()
            settled_at, rows = None, []
            print(f"Port {port}, target {args.target}: settling {args.settle:.0f} s "
                  f"+ measurement {args.duration:.0f} s...")
            while time.time() - start < args.settle + args.duration:
                s = parse_frame(ser.readline())
                if s is None or s["state"] != 1:
                    continue
                t = time.time() - start
                if settled_at is None and abs(s["light"] - args.target) <= 30:
                    settled_at = t
                if t >= args.settle:
                    rows.append(s)
    finally:
        if dashboard_was_running:
            wt.start_dashboard(port)

    if len(rows) < 10:
        sys.exit("Too little telemetry: is the lux lamp firmware on the board?")
    bright = [r["bright"] for r in rows]
    light = [r["light"] for r in rows]
    changes = sum(1 for a, b in zip(bright, bright[1:]) if a != b)
    minutes = len(rows) / 5 / 60
    print(f"Samples {len(rows)} ({len(rows) / 5:.0f} s)")
    print(f"  settling (±30):      {settled_at:.1f} s" if settled_at is not None else
          "  settling (±30):      did not settle")
    print(f"  brightness:          {min(bright)}–{max(bright)} %, std dev {statistics.pstdev(bright):.1f} %")
    print(f"  brightness changes:  {changes / minutes:.0f} times per minute")
    print(f"  light reading:       {min(light)}–{max(light)}, mean {statistics.mean(light):.0f}, "
          f"std dev {statistics.pstdev(light):.1f}")


if __name__ == "__main__":
    main()
