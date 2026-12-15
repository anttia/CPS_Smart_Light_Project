"""Wiring test: checks the lux lamp's parts one at a time and tells which ones work.

    python wiring_test.py                  # the port is detected automatically
    python wiring_test.py --port /dev/ttyUSB0
    python wiring_test.py --no-upload      # the test sketch is already on the Arduino
    python wiring_test.py --keep-test      # do not restore the lux lamp firmware

Steps:
  1. closes the running dashboard so that the serial port is freed
  2. uploads the firmware/wiring_test sketch with arduino-cli
  3. reads the test results from the serial port and asks you to wave your hand in front of the PIR
  4. prints a summary: what works, what does not and what to check
  5. uploads the lux lamp firmware back and starts the dashboard if it was running

Works on Windows and Linux. Needs pyserial and arduino-cli (same as deploy.ps1).
"""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import time

import serial
from serial.tools import list_ports

ROOT = os.path.dirname(os.path.abspath(__file__))
FQBN = "arduino:avr:uno"
BAUD = 9600
CONTROL_PORT = 47219      # the dashboard's stop port (dashboard.py: CONTROL_PORT)
RESULT_TIMEOUT_S = 120    # the maximum duration of the whole test (the PIR test waits 30 s)

NAMES = {
    "i2c": "I2C bus and INA219",
    "voltage": "Strip supply voltage",
    "stability": "Voltage stability",
    "idle_current": "Strip in the circuit",
    "data": "Strip data (D6)",
    "leds": "LEDs one at a time",
    "resistance": "Supply wire resistance",
    "light_sensor": "Light sensor (A0)",
    "pir": "PIR sensor (D2)",
}
# Known Arduino USB vendor IDs: Arduino, CH340 clone, FTDI, Microchip mEDBG
KNOWN_VIDS = {0x2341, 0x2A03, 0x1A86, 0x0403, 0x03EB}

os.system("")             # after this the Windows console understands ANSI colours
USE_COLOR = sys.stdout.isatty() and not os.environ.get("NO_COLOR")
COLORS = {"OK": "32", "FAIL": "31", "WARN": "33", "SKIP": "90"}


def color(text, state):
    return f"\033[{COLORS[state]}m{text}\033[0m" if USE_COLOR and state in COLORS else text


def find_cli():
    cli = shutil.which("arduino-cli")
    if not cli:
        scoop = os.path.join(os.path.expanduser("~"), "scoop", "shims", "arduino-cli.exe")
        cli = scoop if os.path.exists(scoop) else None
    if not cli:
        sys.exit("arduino-cli not found. Install it (Windows: scoop install arduino-cli) or add it to PATH.")
    return cli


def find_port(cli):
    """arduino-cli recognises the Uno by name. It does not always recognise clone boards (CH340),
    so as a fallback the port is searched by USB vendor ID and device name (also Linux ttyUSB)."""
    try:
        out = subprocess.run([cli, "board", "list", "--format", "json"], capture_output=True,
                             text=True, timeout=30).stdout
        data = json.loads(out or "{}")
        for port in data.get("detected_ports", []):
            if any(b.get("fqbn") == FQBN for b in port.get("matching_boards", [])):
                return port["port"]["address"]
    except (OSError, ValueError, subprocess.TimeoutExpired):
        pass
    ports = list(list_ports.comports())
    for p in ports:
        if p.vid in KNOWN_VIDS:
            return p.device
    for p in ports:
        if any(k in p.device for k in ("ttyACM", "ttyUSB", "usbmodem", "usbserial")):
            return p.device
    names = ", ".join(p.device for p in ports) or "none"
    example = "COM3" if os.name == "nt" else "/dev/ttyUSB0"
    sys.exit(f"Arduino not found. Ports: {names}. Give the port: --port {example}\n"
             "On Linux also check: sudo dmesg | tail (brltty?) and the dialout group.")


def stop_dashboard():
    """Closes the dashboard. Returns True if it was running."""
    try:
        with socket.create_connection(("127.0.0.1", CONTROL_PORT), timeout=2) as conn:
            conn.sendall(b"stop\n")
            conn.recv(64)
    except OSError:
        return False
    deadline = time.time() + 10
    while time.time() < deadline:
        try:
            socket.create_connection(("127.0.0.1", CONTROL_PORT), timeout=0.5).close()
            time.sleep(0.2)
        except OSError:
            print("Dashboard closed.")
            return True
    sys.exit("The dashboard did not close within 10 s. Close it by hand and try again.")


