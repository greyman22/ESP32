"""Pass HomeWizard measurement JSON to the emulated ESP32."""

import json
from http.client import HTTPConnection
from math import isfinite


P1_HOST = "192.168.1.249"
MEASUREMENT_PATH = "/api/v1/data"
BODY_LIMIT = 4095
FIELDS = ("active_power_w", "total_power_import_kwh", "total_power_export_kwh")
PHASE_FIELDS = tuple(f"active_power_l{phase}_w" for phase in range(1, 4))


def live_reading():
    connection = HTTPConnection(P1_HOST, timeout=2.0)
    try:
        connection.request("GET", MEASUREMENT_PATH, headers={"Accept": "application/json"})
        response = connection.getresponse()
        if response.status != 200:
            raise OSError(f"P1-mätaren svarade med HTTP {response.status}.")
        body = response.read(BODY_LIMIT + 1)
    finally:
        connection.close()
    if len(body) > BODY_LIMIT:
        raise ValueError("P1-svaret är för stort.")
    payload = json.loads(body)
    if not isinstance(payload, dict):
        raise ValueError("P1-svaret saknar mätvärden.")
    reading = {field: payload.get(field) for field in FIELDS}
    for field, value in reading.items():
        if (type(value) not in (int, float) or not isfinite(value)
                or (field != "active_power_w" and value < 0)):
            raise ValueError("P1-svaret innehåller ogiltiga mätvärden.")
    for field in PHASE_FIELDS:
        value = payload.get(field)
        if type(value) in (int, float) and isfinite(value):
            reading[field] = value
    return reading
