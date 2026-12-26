r"""Modbus-prov för Huawei-dongeln.

Bekräftat på anläggningen:
  * ID 100, register 37504: momentan batterieffekt via Modbus TCP på port 502.
    Tidigare lokalt test gav 0 W. Kortet har också visat 6 001 W från registret.
  * ID 1, register 37758–37760: direkt från datorn 70 %, 20,700 kWh
    nominellt och 14,490 kWh uppskattat lagrat. ID 16 gav undantag 0x04.
  * ID 1, register 47086 och 47255: direkt från datorn 2026-12-19.
    Driftläge 5 (Huawei LUNA), fem sparade perioder, alla veckodagar.
    Laddning 01:00-05:29 och 13:45-14:14.
    Urladdning 07:15-09:59, 15:15-21:29 och 21:30-23:59.

Steg 1: python -B .\Emulator\huawei_battery_probe.py
Steg 2: python -B .\Emulator\huawei_battery_probe.py status
Steg 3: python -B .\Emulator\huawei_battery_probe.py schema --unit 1
        Läs driftläge och sparat tidsschema. Inga register skrivs.
Steg 4: python -B .\Emulator\huawei_battery_probe.py schema-test
        Ändra urladdningens sluttid från 09:58 till 09:57. Återställ med --restore.
"""

import argparse
import socket
import struct
import sys
from time import sleep

from battery_power import DONGLE, POWER_REGISTER, UNIT
from modbus import HEADER, REQUEST, inverter_response


CAPACITY = 37758
SOC = 37760
INVERTER_UNIT = 1
WORKING_MODE = 47086
TOU_SCHEDULE = 47255
TOU_REGISTER_COUNT = 43
TOU_PERIOD = struct.Struct(">HHBB")
WORKING_MODES = {
    0: "Adaptivt",
    1: "Fast laddning/urladdning",
    2: "Maximera egenanvändning",
    3: "Tidsschema (LG)",
    4: "Full inmatning till nätet",
    5: "Tidsschema (Huawei LUNA)",
}
WEEKDAYS = ("sön", "mån", "tis", "ons", "tor", "fre", "lör")


def read_registers(unit, register, count):
    packet = REQUEST.pack(1, 0, 6, unit, 3, register, count)
    reply = inverter_response(
        DONGLE, packet, (1, unit, register, count), timeout=5, connect_delay=1.5
    )
    payload = reply[HEADER.size:]
    if payload[0] == 0x83:
        raise ValueError(f"Modbus-undantag 0x{payload[1]:02X}")
    return payload[2:]


def read_power(unit):
    raw = read_registers(unit, POWER_REGISTER, 2)
    watts, = struct.unpack(">i", raw)
    if watts in (-2147483648, 2147483647):
        raise ValueError("Ingen giltig effekt rapporterades")
    direction = "laddning" if watts > 0 else "urladdning" if watts < 0 else "ingen netteffekt"
    print(f"OK | register {POWER_REGISTER} | {watts:+d} W ({direction}) | rådata {raw.hex(' ')}")


def read_status(unit):
    try:
        raw = read_registers(unit, CAPACITY, 3)
    except (TimeoutError, ValueError) as error:
        print(f"Register {CAPACITY}–{SOC}: {error}. Provar enbart laddningsprocent.", flush=True)
    else:
        capacity, level = struct.unpack(">IH", raw)
        if 0 < capacity < 2147483647 and 0 <= level <= 1000:
            print(f"OK | {CAPACITY}–{SOC} | {level / 10:.1f} % | {capacity / 1000:.3f} kWh nominellt")
            print(f"Uppskattat lagrat: {capacity * level / 1000000:.3f} kWh | rådata {raw.hex(' ')}")
            return
        print(f"Register {CAPACITY}–{SOC}: oväntade värden, rådata {raw.hex(' ')}.", flush=True)
    raw = read_registers(unit, SOC, 1)
    level, = struct.unpack(">H", raw)
    if level > 1000:
        raise ValueError(f"Ogiltig laddningsnivå, rådata {raw.hex(' ')}")
    print(f"OK | register {SOC} | {level / 10:.1f} % | rådata {raw.hex(' ')}")


def clock(minutes):
    hours, minutes = divmod(minutes, 60)
    return f"{hours:02d}:{minutes:02d}"


