"""Test of the analysis without the device: python test_validate_timing.py"""
import random
from validate_timing import analyze

random.seed(1)
records, ticks = [], 0
for s in range(1, 601):                         # 10 min, tick 0.2 % too fast
    for k in range(5):
        records.append((s - 1 + k * 0.2 + random.uniform(0, 0.02), "0,10,50,150,1,5000,100,500"))
    ticks = round(s * 100 * 1.002)
    records.append((s + random.uniform(0, 0.02), f"#diag,{ticks},0,16,41"))
res, checks = analyze(records)
assert abs(res["error_ppm"] - 2000) < 100, res
assert all(ok for _, ok, _ in checks), checks

records.append((601.0, f"#diag,{ticks + 103},3,9500,812"))   # 3 missed ticks
res, checks = analyze(records)
assert res["missed_ticks"] == 3 and not all(ok for _, ok, _ in checks)
print("validate_timing: analysis tests passed")

# Old firmware (no #diag lines): the telemetry gaps are still computed for the comparison
old = [(i * 0.2 + (0.03 if i % 10 == 0 else 0), "0,10,50,150,2,5000,100,500") for i in range(1000)]
res, checks = analyze(old)
assert abs(res["telemetry_hz"] - 5) < 0.01 and res["gap_max_ms"] > 220, res
assert not all(ok for _, ok, _ in checks)
print("validate_timing: old firmware comparison passed")

# The new telemetry format (sequence number and checksum) is recognised the same way
from validate_timing import is_telemetry
assert is_telemetry("1,150,42,150,1,4987,412,2050,17*32") and is_telemetry("0,10,50,150,1,5000,100,500")
assert not is_telemetry("#diag,1200,0,12,41")
print("validate_timing: new telemetry format recognised")
