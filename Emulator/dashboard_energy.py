"""Dashboard energy in Wh, indexed by local day and elapsed 15-minute intervals."""

import csv
import json
from datetime import timedelta
from http.client import HTTPException
from urllib.request import urlopen

from battery_power import history as direct_battery
from energy_meter import DIRECTIONS, IMPORT_DIR, read_meter_csv
from energy_prices import QUARTER_MS, quarters_for_day, swedish_today


BODY_LIMIT = 4095
QUARTER_SECONDS = QUARTER_MS // 1000


def total(quarters):
    observed = [value for value in quarters if value is not None]
    return [sum(column) for column in zip(*observed)] if observed else None


def board_view(board_ip, endpoint, today):
    query = "?coverage=2" if endpoint == "grid-energy" else ""
    timeout = 0.8 if endpoint == "battery" else 2.0
    with urlopen(f"http://{board_ip}/api/{endpoint}{query}", timeout=timeout) as response:
        body = response.read(BODY_LIMIT + 1)
    if len(body) > BODY_LIMIT:
        raise ValueError("Kortets energisvar är för stort.")
    view = json.loads(body)
    starts = quarters_for_day(today)
    if (not isinstance(view, dict) or view.get("simulated") is not False
            or view.get("start") != starts.start // 1000
            or "watts" not in view
            or not isinstance(view.get("quarters"), list) or len(view["quarters"]) != len(starts)
            or not isinstance(view.get("days"), list) or len(view["days"]) != 10):
        raise ValueError("Kortets energisvar är ogiltigt eller inaktuellt.")
    money = view.get("past_money")
    if (not isinstance(money, list) or len(money) != 3 or
            any(not isinstance(day, list) or len(day) != 3 or type(day[2]) is not bool
                or any(value is not None and (type(value) not in (int, float) or not -1e12 <= value <= 1e12)
                       for value in day[:2]) for day in money)):
        view.pop("past_money", None)
    watts = view["watts"]
    if watts is not None and (type(watts) not in (int, float) or not -10**9 <= watts <= 10**9):
        raise ValueError("Kortets energisvar har ogiltig effekt.")
    for key, maximum in (("battery_soc", 100), ("battery_stored_kwh", float("inf"))):
        value = view.get(key)
        if type(value) not in (int, float) or not 0 <= value <= maximum or value == float("inf"):
            view.pop(key, None)
    battery = endpoint == "battery"
    lengths = (3,) if battery else (3, 4)
    for key, limit in (("quarters", QUARTER_SECONDS), ("days", 90000)):
        bins = view[key]
        if any(value is not None and (
            not isinstance(value, list) or len(value) not in lengths
            or any(type(field) is not int or field < 0 or field > 10**9 for field in value)
            or not any(value[2:]) or any(seconds > limit for seconds in value[2:])
        ) for value in bins):
            raise ValueError("Kortets energisvar har ogiltiga intervallvärden.")
        if not battery:
            view[key] = [grid_bin(value) for value in bins]
    return view


def grid_bin(value):
    if value is None or len(value) == 4:
        return value
    # Older firmware recorded import only.
    return [value[0], 0, value[2], 0]


def grid_imports():
    measured = ({}, {})
    for path in sorted(IMPORT_DIR.glob("Mätvärdesexport_*")):
        if path.suffix.casefold() != ".csv":
            continue
        for index, direction in enumerate(DIRECTIONS):
            if not path.stem.casefold().endswith(" " + direction.casefold()):
                continue
            try:
                info = path.stat()
                measured[index].update(read_meter_csv(path, direction, info.st_mtime_ns, info.st_size))
            except (OSError, ValueError, csv.Error):
                continue
    return measured


def grid_interval(stamp, imported, exported):
    if stamp not in imported and stamp not in exported:
        return None
    return [round(imported.get(stamp, 0) * 1000), round(exported.get(stamp, 0) * 1000),
            QUARTER_SECONDS if stamp in imported else 0, QUARTER_SECONDS if stamp in exported else 0]


def prefer_coverage(imported, live):
    if imported is None or live is None:
        return imported if live is None else live
    first = live if live[2] > imported[2] else imported
    second = live if live[3] > imported[3] else imported
    return [first[0], second[1], first[2], second[3]]


def grid_view(today, board):
    imported, exported = grid_imports()
    days = []
    for ago in range(9, -1, -1):
        intervals = quarters_for_day(today - timedelta(days=ago))
        quarters = [grid_interval(stamp, imported, exported) for stamp in intervals]
        if not ago and board:
            quarters = [prefer_coverage(file_value, live) for file_value, live in zip(quarters, board["quarters"])]
        aggregate = total(quarters)
        if ago and board:
            aggregate = prefer_coverage(aggregate, board["days"][9 - ago])
        days.append(aggregate)
    view = dict(start=intervals.start // 1000, watts=board["watts"] if board else None,
                simulated=False, quarters=quarters, days=days)
    if board and "past_money" in board:
        view["past_money"] = board["past_money"]
    return view


def more_battery_coverage(board, local):
    return local if local and (not board or local[2] > board[2]) else board


def battery_view(today, board):
    # Poll the dongle directly while the board lacks a collector for its power register.
    board_collects = board and (board["watts"] is not None or board.get("estimated") is True)
    local = direct_battery.view(today, poll=not board_collects)
    if not board or not (board["watts"] is not None or any(board["days"]) or board.get("battery_soc") is not None):
        return local
    quarters = [more_battery_coverage(remote, direct) for remote, direct in zip(board["quarters"], local["quarters"])]
    days = [more_battery_coverage(remote, direct) for remote, direct in zip(board["days"], local["days"])]
    if quarters != board["quarters"]:
        days[-1] = total(quarters)
    return {**board, "watts": board["watts"] if board["watts"] is not None else local["watts"],
            "quarters": quarters, "days": days, "estimated": board.get("estimated") is True or any(local["days"])}


def response(board_ip, endpoint, separate_coverage=False):
    today = swedish_today()
    battery = endpoint == "battery"
    try:
        board = board_view(board_ip, endpoint, today)
    except (OSError, ValueError, HTTPException):
        board = None
    view = battery_view(today, board) if battery else grid_view(today, board)
    if not battery and not separate_coverage:
        for key in ("quarters", "days"):
            view[key] = [value[:3] if value and value[2] else None for value in view[key]]
    return json.dumps(view, separators=(",", ":"), allow_nan=False).encode()
