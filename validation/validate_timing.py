"""
Concept 1 (Timer1 tick and interrupt): timing validation.

The script opens the lamp's serial port, turns the validation lines on with the command D,1
and collects measurements for the given time. At the end it prints the results and the
acceptance criteria and saves a raw log that can be analysed again later (--file).

Once a second the device sends the line
    #diag,ticks,late,max_latency_us,load_permille
and five times a second an ordinary telemetry line.

What is checked:
  1. The tick frequency against the PC clock (target 100 Hz, the Uno's resonator ±0.5 %).
     The growth of the tick counter is fitted as a straight line against the PC timestamps,
     so the variation in the serial port delay averages out.
  2. The telemetry rate (target 5 lines/s) and the variation of the gaps between lines
     (standard deviation, 99th percentile, maximum). This is measured with the PC clock, so it
     also works with the old millis() firmware: run the script first with the main branch
     firmware (before) and then with the new one (after).
  3. Missed ticks: the main loop must have time to handle every tick (target 0).
  4. The largest latency from a tick to the start of the work (target < 10 ms, i.e. less than
     one tick: every task starts during the tick it belongs to). At rest the latency is about
     10–20 µs; during an animation the computation of the previous frame can delay the next tick.
  5. CPU load: how large a share of the time the main loop spends working. The rest is time
     that the next concept (sleep modes) can spend asleep.

Usage:
    python validate_timing.py                    # finds the port, measures for 10 min
    python validate_timing.py --port COM3 --duration 120
    python validate_timing.py --hold-time 20     # include animations: leave and return in front of the PIR
    python validate_timing.py --file validation_timing_2026-11-24_1200.log
    simavr -m atmega328p -f 16000000 lux_lamp.ino.elf | python validate_timing.py --simavr
"""
import argparse
import re
import sys
import time
from datetime import datetime

TICK_HZ = 100.0
TELEMETRY_HZ = 5.0
MAX_RATE_ERROR_PPM = 5000      # the Uno's ceramic resonator: ±0.5 %
MAX_LATENCY_US = 10000         # the work must start during the same tick it belongs to


def parse_diag(line):
    """'#diag,1200,0,12,55' -> (ticks, late, latency_us, load_pm) or None."""
    line = line.strip()
    if not line.startswith("#diag,"):
        return None
    try:
        ticks, late, lat, busy = (int(v) for v in line.split(",")[1:5])
    except ValueError:
        return None
    return ticks, late, lat, busy


def is_telemetry(line):
    """Telemetry line: 8 fields (old format) or 9 fields and a checksum (data*HH)."""
    data = line.strip().split("*")[0]
    parts = data.split(",")
    return len(parts) in (8, 9) and all(re.fullmatch(r"-?\d+", p) for p in parts)


def fit_slope(xs, ys):
    """Slope of the least-squares line."""
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    return sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx if sxx else None


def analyze(records, wall_clock=True):
    """records: list of (pc_time_s, line). Returns (results, criteria)."""
    diags = [(t, d) for t, line in records if (d := parse_diag(line))]
    telem = [t for t, line in records if is_telemetry(line)]
    res, checks = {}, []
    if wall_clock and len(telem) >= 3:
        # Gaps between telemetry lines with the PC clock: also works with the old firmware, which
        # has no #diag lines, so this gives the before/after comparison.
        gaps = sorted((b - a) * 1000 for a, b in zip(telem, telem[1:]))
        mean = sum(gaps) / len(gaps)
        res["telemetry_hz"] = 1000 / mean
        res["gap_mean_ms"] = mean
        res["gap_std_ms"] = (sum((g - mean) ** 2 for g in gaps) / len(gaps)) ** 0.5
        res["gap_p99_ms"] = gaps[min(len(gaps) - 1, int(0.99 * len(gaps)))]
        res["gap_max_ms"] = gaps[-1]
        checks.append(("Telemetry 5 lines/s ±2 %", abs(res["telemetry_hz"] / TELEMETRY_HZ - 1) <= 0.02,
                       f"{res['telemetry_hz']:.3f} lines/s"))
    if len(diags) < 2:
        checks.append(("At least 2 validation lines (#diag) (old firmware: none)", False,
                       f"{len(diags)}"))
        return res, checks

    res["diag_lines"] = len(diags)
    res["missed_ticks"] = diags[-1][1][1] - diags[0][1][1]
    res["latency_max_us"] = max(d[2] for _, d in diags[1:])
    loads = [d[3] / 10 for _, d in diags[1:]]
    res["load_mean_pct"] = sum(loads) / len(loads)
    res["load_max_pct"] = max(loads)
    res["idle_pct"] = 100 - res["load_mean_pct"]

    if wall_clock:
        rate = fit_slope([t for t, _ in diags], [d[0] for _, d in diags])
        res["duration_s"] = diags[-1][0] - diags[0][0]
        res["tick_hz"] = rate
        res["error_ppm"] = (rate / TICK_HZ - 1) * 1e6
        checks.append((f"Tick frequency {TICK_HZ:.0f} Hz ±{MAX_RATE_ERROR_PPM / 1e4:.1f} %",
                       abs(res["error_ppm"]) <= MAX_RATE_ERROR_PPM,
                       f"{rate:.4f} Hz ({res['error_ppm']:+.0f} ppm)"))
    else:
        steps = [b[1][0] - a[1][0] for a, b in zip(diags, diags[1:])]
        checks.append(("Validation line every 100 ticks", all(s == 100 for s in steps),
                       f"gaps {min(steps)}–{max(steps)} ticks"))

    checks.append(("Missed ticks 0", res["missed_ticks"] == 0, f"{res['missed_ticks']}"))
    checks.append((f"Largest latency from tick to work < {MAX_LATENCY_US} µs",
                   res["latency_max_us"] < MAX_LATENCY_US, f"{res['latency_max_us']} µs"))
    return res, checks


