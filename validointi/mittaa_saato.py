"""
Säädön vakaus laudalla: pysyykö kirkkaus paikallaan, kun valoanturin lukema on tavoitteessa?

Skripti asettaa tavoitteen (T), pitää lampun päällä (H,3600, varoitusväri pois W,0),
odottaa asettumisen ja kerää sitten telemetriaa. Tulokset:
  - kirkkauden vaihteluväli ja keskihajonta (%)
  - kuinka monta kertaa minuutissa kirkkaus muuttui (telemetria 5 riviä/s, eli enintään 300)
  - suodatetun valolukeman vaihteluväli ja keskihajonta
  - asettumisaika: milloin lukema tuli ensimmäisen kerran ±30 yksikön päähän tavoitteesta

Aja sama mittaus vanhalla ja uudella firmwarella samassa valaistuksessa (ennen/jälkeen).

Käyttö:
    python validointi/mittaa_saato.py                     # tavoite 580, 60 s
    python validointi/mittaa_saato.py --tavoite 300 --kesto 120 --port COM4
"""
import argparse
import os
import statistics
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
import kytkentatesti as kt   # noqa: E402  (portti, dashboardin sulku ja käynnistys)


def parse_frame(raw):
    """Telemetriarivi 'pir,valo,kirkkaus,tavoite,tila,mV,mA,mW,nro*HH' -> dict tai None."""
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
    parser = argparse.ArgumentParser(description="Säädön vakaus: kirkkauden heilunta tavoitteessa")
    parser.add_argument("--port", help="sarjaportti, esim. COM4 tai /dev/ttyUSB0")
    parser.add_argument("--tavoite", type=int, default=580, help="tavoite valoanturin yksiköissä")
    parser.add_argument("--kesto", type=float, default=60, help="mittausaika asettumisen jälkeen (s)")
    parser.add_argument("--asettuminen", type=float, default=15, help="ohitetaan alusta (s)")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    dashboard_was_running = kt.stop_dashboard()
    port = args.port or kt.find_port(kt.find_cli())
    try:
        with kt.open_port(port) as ser:
            time.sleep(2.5)                                # Uno käynnistyy uudelleen
            ser.reset_input_buffer()
            ser.write(f"H,3600\nW,0\nT,{args.tavoite}\n".encode("ascii"))
            start = time.time()
            settled_at, rows = None, []
            print(f"Portti {port}, tavoite {args.tavoite}: asettuminen {args.asettuminen:.0f} s "
                  f"+ mittaus {args.kesto:.0f} s...")
            while time.time() - start < args.asettuminen + args.kesto:
                s = parse_frame(ser.readline())
                if s is None or s["state"] != 1:
                    continue
                t = time.time() - start
                if settled_at is None and abs(s["light"] - args.tavoite) <= 30:
                    settled_at = t
                if t >= args.asettuminen:
                    rows.append(s)
    finally:
        if dashboard_was_running:
            kt.start_dashboard(port)

    if len(rows) < 10:
        sys.exit("Liian vähän telemetriaa: onko luxlampun firmware kortilla?")
    bright = [r["bright"] for r in rows]
    light = [r["light"] for r in rows]
    changes = sum(1 for a, b in zip(bright, bright[1:]) if a != b)
    minutes = len(rows) / 5 / 60
    print(f"Näytteitä {len(rows)} ({len(rows) / 5:.0f} s)")
    print(f"  asettuminen (±30):   {settled_at:.1f} s" if settled_at is not None else
          "  asettuminen (±30):   ei asettunut")
    print(f"  kirkkaus:            {min(bright)}–{max(bright)} %, keskihajonta {statistics.pstdev(bright):.1f} %")
    print(f"  kirkkauden muutokset: {changes / minutes:.0f} kertaa minuutissa")
    print(f"  valolukema:          {min(light)}–{max(light)}, keskiarvo {statistics.mean(light):.0f}, "
          f"keskihajonta {statistics.pstdev(light):.1f}")


if __name__ == "__main__":
    main()
