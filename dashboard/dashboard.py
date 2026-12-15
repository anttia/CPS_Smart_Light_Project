#!/usr/bin/env python3
"""Lux lamp PC dashboard.

Reads lines from the Arduino over the USB serial port in the form
    pir,light,brightness,target,state,voltage_mV,current_mA,power_mW,seq*HH   (firmware/lux_lamp)
where seq grows on every line and HH is a checksum (the XOR of all bytes before the '*'
character). A line whose sum does not match is rejected, and lost lines are counted from the
gaps in the sequence numbers. The results are shown on the System tab. Also understands the forms
    pir,light,brightness,target,state,voltage_mV,current_mA,power_mW
or in older forms
    pir,light,brightness,voltage_mV,current_mA,power_mW
    pir,light                                                     (firmware/light_motion_usb)
and shows:
  - when a person was last detected and the lamp's state
  - the light sensor value, the target and the LED strip brightness as a chart
  - the voltage, current and power measured by the INA219, and the accumulated energy

The charts' time range can be chosen with buttons (2 min – 12 h). For long time ranges
the means of 10-second periods are shown, and in the power chart a light band shows the
smallest and largest power of the period. The power chart also has a moving average whose
window grows with the time range (2 min: 10 s, 15 min: 1 min, 1 h: 5 min, 3 h: 15 min,
12 h: 1 h), so that the power trend stands out from the variation caused by PWM and the control.
At start-up the dashboard loads the previous 12 hours of measurements from the
dashboard/measurements/measurement_*.csv files, so the history is kept even when the
dashboard is restarted.

The slider sets the target in light sensor units: the Arduino adjusts the LED strip's
brightness so that the sensor reading stays at the target. The dashboard sends the
target (T), the hold time (H) and, if given, the controller gain (K) every time the
connection is opened, and again if the target reported by the Arduino does not match the slider.

The window has two tabs: "Lamp" shows the charts described above. "System"
shows the firmware's own timing metrics: the dashboard turns them on with the command D,1, and
the Arduino sends once a second the line
    #diag,ticks,missed,max_latency_us,load_permille[,pir_events,pir_latency_max_us]
The tab shows the CPU load and the largest latency from tick to work over time,
the missed ticks, the PIR latency (if the firmware measures it), the telemetry rate and the
firmware version.

If the serial port cannot be opened or the data stops coming, the dashboard shows a red
notice about it and tries to reconnect automatically.

All received data is also saved to a CSV file.

Usage:
    pip install pyserial matplotlib
    python dashboard.py                 # finds the Arduino's serial port automatically
    python dashboard.py --port COM3     # or the port by hand (Linux: /dev/ttyACM0)
    python dashboard.py --demo          # test data without an Arduino (3 h of ready-made history)
    python dashboard.py --no-history    # do not load earlier measurements
    python dashboard.py --hold-time 20  # short hold time for testing (default 60 s)
    python dashboard.py stop            # close the running dashboard (frees the serial port)

A running dashboard listens for a stop command on the local TCP port
CONTROL_PORT (127.0.0.1 only). "stop" waits until the dashboard has closed,
so after it the serial port is free, for example for uploading firmware.
"""
import argparse
import bisect
import csv
import glob
import os
import math
import random
import socket
import sys
import threading
import time
from collections import deque
from datetime import datetime

import matplotlib.pyplot as plt
from matplotlib.figure import Figure
from matplotlib.patches import Patch

RAW_S = 900              # raw data (5 samples/s) is kept for this long
RAW_GAP_S = 2.0          # a pause in the raw data longer than this breaks the curve
LONG_S = 12 * 3600       # long history in 10 s periods
BUCKET_S = 10            # period length of the long history
RANGES = [("2 min", 120), ("15 min", 900), ("1 h", 3600), ("3 h", 3 * 3600), ("12 h", 12 * 3600)]
TICK_STEP = {120: 20, 900: 120, 3600: 600, 3 * 3600: 1800, 12 * 3600: 7200}   # time axis tick spacing (s)
MA_WINDOW = {120: 10, 900: 60, 3600: 300, 3 * 3600: 900, 12 * 3600: 3600}  # window of the power moving average (s)
LONG_KEYS = ("t", "light", "bright", "pir", "pmean", "pmin", "pmax", "energy", "dur")
ADC_MAX = 1023
UPDATE_S = 2.0           # view refresh interval (--refresh): drawing the whole figure takes ~200 ms, so
                         # frequent refreshes tie up the UI (the data is still saved 5 times a second)
NO_DATA_S = 3           # a pause in the data this long is shown as an error
RETRY_S = 2              # how often reopening the port is tried
SEND_MIN_INTERVAL_S = 0.15   # slider commands at most this often
RESEND_S = 1.0           # the command is resent if the Arduino has not taken it into use
DEFAULT_TARGET = 150     # target in light sensor units
TARGET_MAX = ADC_MAX     # the slider's upper limit: the sensor's whole range, so that the light can be turned on
                         # even in a bright room (a target above what is reachable = full brightness)
ANIM_S = 10.0            # animation duration (same as the firmware's LAMP_ANIM_MS)
MAX_POWER_W = 3.16       # the strip's power at full brightness (100 %), measured with the INA219
                         # on 9.12.2026 with the script validation/measure_max_power.py (35 LEDs,
                         # current budget 900 mA): the reference for consumption, see --max-power
DEMO_MAX_POWER_W = 4.22  # demo mode's simulated strip at full brightness (DemoSim: 859 mA × 4.91 V)
CONTROL_PORT = 47219     # local port on which the dashboard accepts the "stop" command
STOP_WAIT_S = 10         # how long "stop" waits for the dashboard to close
LOG_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "measurements")
                         # measurement logs (measurement_*.csv, demo_*.csv) in a subfolder of the dashboard,
                         # regardless of the folder the dashboard is started from
DIAG_WINDOW_S = 600      # time range of the System tab's charts (10 min)
DIAG_STALE_S = 5         # this long without a #diag line: the firmware does not send them
TICK_MS = 10             # the firmware's Timer1 tick
LOAD_COLOR = "#38bdf8"
LATENCY_COLOR = "#fbbf24"
STATE_NAMES = {0: "off (no motion)", 1: "control", 2: "fade-out animation", 3: "fade-in animation"}

# Dark theme
BG = "#111418"
PANEL = "#181c22"
TEXT = "#e6e9ef"
MUTED = "#9aa4b2"
GRID = "#2c333d"
LIGHT_COLOR = "#4ea1ff"
BRIGHT_COLOR = "#c084fc"
POWER_COLOR = "#f472b6"
TARGET_COLOR = "#34d399"
MOTION_COLOR = "#f59e0b"
ERROR_BG = "#5c1a1a"
ERROR_EDGE = "#ef4444"
ACTIVE = "#24508a"       # button of the selected time range


