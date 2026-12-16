"""Read Huawei SDongle power directly and keep the emulator's measured intervals."""

import logging
import sqlite3
import struct
from contextlib import closing
from datetime import timedelta
from pathlib import Path
from threading import Lock
from time import monotonic, time

from energy_prices import QUARTER_MS, quarters_for_day
from modbus import HEADER, REQUEST, inverter_response


DONGLE = ("192.168.1.248", 502)
UNIT, POWER_REGISTER = 100, 37504
QUARTER_SECONDS = QUARTER_MS // 1000
POLL_SECONDS = 15
MAX_GAP_SECONDS = 45
LOGGER = logging.getLogger(__name__)


def read_watts():
    request = (1, UNIT, POWER_REGISTER, 2)
    packet = REQUEST.pack(1, 0, 6, UNIT, 3, POWER_REGISTER, 2)
    payload = inverter_response(DONGLE, packet, request, connect_delay=1.5)[HEADER.size:]
    if payload[0] == 0x83:
        raise ValueError(f"Huawei-dongeln svarade med Modbus-felkod 0x{payload[1]:02X}.")
    watts, = struct.unpack(">i", payload[2:])
    if watts in (-2147483648, 2147483647):
        raise ValueError("Huawei-dongeln saknar ett aktuellt effektvärde.")
    return watts


class PowerHistory:
    def __init__(self, path):
        self.path = path
        self.lock = Lock()
        self.last_attempt = float("-inf")
        self.latest = None

    def sample(self, earliest):
        attempt = monotonic()
        if attempt - self.last_attempt < POLL_SECONDS:
            return
        self.last_attempt = attempt
        try:
            watts = read_watts()
        except (OSError, ValueError):
            return
        now = int(time())
        if self.latest:
            previous, last_watts = self.latest
            if 0 < now - previous <= MAX_GAP_SECONDS:
                try:
                    self.save(previous, now, last_watts, earliest)
                except sqlite3.Error as error:
                    LOGGER.warning("Kunde inte spara batterihistoriken: %s", error)
        self.latest = now, watts

    def save(self, start, end, watts, earliest):
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("""
                CREATE TABLE IF NOT EXISTS quarters (
                    stamp INTEGER PRIMARY KEY,
                    charged REAL NOT NULL,
                    discharged REAL NOT NULL,
                    seconds INTEGER NOT NULL
                )
            """)
            while start < end:
                quarter = start // QUARTER_SECONDS * QUARTER_SECONDS
                boundary = min(end, quarter + QUARTER_SECONDS)
                seconds = boundary - start
                db.execute("""
                    INSERT INTO quarters VALUES (?, ?, ?, ?)
                    ON CONFLICT(stamp) DO UPDATE SET
                        charged = charged + excluded.charged,
                        discharged = discharged + excluded.discharged,
                        seconds = seconds + excluded.seconds
                """, (quarter, max(watts, 0) * seconds / 3600, max(-watts, 0) * seconds / 3600, seconds))
                start = boundary
            db.execute("DELETE FROM quarters WHERE stamp < ?", (earliest,))

    def view(self, today, poll):
        intervals = [quarters_for_day(today - timedelta(days=ago)) for ago in range(9, -1, -1)]
        earliest = intervals[0].start // 1000
        with self.lock:
            if poll:
                self.sample(earliest)
            else:
                # The physical board is collecting. Start a new interval if we take over again.
                self.latest = None
            watts = self.latest[1] if self.latest and 0 <= time() - self.latest[0] < MAX_GAP_SECONDS else None
            readings = {}
            if self.path.is_file():
                try:
                    with closing(sqlite3.connect(self.path)) as db:
                        readings = {stamp: tuple(values) for stamp, *values in db.execute(
                            "SELECT stamp, charged, discharged, seconds FROM quarters WHERE stamp >= ? AND stamp < ?",
                            (earliest, intervals[-1].stop // 1000))}
                except sqlite3.Error as error:
                    LOGGER.warning("Kunde inte läsa batterihistoriken: %s", error)

        days = []
        for day in intervals:
            quarters = [readings.get(stamp // 1000) for stamp in day]
            bins = [row for row in quarters if row is not None]
            days.append([round(sum(column)) for column in zip(*bins)] if bins else None)
        return dict(start=intervals[-1].start // 1000, watts=watts, simulated=False, estimated=True,
                    quarters=[[round(value) for value in row] if row is not None else None for row in quarters],
                    days=days)


history = PowerHistory(Path(__file__).with_name("battery-power.sqlite3"))