def report(res, checks, out=sys.stdout):
    print("\nResults", file=out)
    for key, value in res.items():
        print(f"  {key:16s} {value:.4f}" if isinstance(value, float) else f"  {key:16s} {value}", file=out)
    if "load_mean_pct" in res:
        print(f"\n  The main loop works on average {res['load_mean_pct']:.1f} % of the time "
              f"(at most {res['load_max_pct']:.1f} %). The remaining {res['idle_pct']:.1f} % is "
              f"waiting that a sleep mode can replace.", file=out)
    print("\nAcceptance criteria", file=out)
    for name, ok, value in checks:
        print(f"  [{'OK  ' if ok else 'FAIL'}] {name}: {value}", file=out)
    passed = all(ok for _, ok, _ in checks)
    print("\nALL CRITERIA MET" if passed else "\nNOT ALL CRITERIA MET", file=out)
    return passed


def measure(port, baud, duration, log_path, hold_s=None):
    import serial
    records = []
    with serial.Serial(port, baud, timeout=1) as ser, open(log_path, "w", encoding="utf-8") as log:
        time.sleep(2.5)                               # the Uno restarts when the port is opened
        ser.reset_input_buffer()
        ser.write(b"D,1\n")
        if hold_s:
            ser.write(f"H,{hold_s}\n".encode("ascii"))   # short hold time: include animations in the measurement
        start = time.monotonic()
        print(f"Measuring {duration} s from port {port}, log: {log_path}")
        try:
            while time.monotonic() - start < duration:
                line = ser.readline().decode("ascii", errors="ignore").strip()
                if not line:
                    continue
                t = time.monotonic() - start
                records.append((t, line))
                log.write(f"{t:.4f} {line}\n")
                if line.startswith("#diag"):
                    print(f"\r  {t:6.0f} s  {line}   ", end="", flush=True)
        except KeyboardInterrupt:
            print("\nInterrupted, analysing the collected data.")
        finally:
            ser.write(b"D,0\n")
    return records


def read_log(path):
    records = []
    with open(path, encoding="utf-8") as f:
        for row in f:
            t, _, line = row.strip().partition(" ")
            records.append((float(t), line))
    return records


def read_simavr(stream):
    """simavr prints the UART lines with colours and a '..' suffix; there are no timestamps."""
    records = []
    for row in stream:
        line = re.sub(r"\x1b\[[0-9;]*m", "", row).strip().rstrip(".")
        if line:
            records.append((0.0, line))
    return records


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("--duration", type=float, default=600, help="measurement duration in seconds")
    ap.add_argument("--hold-time", type=int, help="set the lamp's hold time (s), e.g. 20, so that "
                    "the fade-out and wake-up animations are included in the measurement")
    ap.add_argument("--file", help="analyse a previously saved log")
    ap.add_argument("--simavr", action="store_true", help="read simavr's output from stdin")
    args = ap.parse_args()

    if args.simavr:
        records, wall = read_simavr(sys.stdin), False
    elif args.file:
        records, wall = read_log(args.file), True
    else:
        port = args.port
        if not port:
            sys.path.insert(0, __file__.rsplit("validation", 1)[0] + "dashboard")
            from dashboard import find_port
            port = find_port()
        log_path = datetime.now().strftime("validation_timing_%Y-%m-%d_%H%M.log")
        records, wall = measure(port, args.baud, args.duration, log_path, args.hold_time), True

    res, checks = analyze(records, wall_clock=wall)
    sys.exit(0 if report(res, checks) else 1)


if __name__ == "__main__":
    main()