class State:
    """The latest measurements and control, shared between the reader thread and the UI."""

    def __init__(self):
        self.lock = threading.Lock()
        self.times = deque()
        self.light = deque()
        self.pir = deque()
        self.bright = deque()        # brightness reported by the Arduino (%) or None
        self.power = deque()         # power (mW) or None
        self.energy_s = deque()      # the sample's energy (mWh)
        self.dur_s = deque()         # time over which the sample's power was integrated (s)
        self.range_s = RANGES[0][1]  # the charts' time range
        self.long = {k: deque() for k in LONG_KEYS}   # means of 10 s periods
        self._bucket = None          # unfinished period
        self.latest = None           # latest sample (dict)
        self.last_seen = None        # time.time() of the latest motion
        self.last_data = None        # time.time() of the latest valid line
        self.connected_at = None
        self.status = "Waiting for data..."
        self.firmware = None         # the firmware's build time (V line) or None
        self.error = None            # visible error notice or None
        self.energy_mwh = 0.0
        self.energy_dur_s = 0.0      # time over which energy_mwh has been integrated (s): gaps are not included
        self.max_power_w = MAX_POWER_W   # reference: the strip at full brightness all the time
        self._last_power_t = None

        self.desired = DEFAULT_TARGET  # the slider's target (in light sensor units)
        self.hold_s = 60             # hold time in seconds
        self.warn_s = 15             # duration of the warning colour before turning off (0 = no warning)
        self.ki = None               # controller gain; None = the Arduino's default
        self.last_sent = None        # the target sent last
        self.last_send_t = 0.0
        self.need_config = False     # new connection: send all settings
        self.write = None            # function that sends a line to the Arduino
        self.stop_requested = threading.Event()   # "dashboard.py stop" asked to close
        self.diag = deque(maxlen=3600)  # (time, ticks, missed, latency_us, load_pm, pir_n, pir_latency_us)
        self.link = new_link_stats()     # serial link counters (checksum and sequence number)

    def add(self, t, sample, history=False):
        """Adds a sample. history=True: the sample is loaded from an earlier measurement, so it
        is not the latest reading and does not add to this run's energy."""
        with self.lock:
            power = sample["mw"] if sample["mw"] is not None and sample["mw"] >= 0 else None
            dt = energy = 0.0
            if power is not None:
                if self._last_power_t is not None:
                    dt = max(0.0, min(t - self._last_power_t, 2.0))   # no integration across a gap
                    energy = power * dt / 3600.0
                self._last_power_t = t
            self.times.append(t)
            self.light.append(sample["light"])
            self.pir.append(sample["pir"])
            self.bright.append(sample["bright"])
            self.power.append(power)
            self.energy_s.append(energy)
            self.dur_s.append(dt)
            self._add_to_bucket(t, sample, power, dt, energy)
            if not history:
                self.energy_mwh += energy
                self.energy_dur_s += dt
                self.latest = sample
                self.last_data = t
            if sample["pir"]:
                self.last_seen = t
            while self.times and self.times[0] < t - RAW_S:
                for d in (self.times, self.light, self.pir, self.bright, self.power,
                          self.energy_s, self.dur_s):
                    d.popleft()

    def _add_to_bucket(self, t, sample, power, dt, energy):
        key = int(t // BUCKET_S)
        b = self._bucket
        if b is not None and b["key"] != key:
            values = self._bucket_values(b)
            for k in LONG_KEYS:
                self.long[k].append(values[k])
            while self.long["t"][0] < values["t"] - LONG_S:
                for d in self.long.values():
                    d.popleft()
            b = None
        if b is None:
            b = self._bucket = dict(key=key, n=0, light=0, nb=0, bright=0, np=0, psum=0.0,
                                    pmin=None, pmax=None, pir=0, energy=0.0, dur=0.0)
        b["n"] += 1
        b["light"] += sample["light"]
        if sample["bright"] is not None:
            b["nb"] += 1
            b["bright"] += sample["bright"]
        if power is not None:
            b["np"] += 1
            b["psum"] += power
            b["pmin"] = power if b["pmin"] is None else min(b["pmin"], power)
            b["pmax"] = power if b["pmax"] is None else max(b["pmax"], power)
            b["energy"] += energy
            b["dur"] += dt
        if sample["pir"]:
            b["pir"] = 1

    @staticmethod
    def _bucket_values(b):
        return dict(t=(b["key"] + 0.5) * BUCKET_S, light=b["light"] / b["n"],
                    bright=b["bright"] / b["nb"] if b["nb"] else None, pir=b["pir"],
                    pmean=b["psum"] / b["np"] if b["np"] else None, pmin=b["pmin"], pmax=b["pmax"],
                    energy=b["energy"], dur=b["dur"])

    def set_range(self, span):
        with self.lock:
            self.range_s = span

    def _view(self, now):
        """Data of the selected time range: raw data for short, 10 s periods for long time ranges."""
        span = self.range_s
        if span <= RAW_S:
            times = list(self.times)
            i = bisect.bisect_left(times, now - span)
            return dict(t=times[i:], light=list(self.light)[i:], bright=list(self.bright)[i:],
                        pir=list(self.pir)[i:], pmean=list(self.power)[i:], pmin=None, pmax=None,
                        energy=list(self.energy_s)[i:], dur=list(self.dur_s)[i:],
                        gap=RAW_GAP_S, buckets=False)
        times = list(self.long["t"])
        i = bisect.bisect_left(times, now - span)
        view = {k: list(self.long[k])[i:] for k in LONG_KEYS}
        if self._bucket is not None:
            values = self._bucket_values(self._bucket)
            for k in LONG_KEYS:
                view[k].append(values[k])
        view.update(gap=1.5 * BUCKET_S, buckets=True)
        return view

    def set_connection(self, status, error=None, connected=False, write=None):
        with self.lock:
            self.status = status
            self.error = error
            self.firmware = None     # the Arduino restarts and sends a V line
            self.connected_at = time.time() if connected else None
            self.write = write
            self.last_sent = None             # new connection: the settings are sent again
            self.need_config = connected
            self.link = new_link_stats()       # the Arduino restarts: the numbering starts over

    def set_desired(self, value):
        with self.lock:
            self.desired = int(value)

    def add_diag(self, t, diag):
        with self.lock:
            self.diag.append((t,) + diag)

    def system_snapshot(self, now):
        """Data for the System tab: #diag lines and the telemetry rate."""
        with self.lock:
            diag = [d for d in self.diag if d[0] >= now - DIAG_WINDOW_S]
            recent = sum(1 for t in reversed(self.times) if t >= now - 10)
            return dict(diag=diag, firmware=self.firmware, latest=self.latest,
                        connected_at=self.connected_at, rate=recent / 10.0, link=dict(self.link))

    def count_frame(self, status, seq=None):
        """Records a received line: status "ok", "bad" (checksum does not match) or
        "plain" (old format without a checksum). A gap in the numbers = lost lines."""
        with self.lock:
            link = self.link
            if status == "bad":
                if link["synced"]:            # start-up garbage bytes before the first intact line are not counted
                    link["bad"] += 1
                return
            link["synced"] = True
            if status == "plain":
                link["plain"] += 1
                return
            link["ok"] += 1
            if seq is not None:
                if link["last_seq"] is not None:
                    link["lost"] += (seq - link["last_seq"] - 1) % 256
                link["last_seq"] = seq

    def restart_numbering(self):
        """The Arduino restarted (V line): the numbering starts from zero, no gap."""
        with self.lock:
            self.link["last_seq"] = None

    def snapshot(self, now):
        with self.lock:
            return dict(view=self._view(now), range_s=self.range_s, latest=self.latest,
                        last_seen=self.last_seen, last_data=self.last_data,
                        connected_at=self.connected_at, status=self.status, error=self.error,
                        energy_mwh=self.energy_mwh, energy_dur_s=self.energy_dur_s,
                        max_power_w=self.max_power_w, desired=self.desired)


def new_link_stats():
    return dict(ok=0, bad=0, lost=0, plain=0, last_seq=None, synced=False)


def frame_xor(text):
    """Checksum as in the firmware's protocol.h: the XOR of all bytes."""
    x = 0
    for b in text.encode("ascii", errors="replace"):
        x ^= b
    return x


def split_frame(line):
    """'data*HH' -> (data, "ok" | "bad"); a line without a checksum -> (line, "plain")."""
    line = line.strip()
    data, star, checksum = line.rpartition("*")
    if not star:
        return line, "plain"
    try:
        ok = len(checksum) == 2 and int(checksum, 16) == frame_xor(data)
    except ValueError:
        ok = False
    return data, "ok" if ok else "bad"


def make_frame(sample, seq):
    """Telemetry line in the same format as the firmware sends (demo and tests)."""
    data = ",".join(str(v) for v in (sample["pir"], sample["light"], sample["bright"],
                                     sample["target"], sample["state"], sample["mv"],
                                     sample["ma"], sample["mw"], seq))
    return f"{data}*{frame_xor(data):02X}"


def parse_line(line):
    """Returns a sample (dict), or None if the line is incomplete or broken."""
    parts = line.strip().split(",")
    seq = None
    if len(parts) == 9:                   # the last field is the line's sequence number
        seq = parts.pop()
        if not seq.isdigit() or int(seq) > 255:
            return None
        seq = int(seq)
    if len(parts) not in (2, 6, 8):
        return None
    try:
        values = [int(p) for p in parts]
    except ValueError:
        return None
    pir, light = values[0], values[1]
    if pir not in (0, 1) or not 0 <= light <= ADC_MAX:
        return None
    sample = dict(pir=pir, light=light, bright=None, target=None, state=None,
                  mv=None, ma=None, mw=None, seq=seq)
    if len(values) == 6:
        bright, mv, ma, mw = values[2:]
        target = state = None
    elif len(values) == 8:
        bright, target, state, mv, ma, mw = values[2:]
        if not 0 <= target <= ADC_MAX or state not in STATE_NAMES:
            return None
    else:
        return sample
    if not 0 <= bright <= 100:
        return None
    sample.update(bright=bright, target=target, state=state, mv=mv, ma=ma, mw=mw)
    return sample


def parse_diag(line):
    """'#diag,1200,0,12,41[,3,152]' -> (ticks, missed, latency_us, load_pm, pir_n, pir_latency_us).
    The PIR fields are None if the firmware does not send them. A broken line -> None."""
    parts = line.strip().split(",")
    if parts[0] != "#diag" or len(parts) not in (5, 7):
        return None
    try:
        values = [int(p) for p in parts[1:]]
    except ValueError:
        return None
    if len(values) == 4:
        values += [None, None]
    return tuple(values)


def explain_open_error(port, message):
    """Turns pyserial's error message into advice for the user."""
    text = message.lower()
    if "access is denied" in text or "busy" in text or "errno 16" in text:
        return (f"Cannot open serial port {port}: it is in use by another program.\n"
                "Close the Arduino IDE Serial Monitor (or another serial terminal).\n"
                "The dashboard reconnects automatically when the port is free.")
    if "permission denied" in text:
        return (f"No permission to open serial port {port}.\n"
                "Linux: add the user to the dialout group and log in again.")
    if "cannot find" in text or "no such file" in text or "filenotfound" in text:
        return (f"Serial port {port} not found.\n"
                "Is the Arduino connected over USB? Check the port name (--port).")
    return f"Cannot open serial port {port}:\n{message}"


def find_port():
    """Finds the likely serial port of the Arduino."""
    from serial.tools import list_ports
    ports = list(list_ports.comports())
    for p in ports:
        text = f"{p.description} {p.manufacturer or ''}".lower()
        if "arduino" in text or "ch340" in text or "medbg" in text:
            return p.device
    for p in ports:
        if "ACM" in p.device or "usbmodem" in p.device or "usbserial" in p.device:
            return p.device
    if len(ports) == 1:
        return ports[0].device
    names = ", ".join(p.device for p in ports) or "none"
    sys.exit(f"Arduino not found automatically. Ports: {names}. Give the port: --port COM3")


def log_sample(log, t, s):
    log.writerow([datetime.fromtimestamp(t).isoformat(timespec="milliseconds"),
                  s["pir"], s["light"], s["bright"], s["target"], s["state"],
                  s["mv"], s["ma"], s["mw"]])


def process_line(state, raw, log):
    """Handles one line from the Arduino: version, timing metrics or telemetry."""
    v = raw.find("V,")                    # there may be start-up garbage bytes at the beginning
    if v >= 0:
        with state.lock:
            state.firmware = raw[v + 2:].strip()   # the firmware's build time
        state.restart_numbering()
        return
    if raw.startswith("#diag"):
        diag = parse_diag(raw)
        if diag:
            state.add_diag(time.time(), diag)
        return
    if not raw.strip():
        return
    data, status = split_frame(raw)
    sample = parse_line(data) if status != "bad" else None
    if sample is None:
        # An intact checksum but impossible content is also counted as rejected
        state.count_frame("bad")
        return
    state.count_frame(status, sample["seq"])
    now = time.time()
    state.add(now, sample)
    log_sample(log, now, sample)


def serial_reader(port, baud, state, log):
    import serial
    while True:
        try:
            ser = serial.Serial(port, baud, timeout=1)
        except (serial.SerialException, OSError) as e:
            state.set_connection(f"Not connected: {port}", explain_open_error(port, str(e)))
            time.sleep(RETRY_S)
            continue

        write_lock = threading.Lock()

        def write(line):
            with write_lock:
                ser.write((line + "\n").encode("ascii"))

        state.set_connection(f"Connected: {port}", connected=True, write=write)
        try:
            with ser:
                while True:
                    raw = ser.readline().decode("ascii", errors="ignore")
                    process_line(state, raw, log)
        except (serial.SerialException, OSError) as e:
            state.set_connection(f"Not connected: {port}",
                                 f"Connection to serial port {port} was lost.\n"
                                 f"Has the USB cable come loose? ({e})")
            time.sleep(RETRY_S)


def start_control_server(state):
    """Listens for the stop command. Returns False if the port is already used by another dashboard."""
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        srv.bind(("127.0.0.1", CONTROL_PORT))
    except OSError:
        srv.close()
        return False
    srv.listen(1)

    def serve():
        while True:
            conn, _ = srv.accept()
            with conn:
                conn.settimeout(2)
                try:
                    command = conn.recv(64).decode("ascii", errors="ignore").strip()
                    if command == "stop":
                        conn.sendall(b"ok\n")
                        state.stop_requested.set()
                    elif command:
                        conn.sendall(b"unknown command\n")
                except OSError:
                    pass      # e.g. the "stop" command's check connection, which closes immediately

    threading.Thread(target=serve, daemon=True).start()
    return True


def send_stop():
    """Asks the running dashboard to close and waits until it has closed."""
    try:
        with socket.create_connection(("127.0.0.1", CONTROL_PORT), timeout=2) as conn:
            conn.sendall(b"stop\n")
            reply = conn.recv(64).decode("ascii", errors="ignore").strip()
    except OSError:
        print("Dashboard is not running.")
        return 1
    if reply != "ok":
        print(f"Unexpected reply: {reply!r}")
        return 1
    # Once the process has closed, the port no longer accepts connections and the serial port is free
    deadline = time.time() + STOP_WAIT_S
    while time.time() < deadline:
        try:
            socket.create_connection(("127.0.0.1", CONTROL_PORT), timeout=0.5).close()
        except OSError:
            print("Dashboard closed.")
            return 0
        time.sleep(0.2)
    print(f"Dashboard accepted the command but did not close within {STOP_WAIT_S} s.")
    return 1


class DemoSim:
    """Simulated lamp: the ambient light varies (slow variation and fast ripple), a person
    is sometimes present and sometimes away, and the lamp adjusts the brightness to the target
    in the same way as the Arduino."""

    def __init__(self, start):
        self.target, self.hold = DEFAULT_TARGET, 60.0
        self.level, self.state, self.light = 0.0, 1, 60.0
        self.pir_until, self.last_motion, self.anim_start, self.anim_level = 0.0, start, 0.0, 0.0
        self.present, self.switch_at = True, start + random.uniform(600, 2400)

    def command(self, line):
        cmd, _, value = line.partition(",")
        if cmd == "T":
            self.target = int(value)
        elif cmd == "H":
            self.hold = float(value)

    def step(self, now):
        if now >= self.switch_at:              # the person leaves or returns
            self.present = not self.present
            self.switch_at = now + (random.uniform(600, 2400) if self.present
                                    else random.uniform(300, 1500))
        if self.present and random.random() < 0.004:
            self.pir_until = now + random.uniform(3, 10)
        pir = 1 if now < self.pir_until else 0
        if pir:
            self.last_motion = now
        if self.state == 1 and now - self.last_motion > self.hold:
            self.state, self.anim_start, self.anim_level = 2, now, self.level
        elif self.state == 2 and pir:          # the wake-up continues from the same point
            elapsed = min(now - self.anim_start, ANIM_S)
            self.state, self.anim_start = 3, now - (ANIM_S - elapsed)
        elif self.state == 0 and pir:
            self.state, self.anim_start, self.anim_level = 3, now, max(self.level, 30.0)
        elif self.state in (2, 3) and now - self.anim_start >= ANIM_S:
            if self.state == 3:
                self.level = self.anim_level
            self.state = 0 if self.state == 2 else 1
        if self.state == 1:
            shown = self.level
        elif self.state == 0:
            shown = 0.0
        else:
            phase = min(now - self.anim_start, ANIM_S) / ANIM_S
            shown = self.anim_level * anim_fraction(phase if self.state == 3 else 1 - phase)
        ambient = max(0.0, 80 + 45 * math.sin(now / 2400) + 8 * math.sin(now / 60))
        self.light += (ambient + 2.0 * shown + random.gauss(0, 2) - self.light) / 4
        if self.state == 1:
            err = self.target - self.light
            if abs(err) > 3:
                self.level = max(0.0, min(100.0, self.level + 0.3 * err))
        ma = int(35 + 8.2 * shown)
        mv = int(5000 - 0.1 * ma)
        return dict(pir=pir, light=int(max(0, min(ADC_MAX, self.light))), bright=int(round(shown)),
                    target=self.target, state=self.state, mv=mv, ma=ma, mw=int(mv * ma / 1000))


def anim_fraction(phase, n=35, edge=0.4):
    """The strip's mean brightness at animation phase 0–1 relative to the animation's brightness
    (same shape as the firmware's lamp_led_pm)."""
    reach = phase * (1 + edge)
    total = 0.0
    for i in range(n):
        d = abs(2 * i - (n - 1)) / (n - 1)
        f = min(1.0, max(0.0, (reach - d) / edge))
        total += f * f
    return total / n


def demo_reader(state, log, sim):
    state.set_connection("Demo mode: simulated data", connected=True, write=sim.command)
    with state.lock:
        state.firmware = "demo"
    start, next_diag, pir_n, pir_max, last_pir = time.time(), time.time() + 1, 0, 0, 0
    seq = 0
    while True:
        now = time.time()
        sample = sim.step(now)
        process_line(state, make_frame(sample, seq), log)   # same path as the serial port's lines
        seq = (seq + 1) % 256
        if sample["pir"] and not last_pir:          # simulated PIR latency at the start of motion
            pir_n += 1
            pir_max = max(pir_max, random.randint(50, 9500))
        last_pir = sample["pir"]
        if now >= next_diag:                        # simulated #diag line once a second
            anim = sample["state"] in (2, 3)
            load = random.randint(250, 360) if anim else random.randint(35, 50)
            lat = random.randint(800, 2500) if anim else random.randint(12, 40)
            state.add_diag(now, (int((now - start) * 100), 0, lat, load, pir_n, pir_max))
            next_diag += 1
        time.sleep(0.2)


def load_history(state, paths, now):
    """Loads the last 12 hours of earlier measurements from CSV files. Returns the number of samples."""
    def num(row, key):
        try:
            return int(row[key])
        except (KeyError, TypeError, ValueError):
            return None

    rows = []
    for path in paths:
        try:
            with open(path, newline="", encoding="utf-8") as f:
                for row in csv.DictReader(f):
                    try:
                        t = datetime.fromisoformat(row["time"]).timestamp()
                    except (KeyError, TypeError, ValueError):
                        continue
                    if not now - LONG_S <= t <= now:
                        continue
                    sample = dict(pir=num(row, "pir"), light=num(row, "light"),
                                  bright=num(row, "brightness_pct"), target=num(row, "target"),
                                  state=num(row, "state"), mv=num(row, "voltage_mV"),
                                  ma=num(row, "current_mA"), mw=num(row, "power_mW"))
                    if sample["pir"] is not None and sample["light"] is not None:
                        rows.append((t, sample))
        except (OSError, UnicodeDecodeError, csv.Error) as e:
            print(f"Could not read history from {path}: {e}")
    rows.sort(key=lambda r: r[0])
    for t, sample in rows:
        state.add(t, sample, history=True)
    return len(rows)


def with_gaps(xs, ys, max_gap):
    """Turns None values into NaN and adds a NaN point at gaps in the data, so that the curve breaks."""
    out_x, out_y = [], []
    prev = None
    for x, y in zip(xs, ys):
        if prev is not None and x - prev > max_gap:
            out_x.append((prev + x) / 2)
            out_y.append(math.nan)
        out_x.append(x)
        out_y.append(math.nan if y is None else y)
        prev = x
    return out_x, out_y


def moving_average(xs, ys, window, max_gap):
    """Centred moving average: the value of each point is the mean of the points in the window
    [x - window/2, x + window/2]. The window does not extend across a gap in the data (gap > max_gap), so on
    both sides of a gap the mean is computed only from the points of its own segment. None values are skipped."""
    out = [None] * len(ys)
    start = 0
    while start < len(xs):
        end = start + 1          # segment xs[start:end] that has no gap
        while end < len(xs) and xs[end] - xs[end - 1] <= max_gap:
            end += 1
        sums, counts = [0.0], [0]   # cumulative sums within the segment
        for y in ys[start:end]:
            sums.append(sums[-1] + (y if y is not None else 0.0))
            counts.append(counts[-1] + (y is not None))
        lo = hi = start
        for i in range(start, end):
            while xs[lo] < xs[i] - window / 2:
                lo += 1
            while hi < end and xs[hi] <= xs[i] + window / 2:
                hi += 1
            n = counts[hi - start] - counts[lo - start]
            if ys[i] is not None and n:
                out[i] = (sums[hi - start] - sums[lo - start]) / n
        start = end
    return out


def fmt_window(seconds):
    if seconds >= 3600:
        return f"{seconds // 3600} h"
    if seconds >= 60:
        return f"{seconds // 60} min"
    return f"{seconds} s"


def fmt_num(value, decimals):
    return f"{value:.{decimals}f}"


def fmt_energy(mwh):
    return f"{fmt_num(mwh / 1000, 2)} Wh" if mwh >= 1000 else f"{fmt_num(mwh, 1)} mWh"


def fmt_duration(seconds):
    minutes = int(seconds // 60)
    if minutes >= 60:
        return f"{minutes // 60} h {minutes % 60:02d} min"
    return f"{minutes} min {int(seconds % 60):02d} s"


def energy_share(energy_mwh, dur_s, max_power_w):
    """The energy used as a percentage of what the strip would use at full brightness
    over the same time. None if there is no reference yet."""
    full_mwh = max_power_w * 1000 * dur_s / 3600
    return 100 * energy_mwh / full_mwh if full_mwh > 0 else None


def set_time_axis(axes, span, now):
    """For a short time range seconds from now, for long ones clock times at even intervals."""
    step = TICK_STEP[span]
    if span <= 120:
        ticks = list(range(-span, 1, step))
        labels = [str(t) for t in ticks]
        xlabel = "time (s, 0 = now)"
    else:
        offset = datetime.fromtimestamp(now).astimezone().utcoffset().total_seconds()
        first = math.ceil((now - span + offset) / step) * step - offset
        ticks, labels = [], []
        t = first
        while t <= now:
            ticks.append(t - now)
            labels.append(datetime.fromtimestamp(t).strftime("%H:%M"))
            t += step
        xlabel = "time of day"
    for a in axes:
        a.set_xlim(-span, 0)
        a.set_xticks(ticks)
        a.set_xticklabels(labels)
    axes[-1].set_xlabel(xlabel, color=MUTED)


def warning_text(lamp_state, last_seen, state, now):
    """Countdown to turning off while the strip shows the warning colour (same rule as the firmware's
    lamp_warning: the last warn_s seconds of the hold time and the whole fade-out animation)."""
    if not state.warn_s:
        return ""
    if lamp_state == 2:
        return "    Amber: turning off"
    if lamp_state != 1 or last_seen is None:
        return ""
    left = state.hold_s - (now - last_seen)
    if left <= min(state.warn_s, state.hold_s):
        return f"    Amber: off in {max(0, math.ceil(left))} s"
    return ""


def format_last_seen(last_seen, now):
    if last_seen is None:
        return "No person detected yet"
    ago = int(now - last_seen)
    clock = datetime.fromtimestamp(last_seen).strftime("%H:%M:%S")
    if ago < 1:
        return f"Person detected now ({clock})"
    if ago < 60:
        return f"Person last detected {clock} ({ago} s ago)"
    return f"Person last detected {clock} ({ago // 60} min {ago % 60} s ago)"


def style_axis(ax):
    ax.set_facecolor(PANEL)
    ax.tick_params(colors=MUTED)
    for spine in ax.spines.values():
        spine.set_color(GRID)
    ax.grid(color=GRID, alpha=0.8)


def build_figure(state):
    plt.style.use("dark_background")
    fig = Figure(figsize=(9.5, 7.8))
    ax_info, ax, ax_p = fig.subplots(3, 1, gridspec_kw={"height_ratios": [1.4, 3, 1.8]})
    fig.patch.set_facecolor(BG)
    fig.subplots_adjust(left=0.09, right=0.91, top=0.97, bottom=0.08, hspace=0.35)

    ax_info.axis("off")
    art = {}
    art["seen"] = ax_info.text(0.0, 0.88, "", fontsize=14, fontweight="bold", color=TEXT,
                               transform=ax_info.transAxes)
    art["mode"] = ax_info.text(0.0, 0.62, "", fontsize=12, color=TEXT, transform=ax_info.transAxes)
    art["light"] = ax_info.text(0.0, 0.38, "", fontsize=12, color=TEXT, transform=ax_info.transAxes)
    art["power_text"] = ax_info.text(0.0, 0.14, "", fontsize=12, color=TEXT, transform=ax_info.transAxes)
    art["status"] = ax_info.text(0.0, -0.08, "", fontsize=9, color=MUTED, transform=ax_info.transAxes)
    # The energy used in large text in the top right corner and its share of the full-brightness consumption.
    # Same rows as the texts on the left; the left rows extend to about 70 % of the width.
    art["energy_big"] = ax_info.text(1.0, 0.88, "", ha="right", fontsize=24, fontweight="bold",
                                     color=POWER_COLOR, transform=ax_info.transAxes)
    art["energy_share"] = ax_info.text(1.0, 0.62, "", ha="right", fontsize=14, fontweight="bold",
                                       color=TEXT, transform=ax_info.transAxes)
    art["energy_note"] = ax_info.text(1.0, 0.38, "", ha="right", fontsize=9, color=MUTED,
                                      transform=ax_info.transAxes)

    # Light sensor and target (left axis), LED brightness (right axis)
    style_axis(ax)
    (art["line"],) = ax.plot([], [], color=LIGHT_COLOR, linewidth=1.8, label="light sensor")
    art["target"] = ax.axhline(state.desired, color=TARGET_COLOR, linewidth=1.5, linestyle="--",
                               label="target")
    ax.set_ylim(0, 300)
    ax.set_ylabel("light sensor reading (ADC)", color=MUTED)
    ax_b = ax.twinx()
    ax_b.set_ylim(0, 105)
    ax_b.set_ylabel("LED brightness (%)", color=MUTED)
    ax_b.tick_params(colors=MUTED)
    (art["bright_line"],) = ax_b.plot([], [], color=BRIGHT_COLOR, linewidth=1.4, alpha=0.9,
                                      drawstyle="steps-post", label="LED brightness")
    ax.legend(handles=[art["line"], art["target"], art["bright_line"],
                       Patch(color=MOTION_COLOR, alpha=0.3, label="motion detected")],
              loc="upper left", facecolor=PANEL, edgecolor=GRID, labelcolor=TEXT)

    # INA219: power
    style_axis(ax_p)
    (art["power_line"],) = ax_p.plot([], [], color=POWER_COLOR, linewidth=1.0, alpha=0.45)
    (art["ma_line"],) = ax_p.plot([], [], color=POWER_COLOR, linewidth=2.2)
    ax_p.set_ylim(0, 1)
    ax_p.set_ylabel("strip power (W)", color=MUTED)
    art["power_legend"] = None
    art["power_legend_key"] = None
    art["power_stats"] = ax_p.text(0.01, 0.95, "", transform=ax_p.transAxes, va="top",
                                   fontsize=9.5, color=TEXT,
                                   bbox=dict(boxstyle="round,pad=0.3", facecolor=PANEL,
                                             edgecolor=GRID, alpha=0.9))
    set_time_axis((ax, ax_p), state.range_s, time.time())
    # The time range buttons and the target slider are Tkinter controls (build_controls)

    # The error notice is shown over the charts only when something is wrong
    art["error"] = fig.text(0.5, 0.5, "", ha="center", va="center", fontsize=13, fontweight="bold",
                            color="white", zorder=10, linespacing=1.6,
                            bbox=dict(boxstyle="round,pad=0.9", facecolor=ERROR_BG,
                                      edgecolor=ERROR_EDGE, linewidth=2))
    art["error"].set_visible(False)
    return fig, ax, ax_b, ax_p, art


def build_controls(parent, state, redraw):
    """The time range buttons, the target slider and the "Use current reading" button
    as Tkinter's own controls below the chart. They used to be matplotlib widgets, which
    redrew the whole figure on every change (120–180 ms): the slider stuttered, and the
    time range changed only at the next refresh (up to 2 s of delay). The Tkinter controls
    react immediately, and the chart is redrawn only when the time range changes."""
    import tkinter as tk
    from tkinter import ttk

    bar = tk.Frame(parent, bg=BG, padx=16, pady=8)
    bar.pack(side="bottom", fill="x")        # before the chart, so that the bar is not left below the window
    label = dict(bg=BG, fg=TEXT, width=11, anchor="w")
    button = dict(bg=PANEL, fg=TEXT, activebackground=GRID, activeforeground=TEXT, relief="flat",
                  bd=0, padx=12, pady=4, highlightthickness=0, cursor="hand2")

    # Time range selection: the chart is redrawn immediately, not only at the next refresh
    row = tk.Frame(bar, bg=BG)
    row.pack(fill="x", pady=(0, 6))
    tk.Label(row, text="Time range", **label).pack(side="left")
    buttons = {}

    def mark_active():
        for span, b in buttons.items():
            b.configure(bg=ACTIVE if span == state.range_s else PANEL)

    def select_range(span):
        state.set_range(span)
        mark_active()
        redraw()

    for text, span in RANGES:
        b = tk.Button(row, text=text, command=lambda span=span: select_range(span), **button)
        b.pack(side="left", padx=(0, 6))
        buttons[span] = b
    mark_active()

    # Target slider: the value is sent to the Arduino immediately
    row = tk.Frame(bar, bg=BG)
    row.pack(fill="x")
    tk.Label(row, text="Target", **label).pack(side="left")

    def set_target(value):
        state.set_desired(int(float(value)))
        now = time.time()
        sync_settings(state, state.snapshot(now), now)

    # the ttk slider's handle and trough colours can be set separately (in tk.Scale the handle has the background colour)
    style = ttk.Style(parent)
    style.configure("Target.Horizontal.TScale", background=TARGET_COLOR, troughcolor=GRID,
                    bordercolor=GRID, lightcolor=GRID, darkcolor=GRID)
    value = tk.Label(row, text=str(state.desired), bg=BG, fg=TEXT, width=4, anchor="e")
    value.pack(side="left", padx=(0, 8))
    last = {"v": state.desired}

    def on_scale(raw):
        v = int(round(float(raw)))
        value.configure(text=str(v))
        if v != last["v"]:                    # ttk.Scale gives floats: only changes are sent
            last["v"] = v
            set_target(v)

    scale = ttk.Scale(row, from_=0, to=TARGET_MAX, orient="horizontal",
                      style="Target.Horizontal.TScale", length=420)
    scale.set(state.desired)
    scale.configure(command=on_scale)        # only after the initial value: start-up sends nothing
    scale.pack(side="left", fill="x", expand=True, padx=(0, 12))

    def use_current():
        latest = state.snapshot(time.time())["latest"]
        if latest:
            v = min(TARGET_MAX, latest["light"])
            scale.set(v)
            on_scale(v)                       # ttk.Scale.set does not call the command

    tk.Button(row, text="Use current reading", command=use_current, **button).pack(side="left")
    tk.Label(bar, text="The slider sets the target in light sensor units. The Arduino adjusts the "
             "LED strip brightness until the sensor reading matches the target.",
             bg=BG, fg=MUTED, anchor="w").pack(fill="x", pady=(4, 0))


def sync_settings(state, snap, now):
    """Sends the target to the Arduino until the Arduino reports that it uses it.
    At the start of a new connection the hold time and the controller gain are sent too."""
    latest = snap["latest"]
    if state.write is None or latest is None or latest["target"] is None:
        return
    want = snap["desired"]
    try:
        if state.need_config:
            state.write("D,1")                # timing metrics for the System tab
            state.write(f"H,{state.hold_s}")
            state.write(f"W,{state.warn_s}")
            if state.ki is not None:
                state.write(f"K,{state.ki}")
            state.need_config = False
        if latest["target"] == want:
            return
        changed = state.last_sent != want
        wait = SEND_MIN_INTERVAL_S if changed else RESEND_S
        if now - state.last_send_t >= wait:
            state.write(f"T,{want}")
            state.last_sent = want
            state.last_send_t = now
    except Exception:     # the connection was just lost; the reader thread reports it
        pass


def update_power_legend(ax_p, art, buckets, window):
    """Legend of the power chart: rebuilt only when the time range changes."""
    key = (buckets, window)
    if art["power_legend_key"] == key:
        return
    if art["power_legend"] is not None:
        art["power_legend"].remove()
    art["power_line"].set_label("mean per 10 s" if buckets else "measured (5/s)")
    art["ma_line"].set_label(f"moving average {fmt_window(window)}")
    handles = [art["power_line"], art["ma_line"]]
    if buckets:
        handles.append(Patch(color=POWER_COLOR, alpha=0.15, label="min–max per 10 s"))
    art["power_legend"] = ax_p.legend(handles=handles, loc="upper right", facecolor=PANEL,
                                      edgecolor=GRID, labelcolor=TEXT, fontsize=8.5)
    art["power_legend_key"] = key


def make_updater(state, ax, ax_b, ax_p, art):
    fills = {"motion": None, "band": None}

    def update():
        now = time.time()
        s = state.snapshot(now)
        v, span = s["view"], s["range_s"]
        latest = s["latest"]
        rel = [t - now for t in v["t"]]
        gap = v["gap"]

        # Light sensor, target and LED brightness
        x, light = with_gaps(rel, v["light"], gap)
        art["line"].set_data(x, light)
        target = latest["target"] if latest and latest["target"] is not None else s["desired"]
        art["target"].set_ydata([target, target])
        top = min(ADC_MAX, max(300, max(v["light"], default=0) * 1.2, target * 1.2))
        ax.set_ylim(0, top)
        art["bright_line"].set_data(*with_gaps(rel, v["bright"], gap))
        art["bright_line"].set_drawstyle("default" if v["buckets"] else "steps-post")

        # Power: for long time ranges the mean and the range
        to_w = lambda values: [None if p is None else p / 1000 for p in values]
        power_w = to_w(v["pmean"])
        x, pmean = with_gaps(rel, power_w, gap)
        art["power_line"].set_data(x, pmean)
        window = MA_WINDOW.get(span, max(10, span // 15))
        art["ma_line"].set_data(*with_gaps(rel, moving_average(rel, power_w, window, gap), gap))
        for key, fill in fills.items():
            if fill is not None:
                fill.remove()
                fills[key] = None
        if v["buckets"]:
            _, lo = with_gaps(rel, to_w(v["pmin"]), gap)
            _, hi = with_gaps(rel, to_w(v["pmax"]), gap)
            fills["band"] = ax_p.fill_between(x, lo, hi, color=POWER_COLOR, alpha=0.15, linewidth=0)
        update_power_legend(ax_p, art, v["buckets"], window)
        peaks = [p for p in (v["pmax"] if v["buckets"] else v["pmean"]) if p is not None]
        ax_p.set_ylim(0, max(1.0, max(peaks, default=0) / 1000 * 1.5))   # room for the legends
        energy, dur = sum(v["energy"]), sum(v["dur"])
        if dur > 0:
            art["power_stats"].set_text(
                f"Visible range: mean power {fmt_num(energy * 3.6 / dur, 2)} W    "
                f"max {fmt_num(max(peaks) / 1000, 2)} W    energy {fmt_energy(energy)}")
        else:
            art["power_stats"].set_text("No power measurements in the visible range")

        # Motion
        x, pir = with_gaps(rel, v["pir"], gap)
        fills["motion"] = ax.fill_between(x, 0, top, where=[p == 1 for p in pir],
                                          step="mid" if v["buckets"] else "post",
                                          color=MOTION_COLOR, alpha=0.3, linewidth=0)
        set_time_axis((ax, ax_p), span, now)

        art["seen"].set_text(format_last_seen(s["last_seen"], now))
        if latest:
            if latest["state"] is not None:
                art["mode"].set_text(f"Lamp state: {STATE_NAMES[latest['state']]}    "
                                     f"Hold time: {state.hold_s} s"
                                     + warning_text(latest["state"], s["last_seen"], state, now))
            else:
                art["mode"].set_text("Lamp state: unknown (old firmware)")
            motion = "yes" if latest["pir"] else "no"
            bright = f"{latest['bright']} %" if latest["bright"] is not None else "–"
            art["light"].set_text(f"Light: {latest['light']} / target {target}    "
                                  f"LED brightness: {bright}    Motion: {motion}")
            if latest["mw"] is None:
                art["power_text"].set_text("INA219: no data (firmware sends sensors only)")
            elif latest["mw"] < 0:
                art["power_text"].set_text("INA219 not responding: check VCC, GND, SDA (A4) and SCL (A5)")
            else:
                art["power_text"].set_text(
                    f"Voltage: {fmt_num(latest['mv'] / 1000, 2)} V    Current: {latest['ma']} mA    "
                    f"Power: {fmt_num(latest['mw'] / 1000, 2)} W")
        else:
            art["mode"].set_text("")
            art["light"].set_text("Light: –")
            art["power_text"].set_text("")
        share = energy_share(s["energy_mwh"], s["energy_dur_s"], s["max_power_w"])
        art["energy_big"].set_text(fmt_energy(s["energy_mwh"]))
        if share is None:
            art["energy_share"].set_text("– % of max")
            art["energy_note"].set_text("energy since start")
        else:
            art["energy_share"].set_text(f"{fmt_num(share, 1)} % of max")
            art["energy_note"].set_text(f"max = {fmt_num(s['max_power_w'], 2)} W × "
                                        f"{fmt_duration(s['energy_dur_s'])}")
        firmware = state.firmware
        art["status"].set_text(s["status"] + (f"    Firmware built: {firmware}" if firmware else ""))

        # The port is open, but no data comes: wrong program, wrong speed or the board is stuck
        error = s["error"]
        if error is None and s["connected_at"] is not None:
            last = s["last_data"]
            since = now - (last if last and last > s["connected_at"] else s["connected_at"])
            if since > NO_DATA_S:
                error = (f"No data from the Arduino for {int(since)} s.\n"
                         "Is the right program on the board, at 9600 baud?")

        art["error"].set_visible(error is not None)
        if error is not None:
            art["error"].set_text(error)

    return update


def build_system_figure():
    """System tab: the firmware's timing metrics (#diag lines)."""
    fig = Figure(figsize=(9.5, 9.2))
    ax_info, ax_load, ax_lat = fig.subplots(3, 1, gridspec_kw={"height_ratios": [1.6, 2.2, 2.2]})
    fig.patch.set_facecolor(BG)
    fig.subplots_adjust(left=0.09, right=0.91, top=0.97, bottom=0.07, hspace=0.4)
    ax_info.axis("off")
    art = {}
    art["title"] = ax_info.text(0.0, 0.95, "Firmware timing and load", fontsize=14,
                                fontweight="bold", color=TEXT, transform=ax_info.transAxes)
    for i, key in enumerate(["line1", "line2", "line3", "line4", "line5"]):
        art[key] = ax_info.text(0.0, 0.72 - i * 0.19, "", fontsize=11.5, color=TEXT,
                                transform=ax_info.transAxes)
    art["note"] = ax_info.text(0.0, -0.22, "", fontsize=9, color=MUTED, transform=ax_info.transAxes)

    style_axis(ax_load)
    (art["load"],) = ax_load.plot([], [], color=LOAD_COLOR, linewidth=1.6)
    ax_load.set_xlim(-DIAG_WINDOW_S / 60, 0)
    ax_load.set_ylim(0, 100)
    ax_load.set_ylabel("CPU load (%)", color=MUTED)
    ax_load.set_title("Share of time the main loop is working (the rest is idle waiting)",
                      fontsize=10, color=MUTED, loc="left")

    style_axis(ax_lat)
    (art["latency"],) = ax_lat.plot([], [], color=LATENCY_COLOR, linewidth=1.6,
                                    drawstyle="steps-post", label="max latency from tick to work")
    art["limit"] = ax_lat.axhline(TICK_MS, color=ERROR_EDGE, linewidth=1.2, linestyle="--",
                                  label=f"limit: one tick ({TICK_MS} ms)")
    ax_lat.set_xlim(-DIAG_WINDOW_S / 60, 0)
    ax_lat.set_ylim(0, TICK_MS * 1.3)
    ax_lat.set_ylabel("latency (ms)", color=MUTED)
    ax_lat.set_xlabel("time (min, 0 = now)", color=MUTED)
    ax_lat.legend(loc="upper left", facecolor=PANEL, edgecolor=GRID, labelcolor=TEXT, fontsize=9)
    return fig, ax_load, ax_lat, art


def make_system_updater(state, ax_load, ax_lat, art):
    def update():
        now = time.time()
        s = state.system_snapshot(now)
        diag = s["diag"]
        rel = [(d[0] - now) / 60 for d in diag]
        art["load"].set_data(rel, [d[4] / 10 for d in diag])
        lat_ms = [d[3] / 1000 for d in diag]
        art["latency"].set_data(rel, lat_ms)
        ax_lat.set_ylim(0, max(TICK_MS * 1.3, max(lat_ms, default=0) * 1.2))

        latest = s["latest"]
        if latest is None or latest["mw"] is None:
            ina = "no data"
        elif latest["mw"] < 0:
            ina = "not responding"
        else:
            ina = "OK"
        art["line1"].set_text(f"Firmware built: {s['firmware'] or '–'}    "
                              f"Telemetry: {fmt_num(s['rate'], 1)} lines/s (target 5)    "
                              f"INA219: {ina}")
        fresh = diag and now - diag[-1][0] <= DIAG_STALE_S
        if not diag or not fresh:
            waited = s["connected_at"] is not None and now - s["connected_at"] > DIAG_STALE_S
            for key in ("line2", "line3", "line4"):
                art[key].set_text("")
            art["line2"].set_text("No timing metrics (#diag) received." if waited else
                                  "Waiting for timing metrics...")
            art["line3"].set_text("The firmware is older than the Timer1 version or does not support the D command."
                                  if waited else "")
        else:
            last = diag[-1]
            missed = last[2] - diag[0][2]
            loads = [d[4] / 10 for d in diag]
            art["line2"].set_text(f"Timer1 tick {TICK_MS} ms:    missed ticks {missed}, "
                                  f"max latency from tick to work {fmt_num(max(lat_ms), 2)} ms "
                                  f"(last {max(1, round((last[0] - diag[0][0]) / 60))} min)")
            art["line3"].set_text(f"CPU load: now {fmt_num(loads[-1], 1)} %, mean "
                                  f"{fmt_num(sum(loads) / len(loads), 1)} %, max "
                                  f"{fmt_num(max(loads), 1)} %  ->  idle "
                                  f"{fmt_num(100 - sum(loads) / len(loads), 1)} %, "
                                  "that a sleep mode could replace")
            if last[5] is None:
                art["line4"].set_text("PIR latency: not measured by this firmware yet")
            else:
                art["line4"].set_text(f"PIR latency from motion to handling: max "
                                      f"{fmt_num(last[6] / 1000, 2)} ms, motion events {last[5]} "
                                      "(since start)")
        link = s["link"]
        if link["ok"]:
            total = link["ok"] + link["lost"]
            art["line5"].set_text(f"Serial link: {link['ok']} lines verified, rejected "
                                  f"{link['bad']} (corrupted), lost {link['lost']} "
                                  f"({fmt_num(100 * link['lost'] / total, 2)} %) on this connection")
        elif link["plain"]:
            art["line5"].set_text("Serial link: the firmware sends no checksum (old version)")
        else:
            art["line5"].set_text("Serial link: waiting for lines...")
        art["note"].set_text("The firmware computes these metrics itself with Timer1's 4 µs resolution and "
                             "sends them once per second. Formal evidence: validation/validate_timing.py.")

    return update


def main():
    parser = argparse.ArgumentParser(description="Smart Lux Lamp PC dashboard")
    parser.add_argument("command", nargs="?", choices=["stop"],
                        help="stop: close the running dashboard")
    parser.add_argument("--port", help="serial port, e.g. COM3 or /dev/ttyACM0")
    parser.add_argument("--baud", type=int, default=9600)
    parser.add_argument("--demo", action="store_true", help="simulated data without an Arduino")
    parser.add_argument("--warning", type=int, default=15,
                        help="seconds of amber warning colour before the lamp turns off (0–600, 0 = none, default 15)")
    parser.add_argument("--hold-time", type=int, default=60,
                        help="seconds without motion before the lamp turns off (1–3600, default 60)")
    parser.add_argument("--refresh", type=float, default=UPDATE_S,
                        help=f"view refresh interval in seconds (0.2–60, default {UPDATE_S:g})")
    parser.add_argument("--max-power", type=float,
                        help=f"strip power at full brightness in watts, the reference for the energy "
                             f"share (default {MAX_POWER_W:g}, measured; demo {DEMO_MAX_POWER_W:g})")
    parser.add_argument("--ki", type=int, help="largest controller gain 1–50, used for large errors (default: the Arduino's own, 1)")
    parser.add_argument("--log", help="CSV file for the received data "
                        "(default measurements/measurement_<time>.csv, in demo mode measurements/demo_<time>.csv)")
    parser.add_argument("--no-history", action="store_true",
                        help="do not load earlier measurements from measurements/measurement_*.csv")
    args = parser.parse_args()
    if args.command == "stop":
        sys.exit(send_stop())
    if args.log is None:
        os.makedirs(LOG_DIR, exist_ok=True)
        name = f"{'demo' if args.demo else 'measurement'}_{datetime.now():%Y%m%d_%H%M%S}.csv"
        args.log = os.path.join(LOG_DIR, name)
    if not 1 <= args.hold_time <= 3600:
        sys.exit("--hold-time must be 1–3600 seconds")
    if not 0 <= args.warning <= 600:
        sys.exit("--warning must be 0–600 seconds")
    if not 0.2 <= args.refresh <= 60:
        sys.exit("--refresh must be 0.2–60 seconds")
    if args.ki is not None and not 1 <= args.ki <= 50:
        sys.exit("--ki must be 1–50")
    if args.max_power is not None and not 0 < args.max_power <= 50:
        sys.exit("--max-power must be 0–50 W")

    state = State()
    if not start_control_server(state):
        print(f"Warning: port {CONTROL_PORT} is in use (another dashboard running?), "
              "so this dashboard cannot be closed with 'dashboard.py stop'.")
    state.hold_s = args.hold_time
    state.warn_s = args.warning
    state.ki = args.ki
    state.max_power_w = args.max_power or (DEMO_MAX_POWER_W if args.demo else MAX_POWER_W)
    now = time.time()
    sim = None
    if args.demo:
        # In the demo three hours of simulated history, so that the long time ranges show at once
        sim = DemoSim(now - 3 * 3600)
        sim.hold = state.hold_s
        t = now - 3 * 3600
        while t < now:
            state.add(t, sim.step(t), history=True)
            t += 0.2
    elif not args.no_history:
        paths = [p for p in glob.glob(os.path.join(LOG_DIR, "measurement_*.csv"))
                 if os.path.getmtime(p) >= now - LONG_S]
        if paths:
            count = load_history(state, paths, now)
            print(f"Loaded {count} earlier samples from {len(paths)} files (last 12 h).")
    logfile = open(args.log, "w", newline="", buffering=1)
    log = csv.writer(logfile)
    log.writerow(["time", "pir", "light", "brightness_pct", "target", "state",
                  "voltage_mV", "current_mA", "power_mW"])

    if args.demo:
        target, targs = demo_reader, (state, log, sim)
    else:
        port = args.port or find_port()
        target, targs = serial_reader, (port, args.baud, state, log)
    threading.Thread(target=target, args=targs, daemon=True).start()

    run_window(state, args.refresh)
    logfile.close()


def run_window(state, interval_s):
    """Window with the tabs Lamp and System. Only the visible tab is drawn."""
    import tkinter as tk
    from tkinter import ttk
    from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg

    root = tk.Tk()
    root.title("Smart Lux Lamp - dashboard")
    root.configure(bg=BG)
    style = ttk.Style(root)
    style.theme_use("clam")
    style.configure("TNotebook", background=BG, borderwidth=0)
    style.configure("TNotebook.Tab", background=PANEL, foreground=MUTED, padding=(14, 6))
    style.map("TNotebook.Tab", background=[("selected", GRID)], foreground=[("selected", TEXT)])
    notebook = ttk.Notebook(root)
    notebook.pack(fill="both", expand=True)

    tabs = []
    fig, ax, ax_b, ax_p, art = build_figure(state)
    sys_fig, ax_load, ax_lat, sys_art = build_system_figure()
    for name, figure, updater in (
            ("Lamp", fig, make_updater(state, ax, ax_b, ax_p, art)),
            ("System", sys_fig, make_system_updater(state, ax_load, ax_lat, sys_art))):
        frame = tk.Frame(notebook, bg=BG)
        notebook.add(frame, text=name)
        canvas = FigureCanvasTkAgg(figure, master=frame)
        if name == "Lamp":
            build_controls(frame, state, lambda c=canvas, u=updater: (u(), c.draw_idle()))
        canvas.get_tk_widget().pack(fill="both", expand=True)
        tabs.append((canvas, updater))

    def tick():
        if state.stop_requested.is_set():
            root.destroy()            # mainloop returns and main() closes the log
            return
        now = time.time()
        sync_settings(state, state.snapshot(now), now)   # also when the Lamp tab is not visible
        canvas, updater = tabs[notebook.index("current")]
        updater()
        canvas.draw_idle()
        root.after(int(interval_s * 1000), tick)

    notebook.bind("<<NotebookTabChanged>>", lambda _e: (tabs[notebook.index("current")][1](),
                                                         tabs[notebook.index("current")][0].draw_idle()))
    root.protocol("WM_DELETE_WINDOW", root.destroy)
    root.after(100, tick)
    root.mainloop()


if __name__ == "__main__":
    main()
