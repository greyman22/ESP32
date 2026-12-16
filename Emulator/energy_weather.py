"""SE3 simulator weather inputs from Open-Meteo, stored as hourly UTC data."""

import json
import math
import sqlite3
from contextlib import closing
from datetime import date, datetime, timedelta, timezone
from pathlib import Path
from threading import Lock
from time import time
from urllib.parse import parse_qs, urlencode, urlsplit
from urllib.request import urlopen

from energy_prices import FIRST_QUARTER_DATE, swedish_midnight


HOUR = 3600
QUARTER = HOUR // 4
FRESTA = (59.52, 17.96)
HISTORY_URL = "https://historical-forecast-api.open-meteo.com/v1/forecast"
FORECAST_URL = "https://api.open-meteo.com/v1/forecast"
WEATHER_DB = Path(__file__).with_name("energy_weather.sqlite3")
WEATHER_LOCK = Lock()
FORECAST_CACHE = {}


def json_response(data, status=200):
    return status, json.dumps(data, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def read_json(url, params):
    with urlopen(f"{url}?{urlencode(params)}", timeout=8) as response:
        return json.loads(response.read(2 * 1024 * 1024))


def weather_params(location):
    return dict(latitude=location[0], longitude=location[1], timeformat="unixtime",
                timezone="GMT", hourly="temperature_2m,shortwave_radiation")


def parse_hourly(document):
    units = document["hourly_units"]
    if units["temperature_2m"] != "°C" or units["shortwave_radiation"] != "W/m²":
        raise ValueError("Unexpected weather units")
    hourly = document["hourly"]
    times, temps, sunlight = (hourly[key] for key in ("time", "temperature_2m", "shortwave_radiation"))
    samples = {}
    for timestamp, temp, radiation in zip(times, temps, sunlight, strict=True):
        if type(timestamp) is not int or timestamp % HOUR or timestamp in samples:
            raise ValueError("Invalid hourly timestamp")
        temp = temp if type(temp) in (float, int) and math.isfinite(temp) else None
        radiation = radiation if nonnegative(radiation) else None
        samples[timestamp] = temp, radiation

    hours = {}
    for timestamp, (temp, _) in samples.items():
        # Open-Meteo timestamps solar radiation at the end of the averaged hour.
        radiation = samples.get(timestamp + HOUR, (None, None))[1]
        if temp is not None or radiation is not None:
            hours[timestamp] = temp, radiation
    return hours


def utc_date(timestamp):
    return datetime.fromtimestamp(timestamp, timezone.utc).date().isoformat()


def archive_weather(location, start, stop):
    params = weather_params(location)
    params.update(start_date=utc_date(start), end_date=utc_date(stop))
    return parse_hourly(read_json(HISTORY_URL, params))


def weather_connection():
    connection = sqlite3.connect(WEATHER_DB)
    connection.execute("""CREATE TABLE IF NOT EXISTS weather_hour (
        lat REAL NOT NULL, lon REAL NOT NULL, time INTEGER NOT NULL,
        temp REAL, radiation REAL, PRIMARY KEY (lat, lon, time))""")
    return connection


def cached_history(connection, location, start, stop):
    query = "SELECT time, temp, radiation FROM weather_hour WHERE lat=? AND lon=? AND time>=? AND time<?"
    return {stamp: (temp, radiation) for stamp, temp, radiation
            in connection.execute(query, (*location, start, stop))}


def weather_history(location, start, stop):
    if stop <= start:
        return json_response({"hours": {}, "expected": 0})

    expected = range(start, stop, HOUR)
    error = ""
    with WEATHER_LOCK, closing(weather_connection()) as connection:
        hours = cached_history(connection, location, start, stop)
        missing = [stamp for stamp in expected if None in hours.get(stamp, (None, None))]
        if missing:
            try:
                available = archive_weather(location, missing[0], missing[-1] + HOUR)
                rows = [(*location, stamp, *available[stamp]) for stamp in missing if stamp in available]
                with connection:
                    connection.executemany("""INSERT INTO weather_hour VALUES (?, ?, ?, ?, ?)
                        ON CONFLICT(lat,lon,time) DO UPDATE SET
                        temp=COALESCE(excluded.temp,weather_hour.temp),
                        radiation=COALESCE(excluded.radiation,weather_hour.radiation)""", rows)
                hours = cached_history(connection, location, start, stop)
            except (OSError, ValueError, KeyError, TypeError):
                error = "Väderarkivet kunde inte hämtas."
    return json_response({"hours": hours, "expected": len(expected), "error": error})


def nonnegative(value):
    return type(value) in (int, float) and math.isfinite(value) and value >= 0


def forecast_samples(document):
    hours = parse_hourly(document)
    hourly = document["hourly"]
    snow_cover = {}
    covered = None
    thaw = 0
    fallen = hourly.get("snowfall", ())
    depths = hourly.get("snow_depth", ())
    for index, stamp in enumerate(hourly["time"]):
        snowfall = fallen[index] if index < len(fallen) else None
        depth = depths[index] if index < len(depths) else None
        if nonnegative(snowfall) and snowfall >= 0.1:
            covered, thaw = True, 0
        elif covered:
            temp = hours.get(stamp - HOUR, (None, None))[0]
            thaw += max(0, temp - 1) if temp is not None else 0
            if thaw >= 12:
                covered = False
        elif not nonnegative(snowfall):
            covered = None
        elif covered is None and nonnegative(depth):
            covered = depth >= 0.01
        snow_cover[stamp] = covered

    minutely = document.get("minutely_15", {})
    radiation = {}
    if document.get("minutely_15_units", {}).get("shortwave_radiation") == "W/m²":
        radiation = {stamp - QUARTER: value
                     for stamp, value in zip(minutely["time"], minutely["shortwave_radiation"], strict=True)
                     if type(stamp) is int and stamp % QUARTER == 0 and nonnegative(value)}
    return hours, radiation, snow_cover


def forecast_payload(samples, now, fetched_at):
    hours, radiation, snow_cover = samples
    hour_start = now // HOUR * HOUR
    quarter_start = now // QUARTER * QUARTER
    quarters = {}
    for stamp in range(quarter_start, quarter_start + 48 * HOUR, QUARTER):
        hour = stamp // HOUR * HOUR
        temp, hourly_sun = hours.get(hour, (None, None))
        sun = radiation.get(stamp, hourly_sun)
        if temp is not None or sun is not None or hour in snow_cover:
            quarters[stamp] = temp, sun, snow_cover.get(hour)
    return {"hours": {stamp: hours[stamp] for stamp in range(hour_start, hour_start + 48 * HOUR, HOUR)
                      if stamp in hours}, "quarters": quarters, "fetchedAt": fetched_at}


def weather_forecast(location, now, refresh):
    start = now // HOUR * HOUR
    with WEATHER_LOCK:
        cached_at, cached_start, cached_samples = FORECAST_CACHE.get(location, (0, 0, ({}, {}, {})))
        if not refresh and cached_start == start and now - cached_at < 1800:
            return json_response(forecast_payload(cached_samples, now, cached_at))
        try:
            params = weather_params(location)
            params.update(hourly=params["hourly"] + ",snowfall,snow_depth",
                          minutely_15="shortwave_radiation", past_days=14, forecast_days=4)
            samples = forecast_samples(read_json(FORECAST_URL, params))
            payload = forecast_payload(samples, now, now)
            if not payload["hours"]:
                raise ValueError("Empty weather forecast")
        except (OSError, ValueError, KeyError, TypeError):
            payload = forecast_payload(cached_samples, now, cached_at)
            return json_response({**payload, "stale": True, "error": "Väderprognosen kunde inte hämtas."})
        FORECAST_CACHE[location] = now, start, samples
    return json_response(payload)


def weather_response(path):
    route = urlsplit(path)
    params = parse_qs(route.query)
    try:
        now = int(time())
        if route.path.endswith("/forecast"):
            return weather_forecast(FRESTA, now, params.get("refresh") == ["1"])

        first, last = (date.fromisoformat(params[key][0]) for key in ("from", "to"))
        if first < FIRST_QUARTER_DATE or not 0 <= (last - first).days <= 30:
            raise ValueError
        start = swedish_midnight(first) // 1000
        stop = min(swedish_midnight(last + timedelta(days=1)) // 1000, now // HOUR * HOUR)
        return weather_history(FRESTA, start, stop)
    except (ValueError, KeyError, OverflowError):
        return json_response({"error": "Sökningen eller datumintervallet är ogiltigt."}, 400)
    except (OSError, sqlite3.Error):
        return json_response({"error": "Väderdata är tillfälligt otillgängliga."}, 502)
