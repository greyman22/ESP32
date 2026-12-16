"""Read the local grid import and export files without exposing meter IDs."""

import csv
import json
import math
from datetime import date, datetime, timedelta, timezone
from functools import lru_cache
from pathlib import Path

from energy_prices import QUARTER_MS, quarters_for_day, transition_sunday


IMPORT_DIR = Path(__file__).resolve().parent.parent / "Importdata"
READING_HEADER = ["Starttidpunkt", "Sluttidpunkt", "Energiriktning", "Kvalitet", "Kvantitet"]
DIRECTIONS = ("Förbrukning", "Produktion")


def local_meter_time(timestamp):
    utc = datetime.fromtimestamp(timestamp / 1000, timezone.utc)
    year = utc.year
    summer_start = datetime.combine(transition_sunday(year, 3), datetime.min.time(), timezone.utc)
    summer_end = datetime.combine(transition_sunday(year, 10), datetime.min.time(), timezone.utc)
    summer = summer_start + timedelta(hours=1) <= utc < summer_end + timedelta(hours=1)
    return (utc + timedelta(hours=2 if summer else 1)).strftime("%Y-%m-%d %H:%M:%S")


@lru_cache(maxsize=512)
def meter_intervals(day):
    intervals = {}
    for time in quarters_for_day(day):
        bounds = (local_meter_time(time), local_meter_time(time + QUARTER_MS))
        intervals.setdefault(bounds, []).append(time)
    return intervals


@lru_cache(maxsize=12)
def read_meter_csv(path, direction, modified, size):
    readings = {}
    previous = -1
    with path.open(encoding="utf-8-sig", newline="") as file:
        rows = csv.reader(file, delimiter=";")
        metadata = next(rows, [])
        values = next(rows, [])
        if "Måttenhet" not in metadata or len(values) != len(metadata):
            raise ValueError("Mätfilen saknar metadata.")
        if values[metadata.index("Måttenhet")].casefold() != "kwh":
            raise ValueError("Mätfilen måste ange energi i kWh.")
        header = next((row for row in rows if row), [])
        if header != READING_HEADER:
            raise ValueError("Mätfilen har okända kolumner.")

        for row in rows:
            if not row:
                continue
            start, end, recorded_direction, quality, value = row
            if recorded_direction != direction:
                raise ValueError("Mätfilens riktning stämmer inte med filnamnet.")
            day = date.fromisoformat(start[:10])
            timestamps = meter_intervals(day).get((start, end), ())
            time = next((time for time in timestamps if time > previous), None)
            if time is None:
                raise ValueError("Mätfilen innehåller ett ogiltigt eller upprepat kvartsintervall.")
            previous = time
            if quality == "Uppmätt":
                energy = float(value.replace(",", "."))
                if not math.isfinite(energy) or energy < 0:
                    raise ValueError("Mätfilen innehåller ett ogiltigt kWh-värde.")
                readings[time] = energy
    return readings


def grid_meter_response():
    measured = {}
    errors = []
    files = sorted(IMPORT_DIR.glob("Mätvärdesexport_*"), key=lambda file: file.name.casefold())
    for path in files:
        if path.suffix.casefold() != ".csv":
            continue
        for index, direction in enumerate(DIRECTIONS):
            if not path.stem.casefold().endswith(" " + direction.casefold()):
                continue
            try:
                info = path.stat()
                readings = read_meter_csv(path, direction, info.st_mtime_ns, info.st_size)
                for time, energy in readings.items():
                    measured.setdefault(time, [None, None])[index] = energy
            except (OSError, ValueError, csv.Error):
                errors.append(f"{direction}: en mätfil kunde inte läsas.")
    return 200, json.dumps({"measurements": measured, "errors": errors}, ensure_ascii=False,
                           separators=(",", ":")).encode("utf-8")
