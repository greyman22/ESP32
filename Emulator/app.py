"""Lokal ESP32-S3-emulator, version 1.0."""
import json
import math
import os
import re
import socket
import ssl
import sqlite3
import subprocess
import sys
import webbrowser
from html import unescape
from datetime import date
from functools import lru_cache
from http.client import HTTPException
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Lock
from time import monotonic, time
from urllib.error import HTTPError, URLError
from urllib.parse import parse_qs, unquote, urlsplit
from urllib.request import Request, urlopen
from xml.etree import ElementTree
from bitcoin_market import market_data
from build import DATA, SKETCHES, flash_image, inputs, verified
from dashboard_energy import response as dashboard_energy
from deploy_ide import BOARD_IP, PROFILE_PROMPT, find_snapshot, image_digest, store_snapshot
from energy_meter import grid_meter_response
from energy_prices import import_price_response, price_response, price_test_response, upcoming_price_response
from energy_schedule import schedule_history_response
from energy_weather import weather_response
from ide_projects import cached_build, projects, read_ide_artifacts
from modbus import REQUEST, inverter_address, inverter_response, read_request
from p1_meter import live_reading as live_p1
from quarter_archive import csv_data as quarter_archive_csv

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from Badger2350.Display.emulator_preview import preview_response as badger_preview_response
from Badger2350.Display.emulator_preview import home_preview_response as badger_home_preview_response
from Badger2350.Display.emulator_preview import home_live_response as badger_home_live_response
HOST = "127.0.0.1:8766"
BTC_URL = "https://api.coinbase.com/v2/prices/BTC-USD/spot"
SVT_RSS = "https://www.svt.se/nyheter/rss.xml"
BOARD_ENERGY_URL = f"http://{BOARD_IP}/api/solar-energy"
btc_lock = Lock()
btc_cache = (0.0, 0.0)
news_lock = Lock()
news_cache = (b"", 0.0)
deploy_lock = Lock()
build_lock = Lock()
archive_lock = Lock()
SKETCH_ROUTES = {
    "/webbtest.bin": "Webbtest",
    "/solaredgetest.bin": "SolarEdgeEmulatortest",
}
IDE_ROUTES = {
    "/solaredge-monitor-ide.bin": "SolarEdgeMonitor",
    "/solaredge-ide.bin": "SolarEdgeEmulatortest",
    "/helloworld-ide.bin": "HelloWorldWifi",
    "/webbtest-ide.bin": "Webbtest",
}
FILES = {
    "/badger2350/screen.png": ("../Badger2350/Firmware/esp32_display/screen.png", "image/png"),
    "/badger2350/network-preview.png": ("../Badger2350/Display/network-preview.png", "image/png"),
    "/": ("index.html", "text/html; charset=utf-8"),
    "/energi": ("energy/index.html", "text/html; charset=utf-8"),
    "/energi/view.mjs": ("energy/view.mjs", "text/javascript; charset=utf-8"),
    "/energi/model.mjs": ("energy/model.mjs", "text/javascript; charset=utf-8"),
    "/energi/projection.mjs": ("energy/projection.mjs", "text/javascript; charset=utf-8"),
    "/energi/weather.mjs": ("energy/weather.mjs", "text/javascript; charset=utf-8"),
    "/energi/style.css": ("energy/style.css", "text/css; charset=utf-8"),
    "/prognoser": ("energy/schedule.html", "text/html; charset=utf-8"),
    "/prognoser/schedule.css": ("energy/schedule.css", "text/css; charset=utf-8"),
    "/energi/schedule.mjs": ("energy/schedule.mjs", "text/javascript; charset=utf-8"),
    "/energi/schedule-model.mjs": ("energy/schedule-model.mjs", "text/javascript; charset=utf-8"),
    "/prov.bin": ("prov.bin", "application/octet-stream"),
    "/motor/worker.js": ("motor/worker.js", "text/javascript"),
    "/motor/pkg/esp_emu.js": ("motor/pkg/esp_emu.js", "text/javascript"),
    "/motor/pkg/esp_emu_bg.wasm": ("motor/pkg/esp_emu_bg.wasm", "application/wasm"),
}