def start_dashboard(port):
    dash = os.path.join(ROOT, "dashboard")
    python = (shutil.which("pythonw") if os.name == "nt" else None) or sys.executable
    kwargs = dict(cwd=dash, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if os.name == "nt":
        kwargs["creationflags"] = subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        kwargs["start_new_session"] = True
    subprocess.Popen([python, "dashboard.py", "--port", port], **kwargs)
    print("Dashboard restarted.")


def upload(cli, sketch, port):
    print(f"Uploading {sketch} to port {port}...")
    result = subprocess.run([cli, "compile", "--upload", "-b", FQBN, "-p", port,
                             os.path.join(ROOT, "firmware", sketch)], capture_output=True, text=True)
    if result.returncode != 0:
        print(result.stdout[-2000:], result.stderr[-2000:], sep="\n")
        return False
    return True


def open_port(port):
    """Opens the serial port. Right after an upload the USB serial bridge may still be
    restarting, so a few attempts are made."""
    for attempt in range(6):
        try:
            return serial.Serial(port, BAUD, timeout=0.5)   # opening restarts the Uno
        except serial.SerialException:
            if attempt == 5:
                raise
            time.sleep(1)


def run_test(port):
    """Reads the test results. Returns a list of (test, state, explanation)."""
    results = []
    time.sleep(1)
    with open_port(port) as ser:
        start = last_rx = time.time()
        restarted = False
        while time.time() - start < RESULT_TIMEOUT_S:
            raw = ser.readline()
            if not raw:
                if not restarted and time.time() - last_rx > 5:
                    ser.write(b"R")          # the board did not restart: ask for a run
                    restarted = True
                continue
            last_rx = time.time()
            line = raw.decode("utf-8", errors="replace").strip()
            kind, _, rest = line.partition(",")
            if kind == "INFO":
                print(rest)
            elif kind == "ASK" and rest.startswith("pir"):
                seconds = rest.split(",")[1] if "," in rest else "30"
                print(color(f"\n>>> Wave your hand in front of the PIR sensor ({seconds} s) <<<\n", "WARN"))
            elif kind == "RESULT":
                test, state, text = (rest.split(",", 2) + ["", ""])[:3]
                results.append((test, state, text))
                print(f"{color(f'{state:<9}', state)} {NAMES.get(test, test)}: {text}")
            elif kind == "DONE":
                return results
    print(color("The test did not finish in time: did any data come from the serial port?", "FAIL"))
    return results


def summary(results):
    print("\n" + "=" * 70)
    print("SUMMARY")
    print("=" * 70)
    for test, state, _ in results:
        print(f"  {color(f'{state:<9}', state)} {NAMES.get(test, test)}")
    failed = [r for r in results if r[1] == "FAIL"]
    warned = [r for r in results if r[1] == "WARN"]
    if failed:
        print(color(f"\n{len(failed)} faults. Fix the first one first: the later ones are often caused by it.", "FAIL"))
        test, _, text = failed[0]
        print(f"  {NAMES.get(test, test)}: {text}")
    elif warned:
        print(color(f"\nAll parts work, {len(warned)} warnings.", "WARN"))
    else:
        print(color("\nAll parts work and are wired correctly.", "OK"))
    return not failed


def main():
    parser = argparse.ArgumentParser(description="Lux lamp wiring test")
    parser.add_argument("--port", help="serial port, e.g. COM4 or /dev/ttyUSB0")
    parser.add_argument("--no-upload", action="store_true", help="the test sketch is already on the Arduino")
    parser.add_argument("--keep-test", action="store_true", help="do not upload the lux lamp firmware back")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    cli = find_cli()
    dashboard_was_running = stop_dashboard()
    port = args.port or find_port(cli)
    ok = False
    try:
        if not args.no_upload and not upload(cli, "wiring_test", port):
            print(color("Uploading the test sketch failed.", "FAIL"))
        else:
            try:
                ok = summary(run_test(port))
            except serial.SerialException as e:
                print(color(f"Could not open serial port {port} or the connection was lost: {e}", "FAIL"))
    finally:
        # The lamp and the dashboard are restored even if the test fails or is interrupted
        if not args.keep_test:
            print()
            if upload(cli, "lux_lamp", port):
                print("Lux lamp firmware restored.")
                if dashboard_was_running:
                    start_dashboard(port)
            else:
                print(color("Restoring the lux lamp firmware failed. Run deploy.ps1 or arduino-cli by hand.", "FAIL"))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
