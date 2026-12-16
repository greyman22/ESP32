"""Read-only Modbus TCP for the SolarEdge emulation modes."""
import ipaddress
import re
import socket
import struct
from time import sleep

FIRST_REGISTER = 40083
LAST_REGISTER = 40107
REQUEST = struct.Struct(">HHHBBHH")
HEADER = struct.Struct(">HHHB")

def read_request(data):
    if len(data) != REQUEST.size:
        raise ValueError("Modbus-frågan har fel längd.")
    transaction, protocol, length, unit, function, start, count = REQUEST.unpack(data)
    if (protocol != 0 or length != 6 or function != 3 or count < 1
            or start < FIRST_REGISTER or start + count - 1 > LAST_REGISTER):
        raise ValueError("Endast läsning av SolarEdges mätregister stöds.")
    return transaction, unit, start, count


def inverter_address(sketch):
    source = sketch.read_text(encoding="utf-8-sig")
    host = re.search(r"^\s*const IPAddress inverter\(([^\n()]*)\);", source, re.M)
    port = re.search(r"^\s*constexpr uint16_t port = (\d+);", source, re.M)
    if not host or not port:
        raise ValueError("Kontrollera IP-adress och port i SolarEdgeMonitor.ino.")
    try:
        address = str(ipaddress.IPv4Address(re.sub(r"\s+", "", host[1]).replace(",", ".")))
        number = int(port[1])
        if not 1 <= number <= 65535:
            raise ValueError
    except ValueError as exc:
        raise ValueError("Kontrollera IP-adress och port i SolarEdgeMonitor.ino.") from exc
    return address, number


def inverter_response(address, data, request, *, timeout=1.0, connect_delay=0):
    transaction, unit, _, count = request
    with socket.create_connection(address, timeout=timeout) as connection:
        if connect_delay:
            sleep(connect_delay)
        connection.sendall(data)
        with connection.makefile("rb") as stream:
            header = stream.read(HEADER.size)
            if len(header) != HEADER.size:
                raise ValueError("Växelriktaren gav inget fullständigt Modbus-svar.")
            response_id, protocol, length, response_unit = HEADER.unpack(header)
            if (response_id != transaction or protocol != 0 or response_unit != unit
                    or length not in (3, 3 + count * 2)):
                raise ValueError("Växelriktaren gav ett oväntat Modbus-svar.")
            payload = stream.read(length - 1)
    if len(payload) != length - 1:
        raise ValueError("Växelriktarens Modbus-svar avbröts.")
    if not ((length == 3 and payload[0] == 0x83)
            or (length == 3 + count * 2 and payload[:2] == bytes((3, count * 2)))):
        raise ValueError("Växelriktaren gav ett oväntat Modbus-svar.")
    return header + payload