def wifi_config():
    values = {}
    for line in (HERE.parent / ".env").read_text(encoding="utf-8-sig").splitlines():
        key, sep, raw = line.partition("=")
        key = key.strip()
        if not sep or key not in ("WifiNamn", "WifiLosenord"):
            continue
        value = raw.strip()
        if value.startswith(('"', "'")):
            quote = value[0]
            match = re.fullmatch(re.escape(quote) + r"(.*)" + re.escape(quote) + r"\s*;?\s*(?:#.*)?", value)
            if not match:
                raise ValueError
            value = match[1]
        else:
            value = re.split(r"\s+#", value, maxsplit=1)[0].strip()
        values[key] = value
    if not values.get("WifiNamn") or "WifiLosenord" not in values:
        raise ValueError
    return {"ssid": values["WifiNamn"], "password": values["WifiLosenord"]}


def live_bitcoin():
    global btc_cache
    with btc_lock:
        price, fetched = btc_cache
        if price and monotonic() - fetched < 300:
            return price
        with urlopen(BTC_URL, timeout=3.0) as response:
            quote = json.loads(response.read(1024))["data"]
        price = float(quote["amount"])
        if quote["currency"] != "USD" or not math.isfinite(price) or price <= 0:
            raise ValueError("Ogiltig BTC-kurs.")
        btc_cache = (price, monotonic())
        return price


def news_feed():
    global news_cache
    rss = ElementTree.Element("rss", version="2.0")
    channel = ElementTree.SubElement(rss, "channel")
    with news_lock:
        cached, fetched = news_cache
        if cached and monotonic() - fetched < 600:
            return cached
        request = Request(SVT_RSS, headers={"User-Agent": "SolarEdgeMonitor RSS/1.0"})
        with urlopen(request, timeout=4.0) as response:
            xml = response.read(256 * 1024 + 1)
        if len(xml) > 256 * 1024:
            raise ValueError("Nyhetsflödet är större än väntat.")
        links = set()
        for entry in ElementTree.fromstring(xml).findall("./channel/item"):
            title = " ".join((entry.findtext("title") or "").split())
            link = (entry.findtext("link") or "").strip()
            if link.startswith("http://www.svt.se/"):
                link = "https://" + link[7:]
            if (not title or len(title.encode()) > 500 or len(link.encode()) > 700
                    or not link.startswith("https://www.svt.se/nyheter/") or link in links):
                continue
            links.add(link)
            item = ElementTree.SubElement(channel, "item")
            ElementTree.SubElement(item, "title").text = title
            ElementTree.SubElement(item, "link").text = link
            if len(links) == 10:
                break
        if not links:
            raise ValueError("SVT:s flöde innehöll inga läsbara rubriker.")
        data = ElementTree.tostring(rss, encoding="utf-8")
        news_cache = (data, monotonic())
        return data


def bitcoin_error(error):
    if isinstance(error, HTTPError):
        return f"Coinbase svarade med HTTP {error.code}."
    reason = error.reason if isinstance(error, URLError) else error
    if isinstance(reason, socket.gaierror):
        return "Datorn kunde inte slå upp api.coinbase.com (DNS)."
    if isinstance(reason, ssl.SSLError):
        return "Datorn kunde inte verifiera HTTPS-anslutningen till Coinbase."
    if isinstance(reason, TimeoutError):
        return "Coinbase svarade inte inom tidsgränsen."
    if isinstance(error, (ValueError, KeyError, TypeError)):
        return "Coinbase gav ett oväntat svar på kursfrågan."
    return "Datorn kunde inte ansluta till Coinbase."


def board_energy(period):
    with urlopen(f"{BOARD_ENERGY_URL}/{period}", timeout=2.0) as response:
        data = response.read(320)
    count = 1 if period == "today" else 9
    pattern = rb"[1-9][0-9]{0,7}(?:,(?:-1|[0-9]{1,9}),[01]){" + str(count).encode() + rb"}"
    if not re.fullmatch(pattern, data):
        raise ValueError("Kortet gav ett ogiltigt svar för solenergi.")
    return data


def board_energy_error(error):
    if isinstance(error, HTTPError):
        if error.code == 404:
            return "Kortets firmware saknar solhistorik. Ladda upp aktuellt SolarEdgeMonitor-bygge."
        if error.code == 503:
            return "Kortet har ännu inga tidsstämplade energivärden för idag."
        return f"Kortet svarade med HTTP {error.code} för solenergi."
    if isinstance(error, ValueError):
        return str(error)
    return f"Emulatorn kunde inte hämta solenergin från kortet på {BOARD_IP}."


@lru_cache(maxsize=1)
def board_energy_history(day):
    data = board_energy("history")
    if int(data.split(b",", 1)[0]) != day:
        raise ValueError("Kortets solhistorik är inte från dagens datum.")
    return data


