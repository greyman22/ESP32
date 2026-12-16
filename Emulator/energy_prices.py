"""SE3 quarter-hour spot prices for the local emulator."""

import csv
import io
import json
import math
import re
import socket
import sqlite3
import ssl
from calendar import monthrange
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from datetime import date, datetime, timedelta, timezone
from functools import lru_cache
from itertools import chain
from pathlib import Path
from threading import Lock
from urllib.error import HTTPError, URLError
from urllib.parse import parse_qs, urlsplit
from urllib.request import urlopen


FIRST_QUARTER_DATE = date(2025, 10, 1)
PRICE_URL = "https://www.elprisetjustnu.se/api/v1/prices"
ARCHIVE_URL = "https://elbarometern.se/data/se3"
FETCHERS = ThreadPoolExecutor(max_workers=8)
PRICE_DB = Path(__file__).with_name("energy_prices.sqlite3")
FETCH_LOCK = Lock()
QUARTER_MS = 15 * 60 * 1000


def published_day(day):
    with urlopen(f"{PRICE_URL}/{day:%Y/%m-%d}_SE3.json", timeout=5) as response:
        rows = json.loads(response.read(64 * 1024))
    if not isinstance(rows, list) or not 1 <= len(rows) <= 100:
        raise ValueError("Invalid spot price response")

    prices = {}
    for row in rows:
        start = datetime.fromisoformat(row["time_start"])
        end = datetime.fromisoformat(row["time_end"])
        price = float(row["SEK_per_kWh"])
        if (start.utcoffset() is None or end.utcoffset() is None or start.date() != day
                or start.timestamp() % 900 or end.timestamp() - start.timestamp() != 900
                or not math.isfinite(price)):
            raise ValueError("Invalid quarter-hour spot price")
        key = int(start.timestamp()) * 1000
        if key in prices:
            raise ValueError("Duplicate quarter-hour spot price")
        prices[key] = price
    return prices


@lru_cache
def transition_sunday(year, month):
    last = date(year, month, monthrange(year, month)[1])
    return last - timedelta(days=(last.weekday() + 1) % 7)


def swedish_midnight(day):
    # EU switches after midnight on the last Sundays of March and October.
    # This applies to the whole archive (2025 onward), including on Windows.
    summer_time = transition_sunday(day.year, 3) < day <= transition_sunday(day.year, 10)
    midnight = datetime(day.year, day.month, day.day, tzinfo=timezone.utc)
    return int((midnight - timedelta(hours=2 if summer_time else 1)).timestamp()) * 1000


def swedish_today():
    utc = datetime.now(timezone.utc)
    tomorrow = utc.date() + timedelta(days=1)
    return tomorrow if utc.timestamp() * 1000 >= swedish_midnight(tomorrow) else utc.date()


def quarters_for_day(day):
    return range(swedish_midnight(day), swedish_midnight(day + timedelta(days=1)), QUARTER_MS)


def price_connection():
    connection = sqlite3.connect(PRICE_DB)
    connection.execute("CREATE TABLE IF NOT EXISTS se3_prices (time INTEGER PRIMARY KEY, price REAL NOT NULL)")
    return connection


def cached_prices(start, end):
    bounds = (swedish_midnight(start), swedish_midnight(end + timedelta(days=1)))
    with closing(price_connection()) as connection:
        rows = connection.execute("SELECT time, price FROM se3_prices WHERE time >= ? AND time < ?", bounds)
        return dict(rows)


def remember_prices(prices):
    if prices:
        with closing(price_connection()) as connection, connection:
            connection.executemany("INSERT OR IGNORE INTO se3_prices VALUES (?, ?)", prices.items())


def parse_archive(rows, start, end):
    daily = {}
    for index, row in enumerate(rows):
        if index >= 31 * 100:
            raise ValueError("Invalid archive size")
        try:
            price = float(str(row["sek_per_kwh_ex_vat"]).replace(",", "."))
        except ValueError:
            continue
        time = datetime.fromisoformat(row["time_start"])
        finish = datetime.fromisoformat(row["time_end"])
        day = time.date()
        if (start <= day <= end and time.utcoffset() is not None and finish.utcoffset() is not None
                and time.timestamp() % 900 == 0 and finish.timestamp() - time.timestamp() == 900
                and math.isfinite(price)):
            daily.setdefault(day, {})[int(time.timestamp()) * 1000] = price
    return daily


