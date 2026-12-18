"""Encodes the fixtures with the C++ FIT encoder and validates the result
with Garmin's official FIT SDK (pip install garmin-fit-sdk)."""
import subprocess
import sys
from pathlib import Path

from garmin_fit_sdk import Decoder, Stream

root = Path(__file__).resolve().parent
exe = Path(sys.argv[1]).resolve()
ok = True
for fixture, gps in [("route_gps.bin", True), ("workout.bin", False)]:
    out = Path("/tmp") / (fixture + ".fit")
    subprocess.run([str(exe), str(root / "fixtures" / fixture), str(out)], check=True)
    dec = Decoder(Stream.from_file(str(out)))
    assert dec.is_fit() and dec.check_integrity(), f"{fixture}: invalid FIT"
    msgs, errors = Decoder(Stream.from_file(str(out))).read()
    assert not errors, errors
    s = msgs["session_mesgs"][0]
    assert s["sport"] == "cycling" and s["sub_sport"] == "virtual_activity", s
    rec = msgs["record_mesgs"]
    assert ("position_lat" in rec[0]) == gps, f"{fixture}: gps mismatch"
    print(f"{fixture}: OK ({len(rec)} records, {s['total_distance']} m, {s['avg_power']} W)")