def solar_energy(period):
    day = date.today().toordinal()
    return board_energy("today") if period == "today" else board_energy_history(day)


def board_build():
    base = f"http://{BOARD_IP}"
    try:
        with urlopen(f"{base}/api/build", timeout=2.0) as response:
            data = json.loads(response.read(1024))
        version, stamp, fingerprint = (data.get(key) for key in ("version", "installed", "imageSha256"))
        if not all(isinstance(value, str) for value in (version, stamp, fingerprint)):
            raise ValueError("Kortet gav ogiltig versionsinformation.")
        return {"version": version, "installed": stamp,
                "digest": fingerprint if re.fullmatch(r"[a-f0-9]{64}", fingerprint) else None}
    except HTTPError as error:
        if error.code != 404:
            raise
    # Earlier firmware shows its installation time in the web page.
    with urlopen(base + "/", timeout=2.0) as response:
        page = response.read(64 * 1024).decode("utf-8", errors="replace")
    release = re.search(r'<span id="release"[^>]*>([^<]*)</span>', page)
    if release:
        text = unescape(release[1])
        return {"version": text.removeprefix("Byggd ") if text.startswith("Byggd ") else "",
                "installed": text.removeprefix("Installerad ") if text.startswith("Installerad ") else "",
                "digest": None}
    return {"version": "", "installed": "", "digest": None}


def ide_blobs(sketch):
    cache = DATA.parent / "arduino" / "sketches"
    base = f"{sketch.name}.ino"
    project_source = sketch.resolve()
    hello_world_original = Path.home() / "OneDrive/Dokument/Arduino/HelloWorldWifi"
    latest = cached_build(sketch)
    original_build = None
    for app in cache.glob(f"*/{base}.bin"):
        try:
            build_dir = app.parent
            options = json.loads((build_dir / "build.options.json").read_text(encoding="utf-8"))
            source = Path(options["sketchLocation"]).resolve()
            if source != project_source:
                if sketch.name != "HelloWorldWifi" or source != hello_world_original.resolve():
                    continue
                if (source / base).read_text(encoding="utf-8-sig") != (sketch / base).read_text(encoding="utf-8-sig"):
                    continue
            if options["fqbn"].split(":", 3)[:3] != ["arduino", "esp32", "nano_nora"]:
                continue
            stamp = app.stat().st_mtime_ns
            if stamp < max(p.stat().st_mtime_ns for p in inputs(source)):
                continue
            blobs = read_ide_artifacts(build_dir, sketch.name)
            if source == project_source:
                if latest is None or stamp > latest[0]:
                    latest = stamp, blobs
            else:
                original_build = blobs
        except (OSError, ValueError, KeyError):
            continue
    if latest is not None:
        return latest[1]
    if original_build is not None:
        return original_build
    raise ValueError(f"Inget aktuellt bygge för {sketch.name}. Klicka på Bygg i emulatorn. "
                     "Du kan också köra Verifiera i Arduino IDE med Arduino Nano ESP32 valt.")


def ide_flash(sketch):
    return flash_image(ide_blobs(sketch))


def project_blobs(sketch):
    blobs = ide_blobs(sketch)
    if sketch.name == "SolarEdgeMonitor":
        program = blobs["app.bin"]
        if PROFILE_PROMPT not in program or b"solaredge-monitor" not in program:
            raise ValueError("Bygget är för gammalt för emulatorn. Klicka på Bygg, "
                             "eller verifiera senaste SolarEdgeMonitor.ino i Arduino IDE.")
    return blobs