def read_schedule(unit):
    try:
        mode, = struct.unpack(">H", read_registers(unit, WORKING_MODE, 1))
        print(f"OK | register {WORKING_MODE} | {WORKING_MODES.get(mode, 'Okänt driftläge')} ({mode})")
    except PermissionError:
        raise
    except (OSError, ValueError) as error:
        print(f"Driftläge ({WORKING_MODE}): {type(error).__name__}: {error}", flush=True)

    try:
        raw = read_registers(unit, TOU_SCHEDULE, TOU_REGISTER_COUNT)
    except (OSError, ValueError) as error:
        raise ValueError(f"Schema ({TOU_SCHEDULE}): {type(error).__name__}: {error}") from error
    periods = schedule_periods(raw)
    print(f"OK | register {TOU_SCHEDULE} | sparade perioder: {len(periods)}")
    for start, end, action, mask in periods:
        days = ", ".join(day for i, day in enumerate(WEEKDAYS) if mask & (1 << i))
        kind = ("Laddning", "Urladdning")[action]
        print(f"  {clock(start)}–{clock(end)} | {kind} | {days or 'inga aktiva dagar'}")
    print(f"Rådata: {raw.hex(' ')}")


def schedule_periods(raw):
    count, = struct.unpack_from(">H", raw)
    if count > 14:
        raise ValueError(f"Ogiltigt antal schemaperioder: {count} | rådata {raw.hex(' ')}")
    periods = [TOU_PERIOD.unpack_from(raw, 2 + i * TOU_PERIOD.size) for i in range(count)]
    for i, (start, end, action, mask) in enumerate(periods, 1):
        if not (0 <= start < end <= 1440 and action in (0, 1) and 0 <= mask <= 127):
            raise ValueError(f"Ogiltig schemaperiod {i} | rådata {raw.hex(' ')}")
    return periods


def write_schedule(unit, raw):
    transaction = 1
    function = 0x10
    address_and_count = struct.pack(">HH", TOU_SCHEDULE, TOU_REGISTER_COUNT)
    expected = bytes((function,)) + address_and_count
    request = expected + bytes((len(raw),)) + raw
    with socket.create_connection(DONGLE, timeout=5) as connection:
        sleep(1.5)
        connection.sendall(HEADER.pack(transaction, 0, len(request) + 1, unit) + request)
        with connection.makefile("rb") as stream:
            header = stream.read(HEADER.size)
            if len(header) != HEADER.size:
                raise ValueError("Ofullständigt Modbus-svar på skrivningen")
            reply_id, protocol, length, reply_unit = HEADER.unpack(header)
            if (reply_id, protocol, reply_unit) != (transaction, 0, unit) or length not in (3, 6):
                raise ValueError("Oväntat Modbus-svar på skrivningen")
            reply = stream.read(length - 1)
    if len(reply) == 2 and reply[0] == (function | 0x80):
        raise ValueError(f"Modbus-undantag 0x{reply[1]:02X}")
    if reply != expected:
        raise ValueError("Oväntad bekräftelse på skrivningen")


def end_minutes(value):
    hours, sep, minutes = value.partition(":")
    if not sep or len(hours) != 2 or len(minutes) != 2 or not (hours.isascii() and minutes.isascii()
                                                            and hours.isdigit() and minutes.isdigit()):
        raise argparse.ArgumentTypeError("Ange sluttiden som HH:MM.")
    hours, minutes = int(hours), int(minutes)
    if hours > 23 or minutes > 59 or hours * 60 + minutes <= 7 * 60 + 15:
        raise argparse.ArgumentTypeError("Sluttiden måste vara efter 07:15 och senast 23:59.")
    return hours * 60 + minutes


