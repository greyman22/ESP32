"""Byt återstående urladdning via Huawei LUNA:s lokala veckoschema."""

import argparse
import json
import struct
from datetime import datetime
from pathlib import Path
from zoneinfo import ZoneInfo, ZoneInfoNotFoundError

from huawei_battery_probe import (
    INVERTER_UNIT, TOU_PERIOD, TOU_REGISTER_COUNT, TOU_SCHEDULE, WORKING_MODE,
    clock, read_registers, schedule_periods, write_schedule,
)


def local_now():
    try:
        stockholm = ZoneInfo("Europe/Stockholm")
    except ZoneInfoNotFoundError:
        # Windows utan tzdata använder datorns inställda tidszon.
        return datetime.now().astimezone()
    return datetime.now(stockholm)


def quarter_window(value):
    def minutes(part):
        if part == "24:00":
            return 1440
        if len(part) == 5 and part[2] == ":" and (part[:2] + part[3:]).isascii():
            try:
                hours, mins = int(part[:2]), int(part[3:])
            except ValueError:
                pass
            else:
                if 0 <= hours < 24 and mins in (0, 15, 30, 45) and clock(hours * 60 + mins) == part:
                    return hours * 60 + mins
        raise ValueError

    try:
        first, last = map(minutes, value.split("-"))
        if last - first >= 15:
            return first, last - 1
    except ValueError:
        pass
    raise argparse.ArgumentTypeError("Ange en period som HH:MM-HH:MM med tider på kvartsskiften.")


def next_quarter(now):
    return (now.hour * 60 + now.minute) // 15 * 15 + 15


def replace_discharge(raw, weekday, cutoff, windows):
    if any(start < cutoff for start, _ in windows):
        raise ValueError(f"Nya perioder måste börja tidigast {clock(cutoff)}.")

    merged = {}

    def add(start, end, action, mask):
        if mask:
            if start >= end:
                raise ValueError("En kvarvarande period skulle bli för kort för dongelns tidsschema.")
            key = start, end, action
            merged[key] = merged.get(key, 0) | mask

    for start, end, action, mask in schedule_periods(raw):
        if action == 1 and mask & weekday and end >= cutoff:
            add(start, end, action, mask & ~weekday)
            if start < cutoff:
                add(start, cutoff - 1, action, weekday)
        else:
            add(start, end, action, mask)
    for start, end in windows:
        add(start, end, 1, weekday)

    rows = sorted((*period, mask) for period, mask in merged.items())
    if len(rows) > 14:
        raise ValueError(f"Förslaget kräver {len(rows)} av dongelns 14 perioder.")
    today = [(start, end) for start, end, _, mask in rows if mask & weekday]
    if any(end >= next_start for (_, end), (next_start, _) in zip(today, today[1:])):
        raise ValueError("Perioderna överlappar varandra eller dagens befintliga laddning.")
    body = b"".join(TOU_PERIOD.pack(*period) for period in rows)
    return (struct.pack(">H", len(rows)) + body).ljust(TOU_REGISTER_COUNT * 2, b"\0")


def read_schedule():
    raw = read_registers(INVERTER_UNIT, TOU_SCHEDULE, TOU_REGISTER_COUNT)
    schedule_periods(raw)
    return raw


def show_today(label, raw, weekday):
    print(label)
    for start, end, action, mask in sorted(schedule_periods(raw)):
        if mask & weekday:
            print(f"  {clock(start)}–{clock(end)}  {('Laddning', 'Urladdning')[action]}")


def apply_schedule(before, after):
    try:
        write_schedule(INVERTER_UNIT, after)
    except (OSError, ValueError) as error:
        print(f"Skrivsvar: {error}. Läser tillbaka schemat.")
    try:
        current = read_schedule()
    except (OSError, ValueError) as error:
        raise ValueError("Ändringen kunde inte verifieras. Läs schemat igen innan du försöker på nytt.") from error
    if current == before:
        raise ValueError("Dongeln behöll det tidigare schemat.")
    if current != after:
        raise ValueError("Dongeln rapporterar ett annat schema än det avsedda. Läs av det innan du gör fler ändringar.")
    print("OK | verifierat genom återläsning från dongeln.")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    options = parser.add_mutually_exclusive_group()
    options.add_argument("--window", action="append", type=quarter_window, metavar="HH:MM-HH:MM",
                         help="Ersätt all återstående urladdning idag. Upprepa för flera perioder.")
    options.add_argument("--clear", action="store_true", help="Ta bort all återstående urladdning idag.")
    options.add_argument("--restore", type=Path, metavar="FIL", help="Återställ från en säkerhetskopia.")
    parser.add_argument("--apply", action="store_true", help="Skriv till dongeln. Standard är en förhandsvisning.")
    args = parser.parse_args(argv)
    if args.apply and not (args.window or args.clear or args.restore):
        parser.error("--apply kräver --window, --clear eller --restore.")

    try:
        now = local_now()
        weekday = 1 << ((now.weekday() + 1) % 7)
        cutoff = next_quarter(now)
        before = read_schedule()
        print(f"Lokalt datum och klockslag: {now:%Y-%m-%d %H:%M %z}")
        show_today("Dagens schema i dongeln", before, weekday)
        if not (args.window or args.clear or args.restore):
            return 0

        if args.restore:
            saved = json.loads(args.restore.read_text(encoding="utf-8"))
            after = bytes.fromhex(saved["before"])
            if len(after) != TOU_REGISTER_COUNT * 2:
                raise ValueError("Säkerhetskopian har fel storlek.")
            if before == after:
                print("Ursprungsschemat finns redan i dongeln.")
                return 0
            if before != bytes.fromhex(saved["after"]):
                raise ValueError("Schemat har ändrats sedan kopian togs. Återställningen skulle skriva över andra ändringar.")
        else:
            after = replace_discharge(before, weekday, cutoff, args.window or [])
        if sorted(schedule_periods(before)) == sorted(schedule_periods(after)):
            print("Schemat har redan de begärda tiderna.")
            return 0
        show_today("Föreslaget schema", after, weekday)
        if not args.apply:
            print("Förhandsvisning. Lägg till --apply för att skriva.")
            return 0

        mode, = struct.unpack(">H", read_registers(INVERTER_UNIT, WORKING_MODE, 1))
        if mode != 5:
            raise ValueError(f"Förväntade Huawei LUNA-tidsschema (5), fick driftläge {mode}.")
        if not args.restore:
            folder = Path(__file__).resolve().parents[1] / "Verktyg" / "arbete"
            folder.mkdir(parents=True, exist_ok=True)
            backup = folder / f"huawei-schema-{now:%Y%m%d-%H%M%S-%f}.json"
            with backup.open("x", encoding="utf-8") as file:
                json.dump({"before": before.hex(), "after": after.hex()}, file, indent=2)
            print(f"Säkerhetskopia: {backup}", flush=True)
        if read_schedule() != before:
            raise ValueError("Schemat har ändrats under körningen. Förhandsvisa det nya schemat först.")
        current = local_now()
        if not args.restore and (current.date() != now.date() or next_quarter(current) != cutoff):
            raise ValueError("Ett nytt kvartsskifte passerade under körningen. Kör kommandot igen.")
        apply_schedule(before, after)
        if not args.restore:
            print("Dongeln använder veckodagar. Återställ efter dagens körning om ändringen bara ska gälla idag.")
    except (OSError, ValueError, KeyError) as error:
        print(f"FEL | {error}")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