def archived_prices(start, end):
    month = f"{ARCHIVE_URL}/{start:%Y-%m}"
    try:
        with urlopen(f"{month}.csv", timeout=5) as response:
            text = response.read(2 * 1024 * 1024).decode("utf-8-sig")
        first_line = text.split("\n", 1)[0]
        delimiter = ";" if ";" in first_line else ","
        rows = csv.DictReader(io.StringIO(text, newline=""), delimiter=delimiter)
        if {"time_start", "time_end", "sek_per_kwh_ex_vat"}.issubset(rows.fieldnames or ()):
            daily = parse_archive(rows, start, end)
            if daily:
                return daily
    except (OSError, ValueError, KeyError, TypeError, csv.Error):
        pass

    with urlopen(f"{month}.json", timeout=5) as response:
        document = json.loads(response.read(2 * 1024 * 1024))
    days = document.get("days") if isinstance(document, dict) else None
    if not isinstance(days, dict) or not all(isinstance(day, list) for day in days.values()):
        raise ValueError("Invalid monthly archive")
    return parse_archive(chain.from_iterable(days.values()), start, end)


def describe_price_error(error):
    if isinstance(error, HTTPError):
        return f"Prisservern svarade HTTP {error.code}."
    reason = error.reason if isinstance(error, URLError) else error
    if isinstance(reason, socket.gaierror):
        return "DNS-fel. Emulatorn kunde inte slå upp prisserverns adress."
    if isinstance(reason, TimeoutError):
        return "Prisservern svarade inte inom tidsgränsen."
    if isinstance(reason, ssl.SSLError):
        return "HTTPS-anslutningen till prisservern misslyckades."
    if isinstance(error, OSError):
        return "Emulatorn kunde inte ansluta till prisservern."
    return "Prisfilen gick inte att läsa som SE3-kvartspriser."


def check_price_source(source, period, expected, load):
    try:
        prices = load()
    except (OSError, ValueError, KeyError, TypeError) as error:
        return {
            "source": source, "period": period, "status": "error",
            "detail": describe_price_error(error),
        }
    valid = expected.intersection(prices)
    return {
        "source": source, "period": period,
        "status": "complete" if valid == expected else "partial",
        "received": len(valid), "expected": len(expected),
    }


def price_test_response():
    """Fetch a known historic month and day directly, outside the local price cache."""
    end = swedish_today().replace(day=1) - timedelta(days=1)
    start = end.replace(day=1)
    expected_month = {
        time for offset in range(end.day) for time in quarters_for_day(start + timedelta(days=offset))
    }

    def load_archive():
        return {time: price for day in archived_prices(start, end).values() for time, price in day.items()}

    monthly = FETCHERS.submit(
        check_price_source, "Elbarometern (månadsfil)", start.strftime("%Y-%m"), expected_month, load_archive,
    )
    daily = check_price_source(
        "Elpriset just nu (dygnsfil)", end.isoformat(), set(quarters_for_day(end)), lambda: published_day(end),
    )
    return 200, json.dumps({"checks": [monthly.result(), daily]}, ensure_ascii=False).encode("utf-8")


def latest_prices(today, tomorrow):
    with urlopen(f"{ARCHIVE_URL}/latest.json", timeout=5) as response:
        document = json.loads(response.read(128 * 1024))
    if not isinstance(document, dict) or document.get("meta", {}).get("area") != "SE3":
        raise ValueError("Invalid SE3 latest prices")

    daily = {}
    for label, date in (("today", today), ("tomorrow", tomorrow)):
        day = document[label]
        if label == "tomorrow" and day is None:
            continue
        if (not isinstance(day, dict) or day.get("date") != date.isoformat()
                or day.get("resolutionMinutes") != 15 or not isinstance(day.get("prices"), list)):
            raise ValueError("Invalid or outdated SE3 daily data")
        daily.update(parse_archive(day["prices"], date, date))
    return daily, document["tomorrow"] is None


def fetch_upcoming_day(day, tomorrow):
    source = "Elpriset just nu"
    try:
        prices = published_day(day)
    except (OSError, ValueError, KeyError, TypeError) as error:
        if day == tomorrow and isinstance(error, HTTPError) and error.code == 404:
            return {}, {"source": source, "period": day.isoformat(), "status": "not_published",
                        "detail": "Morgondagens dygnsfil har ännu inte publicerats."}
        return {}, {"source": source, "period": day.isoformat(), "status": "error",
                    "detail": describe_price_error(error)}

    valid = set(quarters_for_day(day)).intersection(prices)
    return prices, {"source": source, "period": day.isoformat(), "status": "received",
                    "received": len(valid)}


