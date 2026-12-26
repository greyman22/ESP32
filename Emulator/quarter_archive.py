"""Transfer completed quarters from the ESP32 to a local archive."""

import csv
import hashlib
import io
import json
import re
import sqlite3
import struct
import sys
import zlib
from contextlib import closing
from datetime import date, datetime, timedelta, timezone
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen

from energy_prices import quarters_for_day, swedish_midnight


DATABASE = Path(__file__).with_name("quarter_archive.sqlite3")
HEADER = struct.Struct("<III")
ROW = struct.Struct("<i5I6HI")
MAGIC = int.from_bytes(b"QAR1", "little")
MAX_DAY_BYTES = HEADER.size + 100 * ROW.size
ENERGY = ("grid_import", "grid_export", "solar", "battery_charge", "battery_discharge")
BATTERY_ESTIMATED_FLAGS = 1 | 4  # Integrated power or an allocated counter interval.
COLUMNS = ("device", "stamp", "spot_price") + tuple(
    f"{channel}_{unit}" for unit in ("wh", "seconds") for channel in ENERGY
) + ("flags",)


def local_date(start):
    return (datetime.fromtimestamp(start, timezone.utc) + timedelta(hours=2)).date()


def decode_day(data, start):
    if len(data) < HEADER.size:
        raise ValueError("Avkortad dygnsfil.")
    magic, timestamp, count = HEADER.unpack_from(data)
    if magic != MAGIC or timestamp != start:
        raise ValueError("Fel format eller starttid i dygnsfilen.")
    quarters = quarters_for_day(local_date(start))
    if start * 1000 != quarters.start or count != len(quarters) or len(data) != HEADER.size + count * ROW.size:
        raise ValueError("Fel antal kvartar eller filstorlek för dygnet.")
    for offset, stamp in enumerate(quarters):
        begin = HEADER.size + offset * ROW.size
        raw = data[begin:begin + ROW.size]
        price, *values, flags, checksum = ROW.unpack(raw)
        coverage = values[5:]
        if zlib.crc32(raw[:-4]) != checksum or any(seconds > 900 for seconds in coverage):
            raise ValueError(f"Ogiltig kvartspost vid UTC-tid {stamp // 1000}.")
        energy = tuple(wh if seconds else None for wh, seconds in zip(values[:5], coverage))
        yield (stamp // 1000, None if price == -(2**31) else price, *energy, *coverage, flags)


def connect(path):
    db = sqlite3.connect(path)
    db.execute("PRAGMA synchronous=FULL")
    readings = ", ".join(f"{name} INTEGER" for name in COLUMNS[1:])
    db.executescript(f"""
        CREATE TABLE IF NOT EXISTS days (
            device TEXT NOT NULL, start INTEGER NOT NULL, sha256 TEXT NOT NULL,
            count INTEGER NOT NULL, PRIMARY KEY (device, start)
        );
        CREATE TABLE IF NOT EXISTS quarters (
            device TEXT NOT NULL, {readings}, PRIMARY KEY (device, stamp)
        );
    """)
    return db


def save_day(db, device, start, digest, rows):
    with db:
        db.execute("BEGIN IMMEDIATE")
        previous = db.execute(
            "SELECT sha256 FROM days WHERE device = ? AND start = ?", (device, start)
        ).fetchone()
        if previous:
            if previous[0] != digest:
                raise ValueError("Det sparade dygnet har en annan kontrollsumma.")
            return
        placeholders = ", ".join("?" for _ in COLUMNS)
        db.executemany(f"INSERT INTO quarters VALUES ({placeholders})", ((device, *row) for row in rows))
        db.execute("INSERT INTO days VALUES (?, ?, ?, ?)", (device, start, digest, len(rows)))


def sync(board, path=DATABASE):
    url = f"http://{board}/api/quarter-archive"
    with urlopen(url, timeout=10) as response:
        manifest = json.loads(response.read(8193))
    if not isinstance(manifest, dict):
        raise ValueError("Kortet skickade en ogiltig lista över sparade dygn.")
    device, pending = manifest.get("device"), manifest.get("pending")
    if (not isinstance(device, str) or not re.fullmatch(r"[a-f0-9]{12}", device)
            or not isinstance(pending, list) or len(pending) > 410
            or any(type(start) is not int or not 1 <= start <= 0xFFFFFFFF for start in pending)):
        raise ValueError("Kortet skickade en ogiltig lista över sparade dygn.")
    starts = sorted(set(pending))
    saved = failed = 0
    print(f"{len(starts)} färdiga dygn på kortet för överföring.")
    with closing(connect(path)) as db:
        for start in starts:
            day = local_date(start)
            params = urlencode({"start": start})
            try:
                with urlopen(f"{url}/day?{params}", timeout=10) as response:
                    digest = response.headers.get("X-Archive-SHA256")
                    data = response.read(MAX_DAY_BYTES + 1)
                if digest != hashlib.sha256(data).hexdigest():
                    raise ValueError("Kontrollsumman för dygnsfilen stämmer inte.")
                rows = list(decode_day(data, start))
                save_day(db, device, start, digest, rows)
            except (ValueError, HTTPError) as error:
                print(f"{day} kunde inte sparas. {error}")
                failed += 1
                continue
            request = Request(
                f"{url}/ack?{params}&{urlencode({'sha256': digest})}",
                data=b"", headers={"X-Quarter-Archive": "stored"},
            )
            try:
                with urlopen(request, timeout=10) as response:
                    if response.status != 204:
                        raise ValueError(f"Oväntat HTTP-svar {response.status}.")
            except (URLError, OSError, ValueError) as error:
                print(f"{day} sparades på datorn. Kortet kunde inte bekräfta kvittot. {error}")
                failed += 1
                if not isinstance(error, (HTTPError, ValueError)):
                    break
                continue
            saved += 1
            print(f"{day} sparat och kvitterat ({saved}/{len(starts)} dygn).")
    print(f"{saved} dygn kvitterade. Permanent arkiv på {path}")
    return int(bool(failed))


def csv_data(first, last, path=DATABASE):
    if first and last and first > last:
        raise ValueError("Från-datum får inte ligga efter till-datum.")
    stream = io.StringIO(newline="")
    writer = csv.writer(stream, delimiter=";")
    writer.writerow(("device", "quarter_utc", "spot_price_sek_per_kwh", *COLUMNS[3:-1], "battery_estimated"))
    if path.is_file():
        with closing(sqlite3.connect(path)) as db:
            lower = swedish_midnight(first) // 1000 if first else 0
            upper = swedish_midnight(last + timedelta(days=1)) // 1000 if last else 0x100000000
            for device, stamp, price, *values, flags in db.execute(
                "SELECT * FROM quarters WHERE stamp >= ? AND stamp < ? ORDER BY stamp, device", (lower, upper)
            ):
                iso = datetime.fromtimestamp(stamp, timezone.utc).isoformat().replace("+00:00", "Z")
                spot = f"{price / 100000:.5f}" if price is not None else ""
                writer.writerow((device, iso, spot, *values, int(bool(flags & BATTERY_ESTIMATED_FLAGS))))
    return stream.getvalue().encode("utf-8-sig")


if __name__ == "__main__":
    try:
        sys.exit(sync(sys.argv[1]))
    except HTTPError as error:
        print("Kortet behöver firmware med kvartsarkiv." if error.code == 404 else f"Kortet svarade med HTTP {error.code}.")
    except (OSError, ValueError, sqlite3.Error) as error:
        print(f"Kvartsarkivet kunde inte överföras. {error}")
    sys.exit(1)
