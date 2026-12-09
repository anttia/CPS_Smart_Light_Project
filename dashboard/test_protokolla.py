"""Viestiprotokollan testi ilman laitetta: python dashboard/test_protokolla.py

Tarkistaa, että dashboard hyväksyy ehjät rivit, hylkää rikkoutuneet, laskee kadonneet
rivit numeroiden aukoista ja ymmärtää vanhan muodon ilman tarkistussummaa. Esimerkkirivi
on sama kuin firmwaren testissä (firmware/luxlamppu/test/test_protocol.c).
"""
import csv
import io
import os
import sys

os.environ.setdefault("MPLBACKEND", "Agg")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard as d

log = csv.writer(io.StringIO())

# Sama kehys kuin firmwaren protocol.h tuottaa
assert d.split_frame("1,150,42,150,1,4987,412,2050,17*32\r\n") == ("1,150,42,150,1,4987,412,2050,17", "ok")
assert d.parse_line("1,150,42,150,1,4987,412,2050,17")["seq"] == 17

s = d.State()
s.set_connection("testi", connected=True)
d.process_line(s, "\x00\xff,4987,412*", log)                  # käynnistyksen roska: ei lasketa
sample = d.parse_line("1,150,42,150,1,4987,412,2050")
for seq in [250, 251, 252, 255, 0, 1]:                         # 253 ja 254 kadonneet, 255 -> 0 kiertää
    d.process_line(s, d.make_frame(sample, seq), log)
d.process_line(s, "1,150,42,150,1,4987,412,2051,2*32", log)   # data muuttunut, summa ei täsmää
d.process_line(s, d.make_frame(sample, 3)[:-1] + "0", log)     # summa itse rikki
d.process_line(s, "V,Nov 24 2026 20:00:00", log)              # Arduino käynnistyi uudelleen
d.process_line(s, d.make_frame(sample, 0), log)                # numerointi alusta: ei aukkoa
assert s.link["ok"] == 7 and s.link["lost"] == 2 and s.link["bad"] == 2, s.link

old = d.State()
old.set_connection("testi", connected=True)
d.process_line(old, "0,100,50,140,1,5000,100,500", log)        # vanha firmware ilman summaa
assert old.link["plain"] == 1 and old.latest["light"] == 100

print("protokolla: ehjät, rikkoutuneet ja kadonneet rivit tunnistetaan oikein")

# Tehon liukuva keskiarvo: keskitetty ikkuna, None ohitetaan, ei katkon yli
xs = [0, 1, 2, 3, 4, 10, 11]                                    # katko 4 -> 10
ys = [1.0, 3.0, None, 5.0, 7.0, 100.0, 200.0]
ma = d.moving_average(xs, ys, window=2, max_gap=2)
assert ma == [2.0, 2.0, None, 6.0, 6.0, 150.0, 150.0], ma
assert d.moving_average([], [], 60, 2) == []
assert d.fmt_window(10) == "10 s" and d.fmt_window(300) == "5 min" and d.fmt_window(3600) == "1 h"
print("liukuva keskiarvo: ikkuna ja datan katkot käsitellään oikein")

# Kulutettu energia ja sen osuus täyden kirkkauden kulutuksesta
e = d.State()
e.max_power_w = 2.0
for i, mw in enumerate([1000, 1000, 1000, 1000, 1000]):         # 1 W, näytteet 1 s välein
    e.add(100.0 + i, dict(pir=0, light=100, bright=50, target=150, state=1, mv=5000, ma=200, mw=mw, seq=i))
e.add(110.0, dict(pir=0, light=100, bright=50, target=150, state=1, mv=5000, ma=200, mw=1000, seq=5))  # katko
snap = e.snapshot(110.0)
assert snap["energy_dur_s"] == 6.0, snap["energy_dur_s"]             # katkosta lasketaan enintään 2 s
assert abs(snap["energy_mwh"] - 1000 * 6 / 3600) < 1e-9
assert abs(d.energy_share(snap["energy_mwh"], snap["energy_dur_s"], 2.0) - 50.0) < 1e-9
assert d.energy_share(0.0, 0.0, 2.0) is None
assert d.fmt_duration(65) == "1 min 05 s" and d.fmt_duration(3725) == "1 h 02 min"
print("energia: kulutus ja osuus maksimista lasketaan oikein, katkoista enintään 2 s")
