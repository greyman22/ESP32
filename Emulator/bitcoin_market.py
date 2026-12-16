"""BTC/USD 24-hour stats and daily closing prices for the emulator bridge."""
import json
import math
from datetime import datetime, timedelta, timezone
from functools import lru_cache
from urllib.parse import urlencode
from urllib.request import Request, urlopen

PRODUCT = "https://api.coinbase.com/api/v3/brokerage/market/products/BTC-USD"
EXCHANGE = "https://api.exchange.coinbase.com/products/BTC-USD"
DAYS = 30


def positive(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise ValueError("Coinbase gav ett ogiltigt pris.")
    return number


def download(url):
    request = Request(url, headers={"Accept": "application/json", "User-Agent": "ESP32-Dashboard/1.0"})
    with urlopen(request, timeout=2.0) as response:
        return json.loads(response.read(8192))


@lru_cache(maxsize=1)
def trend(bucket):
    try:
        result = download(PRODUCT)
        last = positive(result["price"])
        factor = positive(1 + float(str(result["price_percentage_change_24h"]).rstrip("%")) / 100)
        return positive(last / factor), last
    except (OSError, ValueError, KeyError, TypeError):
        result = download(EXCHANGE + "/stats")
        return positive(result["open"]), positive(result["last"])


@lru_cache(maxsize=1)
def history(hour):
    end = datetime.fromtimestamp(hour * 3600, timezone.utc).replace(hour=0, minute=0, second=0, microsecond=0)
    start = end - timedelta(days=DAYS)
    day_zero = int(start.timestamp())
    query = urlencode({"start": day_zero, "end": int(end.timestamp()), "granularity": "ONE_DAY"})
    try:
        candles = download(PRODUCT + "/candles?" + query)["candles"]
        return daily_samples(((row["start"], row["close"]) for row in candles), day_zero)
    except (OSError, ValueError, KeyError, TypeError):
        query = urlencode({"start": start.isoformat(), "end": end.isoformat(), "granularity": 86400})
        candles = download(EXCHANGE + "/candles?" + query)
        return daily_samples(((row[0], row[4]) for row in candles if isinstance(row, list) and len(row) >= 5), day_zero)


def daily_samples(candles, day_zero):
    samples = [0.0] * DAYS
    for timestamp, price in candles:
        offset = int(timestamp) - day_zero
        if 0 <= offset < DAYS * 86400 and offset % 86400 == 0:
            samples[offset // 86400] = positive(price)
    if sum(value > 0 for value in samples) < 2:
        raise ValueError("Coinbase gav för få historikvärden.")
    return samples


def market_data(path):
    now = int(datetime.now(timezone.utc).timestamp())
    values = trend(now // 300) if path == "trend" else history(now // 3600)
    return ",".join(f"{value:.2f}" for value in values).encode("ascii")
