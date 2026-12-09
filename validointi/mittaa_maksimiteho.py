"""
LED-nauhan suurimman ja pienimmän tehon mittaus INA219:llä.

Dashboard näyttää kulutetun energian osuutena siitä, mitä nauha kuluttaisi täydellä
kirkkaudella koko ajan. Tämä skripti mittaa sen täyden tehon (ja vertailuksi lepotehon,
kun LEDit ovat pimeinä) luxlampun omalla firmwarella, joten erillistä testisketsiä ei tarvita:

  1. Pitoaika tunniksi (H,3600) ja varoitusväri pois (W,0), jottei lamppu himmene tai vaihda
     väriä kesken mittauksen.
  2. Tavoite 1023 (T,1023): valoanturi ei tavallisessa huoneessa yllä siihen, joten säädin
     ajaa kirkkauden 100 %:iin. 100 % on suurin kirkkaus, jonka firmwaren virtabudjetti
     (CURRENT_LIMIT_MA) sallii, eli lampun todellinen maksimi.
  3. Tavoite 0 (T,0): säädin ajaa kirkkauden nollaan, jolloin nauha ottaa vain lepovirran.

Kummastakin vaiheesta käytetään vain näytteitä, joissa kirkkaus on vakiintunut (100 % tai 0 %).
INA219 ottaa yksittäisen näytteen noin 0,5 ms:ssa, ja WS2812-LEDien oma PWM vaihtelee tätä
nopeammin, joten yksittäiset näytteet hajoavat. Keskiarvo monesta näytteestä on oikea keskiteho.

Sarjaportin avaus käynnistää Unon uudelleen, joten asetukset palaavat oletuksiin, kun
dashboard avaa portin seuraavan kerran.

Käyttö:
    python validointi/mittaa_maksimiteho.py               # etsii portin, 60 s + 20 s
    python validointi/mittaa_maksimiteho.py --port COM4 --kesto 120
"""
import argparse
import os
import statistics
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
import kytkentatesti as kt   # noqa: E402  (portin haku, dashboardin sulku ja uudelleenkäynnistys)

SETTLE_S = 3        # kirkkauden pitää pysyä tavoitteessa näin kauan ennen kuin näytteitä kerätään
START_TIMEOUT_S = 15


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


def collect(ser, command, bright, duration_s):
    """Lähettää komennon ja kerää näytteet, kun kirkkaus on pysynyt arvossa bright SETTLE_S."""
    ser.write(command.encode("ascii") + b"\n")
    samples, stable_since = [], None
    deadline = time.time() + START_TIMEOUT_S
    while True:
        sample = parse_frame(ser.readline())
        now = time.time()
        if sample is None:
            if stable_since is None and now > deadline:
                sys.exit(f"Kirkkaus ei asettunut arvoon {bright} % {START_TIMEOUT_S} s:ssa "
                         "(onko luxlampun firmware kortilla?).")
            continue
        if sample["mw"] < 0:
            sys.exit("INA219 ei vastaa: tarkista kytkennät (aja kytkentatesti.py).")
        if sample["bright"] != bright:
            if stable_since is not None and samples:
                print(f"  kirkkaus vaihtui arvoon {sample['bright']} %, aloitetaan alusta")
            stable_since, samples = None, []
            if now > deadline:
                sys.exit(f"Kirkkaus ei asettunut arvoon {bright} % {START_TIMEOUT_S} s:ssa "
                         f"(nyt {sample['bright']} %).")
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
    print(f"{name}: {len(samples)} näytettä")
    print(f"  teho     {p[0] / 1000:6.3f} W   (hajonta {p[1] / 1000:.3f} W, "
          f"vaihteluväli {p[2] / 1000:.3f}–{p[3] / 1000:.3f} W)")
    print(f"  virta    {i[0]:6.0f} mA  (hajonta {i[1]:.0f} mA)")
    print(f"  jännite  {v[0] / 1000:6.3f} V   (hajonta {v[1] / 1000:.3f} V)")
    return p[0] / 1000


def main():
    parser = argparse.ArgumentParser(description="LED-nauhan suurin ja pienin teho INA219:llä")
    parser.add_argument("--port", help="sarjaportti, esim. COM4 tai /dev/ttyUSB0")
    parser.add_argument("--kesto", type=float, default=60, help="täyden tehon mittausaika (s)")
    parser.add_argument("--lepo", type=float, default=20, help="lepotehon mittausaika (s)")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    dashboard_was_running = kt.stop_dashboard()
    port = args.port or kt.find_port(kt.find_cli())
    try:
        ser = kt.open_port(port)
        with ser:
            time.sleep(2.5)                            # Uno käynnistyy uudelleen portin avauksesta
            ser.reset_input_buffer()
            ser.write(b"H,3600\nW,0\n")
            print(f"Portti {port}. Täysi kirkkaus {args.kesto:.0f} s...")
            full = describe("Täysi kirkkaus (100 %)", collect(ser, "T,1023", 100, args.kesto))
            print(f"LEDit pimeinä {args.lepo:.0f} s...")
            idle = describe("LEDit pimeinä (0 %)", collect(ser, "T,0", 0, args.lepo))
            ser.write(b"T,150\n")
        print()
        print(f"Säädettävä alue: {idle:.3f}–{full:.3f} W. Dashboardin maksimi: --max-power {full:.2f}")
    finally:
        if dashboard_was_running:
            kt.start_dashboard(port)


if __name__ == "__main__":
    main()