def change_test_period(unit, *, original_end, restore=False):
    mode, = struct.unpack(">H", read_registers(unit, WORKING_MODE, 1))
    if mode != 5:
        raise ValueError(f"Förväntade Huawei LUNA-tidsschema (5), fick driftläge {mode}")

    before = read_registers(unit, TOU_SCHEDULE, TOU_REGISTER_COUNT)
    periods = schedule_periods(before)
    start = 7 * 60 + 15
    old_end, new_end = original_end, 9 * 60 + 57
    if restore:
        old_end, new_end = new_end, old_end

    matching = [i for i, period in enumerate(periods) if period == (start, old_end, 1, 0x7F)]
    if len(matching) != 1:
        raise ValueError(f"Hittade inte exakt en daglig urladdning {clock(start)}–{clock(old_end)}")
    if old_end == new_end:
        print(f"OK | {clock(start)}–{clock(new_end)} finns redan i dongeln.")
        return
    if any(i != matching[0] and mask and start < end and other_start < new_end
           for i, (other_start, end, _, mask) in enumerate(periods)):
        raise ValueError("Den nya tiden överlappar en annan aktiv period")

    updated = bytearray(before)
    struct.pack_into(">H", updated, 4 + matching[0] * TOU_PERIOD.size, new_end)
    print(f"Ändrar daglig urladdning {clock(start)}–{clock(old_end)} till {clock(start)}–{clock(new_end)}")
    try:
        write_schedule(unit, updated)
    except (OSError, ValueError) as error:
        print(f"Skrivsvar: {error}. Kontrollerar vad som finns sparat.", flush=True)
    try:
        after = read_registers(unit, TOU_SCHEDULE, TOU_REGISTER_COUNT)
    except (OSError, ValueError) as error:
        raise ValueError(f"Kunde inte verifiera ändringen. Kör schema för att läsa aktuell inställning. {error}") from error
    if after == before:
        raise ValueError("Återläsningen visar att schemat är oförändrat")
    if after != updated:
        raise ValueError("Återläsningen avviker från det förväntade schemat. Kör schema för att se aktuella tider.")
    print(f"OK | verifierat {clock(start)}–{clock(new_end)} | övriga register i schemat är identiska")


def read_energy(unit):
    results = 0
    for register, label in ((37784, "Idag"), (37780, "Totalt")):
        try:
            raw = read_registers(unit, register, 4)
            charge, discharge = struct.unpack(">II", raw)
            if max(charge, discharge) >= 0x7FFFFFFF:
                raise ValueError(f"Ogiltigt räknarvärde, rådata {raw.hex(' ')}")
            print(f"{label} | in {charge / 100:.2f} kWh | ut {discharge / 100:.2f} kWh")
            results += 1
        except PermissionError:
            raise
        except (OSError, ValueError) as error:
            print(f"{label} | register {register}–{register + 3} | {error}", flush=True)
    if not results:
        raise ValueError("Ingen energiräknare gick att läsa.")
    try:
        cutoff, = struct.unpack(">H", read_registers(unit, 47082, 1))
        if cutoff > 1000:
            raise ValueError("Ogiltig laddningsnivå.")
        print(f"Urladdningsgräns | {cutoff / 10:.1f} %")
    except (OSError, ValueError) as error:
        print(f"Urladdningsgräns | register 47082 | {error}")


def main(argv=None):
    parser = argparse.ArgumentParser(description="Läser batteridata och kan göra en avgränsad ändring av tidsschemat.")
    probes = {"effekt": read_power, "status": read_status, "energi": read_energy, "schema": read_schedule}
    parser.add_argument("test", choices=(*probes, "schema-test"), nargs="?", default="effekt")
    parser.add_argument("--unit", type=int, help="Prova enbart detta Modbus-ID.")
    parser.add_argument("--from-end", type=end_minutes, help="Nuvarande sluttid för schema-test (standard 09:58).")
    parser.add_argument("--restore", action="store_true", help="Återställ 09:57 till 09:58 eller tiden från --from-end.")
    args = parser.parse_args(argv)
    if args.unit is not None and not 1 <= args.unit <= 247:
        parser.error("--unit måste vara mellan 1 och 247")
    if (args.restore or args.from_end is not None) and args.test != "schema-test":
        parser.error("--restore och --from-end används med schema-test")
    if args.test == "schema-test" and args.unit not in (None, INVERTER_UNIT):
        parser.error("schema-test använder Modbus-ID 1")
    unit = args.unit if args.unit is not None else UNIT if args.test == "effekt" else INVERTER_UNIT
    functions = "FC03/FC16" if args.test == "schema-test" else "FC03"
    print(f"Ansluter till {DONGLE[0]}:{DONGLE[1]} | {functions} | test {args.test}", flush=True)
    print(f"Modbus-ID {unit}", flush=True)
    try:
        if args.test == "schema-test":
            change_test_period(unit, original_end=args.from_end or 9 * 60 + 58, restore=args.restore)
        else:
            probes[args.test](unit)
    except (OSError, ValueError) as error:
        print(f"FEL | {type(error).__name__}: {error}", flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