def upcoming_price_response(test=False):
    today = swedish_today()
    tomorrow = today + timedelta(days=1)
    expected = {day: set(quarters_for_day(day)) for day in (today, tomorrow)}
    checks = []
    not_published = False

    with FETCH_LOCK:
        prices = cached_prices(today, tomorrow)
        missing = {day: times.difference(prices) for day, times in expected.items()}
        additions = {}
        if test or any(missing.values()):
            source = "Elbarometern"
            try:
                latest, pending = latest_prices(today, tomorrow)
                not_published = not_published or pending
                valid_count = 0
                for day, received in latest.items():
                    valid = expected[day].intersection(received)
                    valid_count += len(valid)
                    additions.update((time, received[time]) for time in missing[day].intersection(valid))
                    missing[day].difference_update(valid)
                checks.append({"source": source, "period": "Idag och imorgon", "status": "received",
                               "received": valid_count,
                               "detail": "Morgondagens priser är ännu inte publicerade." if pending else ""})
            except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
                checks.append({"source": source, "period": "Idag och imorgon", "status": "error",
                               "detail": describe_price_error(error)})

        days = [day for day in expected if test or (missing[day] and (day != tomorrow or not not_published))]
        for day, (received, check) in zip(days, FETCHERS.map(fetch_upcoming_day, days, [tomorrow] * len(days))):
            valid = expected[day].intersection(received)
            additions.update((time, received[time]) for time in missing[day].intersection(valid))
            not_published = not_published or check["status"] == "not_published"
            checks.append(check)

        remember_prices(additions)
        if additions:
            prices = cached_prices(today, tomorrow)

    coverage = []
    for day, times in expected.items():
        count = len(times.intersection(prices))
        state = "complete" if count == len(times) else (
            "not_published" if day == tomorrow and not count and not_published else "missing"
        )
        coverage.append({"date": day.isoformat(), "state": state, "received": count, "expected": len(times)})
    data = {"prices": prices, "days": coverage, "checks": checks, "added": len(additions)}
    return 200, json.dumps(data, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def available_day(day):
    try:
        return published_day(day)
    except (OSError, ValueError, KeyError, TypeError):
        return {}


def price_response(path):
    params = parse_qs(urlsplit(path).query)
    try:
        start = date.fromisoformat(params["from"][0])
        end = date.fromisoformat(params["to"][0])
        days = (end - start).days + 1
        if start < FIRST_QUARTER_DATE or not 1 <= days <= 31:
            raise ValueError("Invalid range")
    except (KeyError, ValueError):
        return 400, b'{"error":"Invalid date range"}'

    prices = cached_prices(start, end)
    if params.get("cached") != ["1"]:
        dates = [start + timedelta(days=n) for n in range(days)]
        if any(time not in prices for day in dates for time in quarters_for_day(day)):
            with FETCH_LOCK:
                # Another request may have filled the database while we waited.
                prices = fill_missing_prices(start, end, dates)
    return 200, json.dumps({"prices": prices}, separators=(",", ":")).encode()


def fill_missing_prices(start, end, dates):
    prices = cached_prices(start, end)
    missing = {day: set(quarters_for_day(day)).difference(prices) for day in dates}
    missing = {day: times for day, times in missing.items() if times}
    if not missing:
        return prices

    additions = {}
    if end <= swedish_today() and (start.year, start.month) == (end.year, end.month):
        try:
            archive = archived_prices(start, end)
        except (OSError, ValueError, KeyError, TypeError):
            archive = {}
        for day, times in missing.items():
            available = archive.get(day, {})
            additions.update((time, available[time]) for time in times.intersection(available))
            times.difference_update(available)

    days = [day for day, times in missing.items() if times]
    for day, daily in zip(days, FETCHERS.map(available_day, days)):
        additions.update((time, price) for time, price in daily.items() if time in missing[day])
    remember_prices(additions)
    return cached_prices(start, end)


def import_price_response(path, body):
    try:
        month = parse_qs(urlsplit(path).query)["month"][0]
        if not re.fullmatch(r"[0-9]{4}-[0-9]{2}", month):
            raise ValueError
        start = date.fromisoformat(f"{month}-01")
        end = min(start.replace(day=monthrange(start.year, start.month)[1]), swedish_today())
        if not FIRST_QUARTER_DATE <= start <= end:
            raise ValueError
        prices = json.loads(body)
        if not isinstance(prices, dict) or len(prices) > 3100:
            raise ValueError
        allowed = range(swedish_midnight(start), swedish_midnight(end + timedelta(days=1)), QUARTER_MS)
        verified = {}
        for key, price in prices.items():
            time = int(key)
            if time in allowed and type(price) in (float, int) and math.isfinite(price):
                verified[time] = price
        if not verified:
            raise ValueError
    except (ValueError, KeyError, TypeError, OverflowError):
        return 400, b'{"error":"Invalid or empty SE3 price import"}'

    remember_prices(verified)
    return 200, json.dumps({"prices": cached_prices(start, end)}, separators=(",", ":")).encode()
