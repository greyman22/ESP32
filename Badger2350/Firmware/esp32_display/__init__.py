"""BadgeOS app: read-only ESP32 home dashboard, refreshed every five minutes."""
import os
import sys
import time

APP = "/system/apps/esp32_display"
sys.path.insert(0, APP)
os.chdir(APP)

import network
import socket
import json
from display_model import EMPTY_HOME, home_values, home_layout, read_home

ESP32_IP = "192.168.1.198"
INTERVAL_MS = 5 * 60 * 1000
# RTC minute alarms can land on a minute boundary, slightly before 300 ticks.
ALARM_TOLERANCE_MS = 65000
state = {"payload": None}
try:
    State.load("esp32_display", state)
except Exception:
    pass
try:
    readings = home_values(state["payload"])
except (ValueError, KeyError, TypeError):
    readings = None
last_attempt = None
alarm_armed = False
wifi_pending = None
status_after_shutdown = "data_error"


def paint(rects):
    for x, y, w, h, shade in rects:
        if w and h:
            screen.pen = color.rgb(shade, shade, shade)
            screen.shape(shape.rectangle(x,y,w,h))
    badge.update()


def fetch_json(path):
    sock = socket.socket()
    try:
        sock.settimeout(8)
        sock.connect((ESP32_IP, 80))
        request = "GET " + path + " HTTP/1.0\r\nHost: " + ESP32_IP + "\r\nConnection: close\r\n\r\n"
        sock.sendall(request.encode())
        data = bytearray()
        body_start = None
        content_length = None
        while True:
            chunk = sock.recv(1024)
            if not chunk: break
            data.extend(chunk)
            if len(data) > (8192 if path=="/api/badger" else 32768): raise ValueError("Response too large")
            if body_start is None:
                end = data.find(b"\r\n\r\n")
                if end >= 0:
                    body_start = end+4
                    lines = bytes(data[:end]).split(b"\r\n")
                    status = lines[0].split()
                    if len(status)<2 or status[1]!=b"200": raise ValueError("HTTP error")
                    for line in lines[1:]:
                        if line.lower().startswith(b"content-length:"):
                            content_length = int(line.split(b":",1)[1].strip())
            if body_start is not None and content_length is not None and len(data)-body_start>=content_length:
                break
        if body_start is None: raise ValueError("Missing HTTP header")
        if content_length is not None and len(data)-body_start<content_length: raise ValueError("Incomplete HTTP response")
        body = data[body_start:] if content_length is None else data[body_start:body_start+content_length]
        return json.loads(body.decode("utf-8"))
    finally:
        sock.close()


def arm_alarm():
    global alarm_armed
    try:
        rtc.clear_alarm()
        rtc.set_alarm(minutes=5)
        alarm_armed = True
    except Exception:
        alarm_armed = False


def shutdown_wifi(wlan):
    """Disable the station and confirm it is inactive, even after errors."""
    for attempt in range(3):
        try:
            if not wlan.active():
                return True
        except Exception:
            pass
        try:
            wlan.disconnect()
        except Exception:
            pass  # Still try disabling the interface if disconnect fails.
        try:
            wlan.active(False)
        except Exception:
            pass
        try:
            if not wlan.active():
                return True
        except Exception:
            pass
        if attempt<2:
            time.sleep_ms(100)
    print("ESP32 display: WiFi shutdown not confirmed")
    return False


def refresh():
    global readings, last_attempt, alarm_armed, wifi_pending, status_after_shutdown
    alarm_armed = False
    last_attempt = time.ticks_ms()
    current = None
    wlan = None
    failure_status = "wifi_error"
    if readings is None:
        paint(home_layout(EMPTY_HOME,"connecting"))
    try:
        from wifi_local import WIFI_SSID, WIFI_PASSWORD
        wlan = network.WLAN(network.STA_IF)
        wifi_pending = wlan
        wlan.active(True)
        if not wlan.isconnected():
            wlan.connect(WIFI_SSID, WIFI_PASSWORD)
            start = time.ticks_ms()
            while not wlan.isconnected() and time.ticks_diff(time.ticks_ms(), start) < 20000:
                time.sleep_ms(250)
        if not wlan.isconnected(): raise OSError("WiFi timeout")
        failure_status = "data_error"
        current = read_home(fetch_json)
    except Exception as error:
        print("ESP32 display:", type(error).__name__)
    finally:
        # Sockets are closed by fetch_json before disabling the radio, on every path.
        if wlan is not None and shutdown_wifi(wlan):
            wifi_pending = None

    # Drawing and saving only happen after WiFi shutdown has been attempted.
    if current is not None:
        if readings != current:
            state["payload"] = dict(current)
            state["payload"]["schema"] = 1
            state["payload"]["simulated"] = False
            try: State.modify("esp32_display", state)
            except Exception: pass
        readings = current
    status = "ok" if current is not None else "stale" if readings is not None else failure_status
    status_after_shutdown = status
    if wifi_pending is not None:
        status = "wifi_shutdown_error"
    paint(home_layout(readings if readings is not None else EMPTY_HOME,status))
    if wifi_pending is None:
        arm_alarm()


def update():
    global wifi_pending
    if wifi_pending is not None:
        if not shutdown_wifi(wifi_pending):
            time.sleep_ms(500)
            return  # Do not deep-sleep or start another request with WiFi unconfirmed.
        wifi_pending = None
        paint(home_layout(readings if readings is not None else EMPTY_HOME,
                          status_after_shutdown))
        arm_alarm()
    if last_attempt is None or badge.pressed(BUTTON_B) or time.ticks_diff(time.ticks_ms(), last_attempt) >= INTERVAL_MS - ALARM_TOLERANCE_MS:
        refresh()
        if wifi_pending is not None:
            return
    # Do not deep-sleep until an alarm is successfully armed.
    if not alarm_armed:
        arm_alarm()
        if not alarm_armed:
            time.sleep_ms(500)
            return
    # Same sleep/wake mechanism as the factory clock app; B also forces a refresh.
    wait_for_button_or_alarm(timeout=5000)


def on_exit():
    try: rtc.clear_alarm()
    except Exception: pass
    # Also disable the radio when leaving the app, even if a refresh was interrupted.
    try:
        shutdown_wifi(wifi_pending if wifi_pending is not None else network.WLAN(network.STA_IF))
    except Exception as error:
        print("ESP32 display: WiFi exit", type(error).__name__)


run(update)
