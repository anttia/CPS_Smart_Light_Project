"""Kytkentätesti: tarkistaa luxlampun osat yksi kerrallaan ja kertoo, mitkä toimivat.

    python kytkentatesti.py                  # portti tunnistetaan automaattisesti
    python kytkentatesti.py --port /dev/ttyUSB0
    python kytkentatesti.py --ei-latausta    # testisketsi on jo Arduinossa
    python kytkentatesti.py --jata-testi     # ei palauteta luxlampun firmwarea

Vaiheet:
  1. sulkee käynnissä olevan dashboardin, jotta sarjaportti vapautuu
  2. lataa firmware/kytkentatesti-sketsin arduino-cli:llä
  3. lukee testien tulokset sarjaportista ja pyytää heiluttamaan kättä PIR:n edessä
  4. tulostaa yhteenvedon: mikä toimii, mikä ei ja mitä kannattaa tarkistaa
  5. lataa luxlampun firmwaren takaisin ja käynnistää dashboardin, jos se oli käynnissä

Toimii Windowsissa ja Linuxissa. Tarvitsee pyserialin ja arduino-cli:n (sama kuin deploy.ps1).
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
CONTROL_PORT = 47219      # dashboardin pysäytysportti (dashboard.py: CONTROL_PORT)
RESULT_TIMEOUT_S = 120    # koko testin enimmäiskesto (PIR-testi odottaa 30 s)

NAMES = {
    "i2c": "I2C-väylä ja INA219",
    "jannite": "Nauhan syöttöjännite",
    "vakaus": "Jännitteen vakaus",
    "lepovirta": "Nauha virtapiirissä",
    "data": "Nauhan data (D6)",
    "ledit": "LEDit yksi kerrallaan",
    "resistanssi": "Syöttöjohtojen resistanssi",
    "valoanturi": "Valoanturi (A0)",
    "pir": "PIR-anturi (D2)",
}
# Arduinon tunnetut USB-tunnisteet: Arduino, CH340-klooni, FTDI, Microchip mEDBG
KNOWN_VIDS = {0x2341, 0x2A03, 0x1A86, 0x0403, 0x03EB}

os.system("")             # Windowsin konsoli ymmärtää ANSI-värit tämän jälkeen
USE_COLOR = sys.stdout.isatty() and not os.environ.get("NO_COLOR")
COLORS = {"OK": "32", "VIKA": "31", "VAROITUS": "33", "OHI": "90"}


def color(text, state):
    return f"\033[{COLORS[state]}m{text}\033[0m" if USE_COLOR and state in COLORS else text


def find_cli():
    cli = shutil.which("arduino-cli")
    if not cli:
        scoop = os.path.join(os.path.expanduser("~"), "scoop", "shims", "arduino-cli.exe")
        cli = scoop if os.path.exists(scoop) else None
    if not cli:
        sys.exit("arduino-cli ei löydy. Asenna se (Windows: scoop install arduino-cli) tai lisää PATHiin.")
    return cli


def find_port(cli):
    """Arduino-cli tunnistaa Unon nimeltä. Kloonikortit (CH340) se ei aina tunnista,
    joten varalla haetaan USB-tunnisteen ja laitenimen perusteella (myös Linuxin ttyUSB)."""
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
    names = ", ".join(p.device for p in ports) or "ei yhtään"
    example = "COM3" if os.name == "nt" else "/dev/ttyUSB0"
    sys.exit(f"Arduinoa ei löytynyt. Portit: {names}. Anna portti: --port {example}\n"
             "Linuxissa katso myös: sudo dmesg | tail (brltty?) ja dialout-ryhmä.")


def stop_dashboard():
    """Sulkee dashboardin. Palauttaa True, jos se oli käynnissä."""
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
            print("Dashboard suljettu.")
            return True
    sys.exit("Dashboard ei sulkeutunut 10 s:ssa. Sulje se käsin ja yritä uudelleen.")


def start_dashboard(port):
    dash = os.path.join(ROOT, "dashboard")
    python = (shutil.which("pythonw") if os.name == "nt" else None) or sys.executable
    kwargs = dict(cwd=dash, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if os.name == "nt":
        kwargs["creationflags"] = subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        kwargs["start_new_session"] = True
    subprocess.Popen([python, "dashboard.py", "--port", port], **kwargs)
    print("Dashboard käynnistetty uudelleen.")


def upload(cli, sketch, port):
    print(f"Ladataan {sketch} porttiin {port}...")
    result = subprocess.run([cli, "compile", "--upload", "-b", FQBN, "-p", port,
                             os.path.join(ROOT, "firmware", sketch)], capture_output=True, text=True)
    if result.returncode != 0:
        print(result.stdout[-2000:], result.stderr[-2000:], sep="\n")
        return False
    return True


def open_port(port):
    """Avaa sarjaportin. Heti latauksen jälkeen USB-sarjasilta voi olla vielä kesken
    uudelleenkäynnistyksen, joten yritetään muutaman kerran."""
    for attempt in range(6):
        try:
            return serial.Serial(port, BAUD, timeout=0.5)   # avaus käynnistää Unon uudelleen
        except serial.SerialException:
            if attempt == 5:
                raise
            time.sleep(1)


def run_test(port):
    """Lukee testin tulokset. Palauttaa listan (testi, tila, selitys)."""
    results = []
    time.sleep(1)
    with open_port(port) as ser:
        start = last_rx = time.time()
        restarted = False
        while time.time() - start < RESULT_TIMEOUT_S:
            raw = ser.readline()
            if not raw:
                if not restarted and time.time() - last_rx > 5:
                    ser.write(b"R")          # kortti ei käynnistynyt uudelleen: pyydetään ajo
                    restarted = True
                continue
            last_rx = time.time()
            line = raw.decode("utf-8", errors="replace").strip()
            kind, _, rest = line.partition(",")
            if kind == "INFO":
                print(rest)
            elif kind == "KYSY" and rest.startswith("pir"):
                seconds = rest.split(",")[1] if "," in rest else "30"
                print(color(f"\n>>> Heiluta kättä PIR-anturin edessä ({seconds} s) <<<\n", "VAROITUS"))
            elif kind == "TULOS":
                test, state, text = (rest.split(",", 2) + ["", ""])[:3]
                results.append((test, state, text))
                print(f"{color(f'{state:<9}', state)} {NAMES.get(test, test)}: {text}")
            elif kind == "VALMIS":
                return results
    print(color("Testi ei valmistunut ajoissa: tuliko sarjaportista dataa?", "VIKA"))
    return results


def summary(results):
    print("\n" + "=" * 70)
    print("YHTEENVETO")
    print("=" * 70)
    for test, state, _ in results:
        print(f"  {color(f'{state:<9}', state)} {NAMES.get(test, test)}")
    failed = [r for r in results if r[1] == "VIKA"]
    warned = [r for r in results if r[1] == "VAROITUS"]
    if failed:
        print(color(f"\n{len(failed)} vikaa. Korjaa ensimmäinen ensin: myöhemmät johtuvat usein siitä.", "VIKA"))
        test, _, text = failed[0]
        print(f"  {NAMES.get(test, test)}: {text}")
    elif warned:
        print(color(f"\nKaikki osat toimivat, {len(warned)} varoitusta.", "VAROITUS"))
    else:
        print(color("\nKaikki osat toimivat ja on kytketty oikein.", "OK"))
    return not failed


def main():
    parser = argparse.ArgumentParser(description="Luxlampun kytkentätesti")
    parser.add_argument("--port", help="sarjaportti, esim. COM4 tai /dev/ttyUSB0")
    parser.add_argument("--ei-latausta", action="store_true", help="testisketsi on jo Arduinossa")
    parser.add_argument("--jata-testi", action="store_true", help="älä lataa luxlampun firmwarea takaisin")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    cli = find_cli()
    dashboard_was_running = stop_dashboard()
    port = args.port or find_port(cli)
    ok = False
    try:
        if not args.ei_latausta and not upload(cli, "kytkentatesti", port):
            print(color("Testisketsin lataus epäonnistui.", "VIKA"))
        else:
            try:
                ok = summary(run_test(port))
            except serial.SerialException as e:
                print(color(f"Sarjaporttia {port} ei saatu auki tai yhteys katkesi: {e}", "VIKA"))
    finally:
        # Lamppu ja dashboard palautetaan, vaikka testi epäonnistuisi tai keskeytettäisiin
        if not args.jata_testi:
            print()
            if upload(cli, "luxlamppu", port):
                print("Luxlampun firmware palautettu.")
                if dashboard_was_running:
                    start_dashboard(port)
            else:
                print(color("Luxlampun firmwaren palautus epäonnistui. Aja deploy.ps1 tai arduino-cli käsin.", "VIKA"))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