class Handler(BaseHTTPRequestHandler):
    def do_POST(self):
        if self.headers.get("Host") != HOST or self.headers.get("Origin") != "http://" + HOST:
            self.send_error(403)
            return
        if self.path == "/deploy/ide":
            self.upload_ide()
            return
        if self.path == "/build/ide":
            self.build_ide()
            return
        if self.path == "/api/quarter-archive/sync":
            if self.headers.get("X-Quarter-Archive") != "sync":
                self.send_error(403)
                return
            if not archive_lock.acquire(blocking=False):
                self.send_data(409, "text/plain; charset=utf-8", "En arkivöverföring pågår redan.".encode())
                return
            try:
                self.run_action("quarter_archive.py", BOARD_IP, "Kunde inte starta arkivöverföringen.")
            finally:
                archive_lock.release()
            return
        if self.path.startswith("/api/energy/prices/import?"):
            length = self.headers.get("Content-Length", "")
            if not re.fullmatch(r"[0-9]{1,6}", length) or not 1 <= int(length) <= 256 * 1024:
                self.send_error(400)
                return
            self.connection.settimeout(5)
            try:
                body = self.rfile.read(int(length))
            except OSError:
                self.send_error(400)
                return
            status, data = import_price_response(self.path, body)
            self.send_data(status, "application/json", data)
            return
        if self.headers.get("X-Emulator-Modbus") != "read":
            self.send_error(403)
            return
        if self.path != "/modbus/live":
            self.send_error(404)
            return
        if self.headers.get("Content-Length") != str(REQUEST.size):
            self.send_error(400)
            return
        self.connection.settimeout(3)
        try:
            data = self.rfile.read(REQUEST.size)
            request = read_request(data)
        except (OSError, ValueError):
            self.send_error(400)
            return
        status = 200
        mime = "application/octet-stream"
        try:
            address = inverter_address(SKETCHES / "SolarEdgeMonitor/SolarEdgeMonitor.ino")
            response = inverter_response(address, data, request)
        except (OSError, ValueError, KeyError, TypeError) as exc:
            status = 502
            mime = "text/plain; charset=utf-8"
            message = str(exc) if isinstance(exc, ValueError) else "Kunde inte läsa Modbus-data från växelriktaren."
            response = message.encode()
        self.send_data(status, mime, response)

    def upload_ide(self):
        mime = "text/plain; charset=utf-8"
        if self.headers.get("X-Emulator-Deploy") != "wifi":
            self.send_error(403)
            return
        if self.headers.get("Content-Length") != "64":
            self.send_data(400, mime, "Bygg-ID:t är ogiltigt.".encode())
            return
        self.connection.settimeout(3)
        try:
            build_id = self.rfile.read(64).decode("ascii")
            if re.fullmatch(r"[0-9a-f]{64}", build_id) is None:
                raise ValueError("Bygg-ID:t är ogiltigt.")
            selected = image_digest(find_snapshot(build_id).read_bytes())
        except (OSError, ValueError) as error:
            self.send_data(400, mime, str(error).encode())
            return
        if not deploy_lock.acquire(blocking=False):
            self.send_data(409, mime, "En Wi-Fi-uppladdning pågår redan.".encode())
            return
        try:
            try:
                current = board_build()["digest"]
            except (OSError, ValueError, AttributeError):
                current = None
            if selected and selected == current:
                self.send_data(409, mime, "Samma bygge körs redan på kortet.".encode())
                return
            self.run_action("deploy_ide.py", build_id, "Kunde inte starta Wi-Fi-uppladdaren.")
        finally:
            deploy_lock.release()

    def build_ide(self):
        mime = "text/plain; charset=utf-8"
        if self.headers.get("X-Emulator-Build") != "arduino":
            self.send_error(403)
            return
        length = self.headers.get("Content-Length", "")
        if re.fullmatch(r"[0-9]{1,2}", length) is None or not 1 <= int(length) <= 63:
            self.send_data(400, mime, "Projektnamnet är ogiltigt.".encode())
            return
        self.connection.settimeout(3)
        try:
            name = self.rfile.read(int(length)).decode("ascii")
            if name not in projects():
                raise ValueError
        except (OSError, ValueError):
            self.send_data(400, mime, "Projektet hittades inte i mappen Skisser.".encode())
            return
        if not build_lock.acquire(blocking=False):
            self.send_data(409, mime, "Ett bygge pågår redan.".encode())
            return
        try:
            self.run_action("ide_projects.py", name, "Kunde inte starta Arduino-bygget.")
        finally:
            build_lock.release()

    def run_action(self, script, argument, start_error):
        try:
            child = subprocess.Popen(
                [sys.executable, "-X", "utf8", "-u", "-B", str(HERE / script), argument],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                errors="replace", creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            )
        except OSError:
            self.send_data(500, "text/plain; charset=utf-8", start_error.encode())
            return
        connected = True

        def send_event(event):
            nonlocal connected
            if connected:
                try:
                    self.wfile.write((json.dumps(event, ensure_ascii=False) + "\n").encode())
                    self.wfile.flush()
                except OSError:
                    connected = False

        with child:
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/x-ndjson; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()
            except OSError:
                connected = False
            for text in child.stdout:
                if text.strip():
                    send_event({"line": text.strip()})
            send_event({"exit": child.wait()})

    def do_GET(self):
        if self.headers.get("Host") != HOST:
            self.send_error(403)
            return
        if self.path == "/badger2350/home":
            self.send_data(200, "application/json; charset=utf-8", badger_home_live_response(BOARD_IP))
            return
        if self.path == "/badger2350/home-demo":
            self.send_data(200, "application/json; charset=utf-8", badger_home_preview_response())
            return
        if self.path == "/badger2350/live":
            self.send_data(200, "application/json; charset=utf-8", badger_preview_response(BOARD_IP))
            return
        if self.path.partition("?")[0] == "/api/quarter-archive/csv":
            query = parse_qs(urlsplit(self.path).query)
            try:
                first, last = (date.fromisoformat(query[key][0]) if key in query else None for key in ("from", "to"))
                data = quarter_archive_csv(first, last)
            except (ValueError, OverflowError) as error:
                self.send_data(400, "text/plain; charset=utf-8", str(error).encode())
                return
            except (OSError, sqlite3.Error):
                self.send_data(500, "text/plain; charset=utf-8", "Kvartsarkivet på datorn gick inte att läsa.".encode())
                return
            self.send_data(200, "text/csv; charset=utf-8", data, filename="kvartsarkiv.csv")
            return
        status = 200
        build_id = None
        running_image = None
        if self.path.partition("?")[0] in (
            "/api/energy/weather/history", "/api/energy/weather/forecast",
        ):
            if self.headers.get("X-Emulator-Config") != "energy":
                self.send_error(403)
                return
            status, data = weather_response(self.path)
            mime = "application/json"
        elif self.path == "/api/energy/schedule-history":
            if self.headers.get("X-Emulator-Config") != "energy":
                self.send_error(403)
                return
            status, data = schedule_history_response()
            mime = "application/json"
        elif self.path == "/api/energy/meter":
            if self.headers.get("X-Emulator-Config") != "energy":
                self.send_error(403)
                return
            status, data = grid_meter_response()
            mime = "application/json"
        elif self.path in ("/api/energy/prices/upcoming", "/api/energy/prices/upcoming/test"):
            if self.headers.get("X-Emulator-Config") != "energy":
                self.send_error(403)
                return
            status, data = upcoming_price_response(test=self.path.endswith("/test"))
            mime = "application/json"
        elif self.path == "/api/energy/prices/test":
            if self.headers.get("X-Emulator-Config") != "energy":
                self.send_error(403)
                return
            status, data = price_test_response()
            mime = "application/json"
        elif self.path.startswith("/api/energy/prices?"):
            status, data = price_response(self.path)
            mime = "application/json"
        elif self.path == "/projects":
            data = json.dumps([
                {"name": name, "route": f"/ide/{name}.bin", "solar": name == "SolarEdgeMonitor",
                 "testWifi": name in ("SolarEdgeMonitor", "Webbtest")}
                for name in projects()
            ]).encode()
            mime = "application/json"
        elif self.path.startswith("/build/status/"):
            sketch = projects().get(unquote(self.path.removeprefix("/build/status/")))
            if sketch is None:
                self.send_error(404)
                return
            try:
                project_blobs(sketch)
                current = True
            except (OSError, ValueError):
                current = False
            data = json.dumps({"current": current}).encode()
            mime = "application/json"
        elif self.path == "/board/version":
            mime = "application/json"
            try:
                data = json.dumps(board_build()).encode()
            except (OSError, ValueError, AttributeError):
                status = 502
                data = json.dumps({"error": "Kortet svarade inte med versionsinformation."}).encode()
        elif self.path == "/board/p1-power":
            if self.headers.get("X-Emulator-Config") != "p1":
                self.send_error(403)
                return
            mime = "application/json"
            try:
                with urlopen(f"http://{BOARD_IP}/api/p1-power", timeout=4.0) as response:
                    data = response.read(16 * 1024 + 1)
                if len(data) > 16 * 1024:
                    raise ValueError("Kortets effektlogg är för stor.")
            except (OSError, ValueError, HTTPException) as error:
                status = 404 if isinstance(error, HTTPError) and error.code == 404 else 502
                data = json.dumps({"error": "Kunde inte läsa effektloggen från kortet."}).encode()
        elif self.path in ("/solar/today/live", "/solar/history/live"):
            if self.headers.get("X-Emulator-Config") != "solar-energy":
                self.send_error(403)
                return
            _, _, period, _ = self.path.split("/")
            mime = "text/plain; charset=utf-8"
            try:
                data = solar_energy(period)
            except (OSError, ValueError) as exc:
                status = 502
                data = board_energy_error(exc).encode()
        elif self.path in ("/battery/live", "/grid-energy/live"):
            if self.headers.get("X-Emulator-Config") != "dashboard-energy":
                self.send_error(403)
                return
            _, endpoint, _ = self.path.split("/")
            mime = "application/json"
            data = dashboard_energy(BOARD_IP, endpoint, self.headers.get("X-Grid-Coverage") == "2")
        elif self.path == "/p1/live":
            if self.headers.get("X-Emulator-Config") != "p1":
                self.send_error(403)
                return
            mime = "application/json"
            try:
                reading = live_p1()
                reading["unix_time"] = int(time())
                data = json.dumps(reading, separators=(",", ":")).encode()
            except (OSError, HTTPException, ValueError, OverflowError):
                status = 502
                mime = "text/plain; charset=utf-8"
                data = "Kunde inte läsa mätdata från 192.168.1.249.".encode()
        elif self.path == "/news/live":
            if self.headers.get("X-Emulator-Config") != "news":
                self.send_error(403)
                return
            mime = "application/rss+xml; charset=utf-8"
            try:
                data = news_feed()
            except (OSError, ValueError, ElementTree.ParseError):
                status = 502
                mime = "text/plain; charset=utf-8"
                data = "SVT:s nyhetsflöde är tillfälligt otillgängligt.".encode()
        elif self.path in ("/bitcoin/live", "/bitcoin/trend/live", "/bitcoin/history/live"):
            if self.headers.get("X-Emulator-Config") != "bitcoin":
                self.send_error(403)
                return
            mime = "text/plain; charset=utf-8"
            try:
                parts = self.path.split("/")
                if len(parts) == 4:
                    data = market_data(parts[2])
                else:
                    data = f"{live_bitcoin():.2f}".encode("ascii")
            except (OSError, ValueError, KeyError, TypeError) as exc:
                status = 502
                data = bitcoin_error(exc).encode()
        elif self.path == "/wifi":
            if self.headers.get("X-Emulator-Config") != "wifi":
                self.send_error(403)
                return
            try:
                data = json.dumps(wifi_config()).encode()
                mime = "application/json"
            except (OSError, ValueError):
                status = 422
                data = "Kontrollera WifiNamn och WifiLosenord i projektets .env-fil.".encode()
                mime = "text/plain; charset=utf-8"
        elif self.path in IDE_ROUTES or (self.path.startswith("/ide/") and self.path.endswith(".bin")):
            try:
                if self.path in IDE_ROUTES:
                    sketch = SKETCHES / IDE_ROUTES[self.path]
                else:
                    sketch = projects().get(unquote(self.path[5:-4]))
                    if sketch is None:
                        self.send_error(404)
                        return
                blobs = project_blobs(sketch)
                data = flash_image(blobs)
                if sketch.name == "SolarEdgeMonitor":
                    program = blobs["app.bin"]
                    build_id = store_snapshot(program)
                    running_image = image_digest(program)
                mime = "application/octet-stream"
            except (OSError, ValueError) as exc:
                status = 503
                data = str(exc).encode()
                mime = "text/plain; charset=utf-8"
        elif self.path in SKETCH_ROUTES:
            name = SKETCH_ROUTES[self.path]
            mime = "application/octet-stream"
            try:
                data = flash_image(verified(SKETCHES / name))
            except (OSError, ValueError):
                status = 503
                data = f"Firmwarepaketet för {name} saknas eller behöver byggas om.".encode()
                mime = "text/plain; charset=utf-8"
        elif self.path in FILES:
            name, mime = FILES[self.path]
            data = (HERE / name).read_bytes()
        else:
            self.send_error(404)
            return
        self.send_data(status, mime, data, build_id=build_id, running_image=running_image)

    def send_data(self, status, mime, data, *, build_id=None, running_image=None, filename=None):
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        if filename:
            self.send_header("Content-Disposition", f'attachment; filename="{filename}"')
        if build_id:
            self.send_header("X-Firmware-SHA256", build_id)
        if running_image:
            self.send_header("X-App-SHA256", running_image)
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass

if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 8766), Handler) as server:
        print("http://" + HOST, flush=True)
        if not os.environ.get("ESP32_NO_BROWSER"):
            webbrowser.open("http://" + HOST)
        server.serve_forever()

