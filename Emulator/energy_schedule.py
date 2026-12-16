"""Local SE3 and Fresta data for representative battery schedules."""

from contextlib import closing
from datetime import timedelta

from energy_prices import FIRST_QUARTER_DATE, cached_prices, quarters_for_day, swedish_today
from energy_weather import FRESTA, cached_history, json_response, weather_connection


def schedule_history_response():
    last = swedish_today() - timedelta(days=1)
    if last < FIRST_QUARTER_DATE:
        return json_response({"days": []})
    prices = cached_prices(FIRST_QUARTER_DATE, last)
    start = quarters_for_day(FIRST_QUARTER_DATE).start // 1000
    stop = quarters_for_day(last).stop // 1000
    with closing(weather_connection()) as connection:
        weather = cached_history(connection, FRESTA, start, stop)

    days = []
    day = FIRST_QUARTER_DATE
    while day <= last:
        times = quarters_for_day(day)
        # A representative wall-clock day has exactly 96 slots.
        if len(times) == 96 and all(stamp in prices for stamp in times):
            hours = [weather.get(stamp // 1000, (None, None)) for stamp in times[::4]]
            days.append([day.isoformat(), times.start, [prices[stamp] for stamp in times], hours])
        day += timedelta(days=1)
    return json_response({"days": days})
