"""Read-only ESP32 data and shared raster commands for the Badger preview."""
import json
from http.client import HTTPException
from pathlib import Path
from runpy import run_path
from threading import Lock
from time import monotonic, time
from urllib.request import urlopen

MODEL = Path(__file__).resolve().parents[1] / 'Firmware' / 'esp32_display' / 'display_model.py'
model = run_path(str(MODEL))
battery_values = model['battery_values']
layout = model['layout']


class Preview:
    def __init__(self, clock=monotonic, wall_clock=time, opener=urlopen):
        self.clock = clock
        self.wall_clock = wall_clock
        self.opener = opener
        self.lock = Lock()
        self.last_attempt = None
        self.last_success = None
        self.readings = None
        self.cached_result = None

    def fetch(self, board_ip):
        with self.lock:
            now = self.clock()
            # Keep multiple open emulator tabs from repeating identical reads.
            if self.cached_result is not None and now - self.last_attempt < 3:
                return self.cached_result
            self.last_attempt = now
            try:
                with self.opener(f'http://{board_ip}/api/battery', timeout=5) as response:
                    body = response.read(131073)
                if len(body) > 131072:
                    raise ValueError('Battery response exceeds limit')
                values = battery_values(json.loads(body))
                self.readings = values
                self.last_success = self.wall_clock()
                state = 'ok'
            except (OSError, ValueError, HTTPException, TypeError):
                state = 'stale' if self.readings is not None else 'data_error'
            rects = layout(state, self.readings)
            result = {
                'status': state,
                'width': 264,
                'height': 176,
                'readings': self.readings,
                'last_success': self.last_success,
                'rects': rects,
            }
            self.cached_result = json.dumps(result, separators=(',', ':'), allow_nan=False).encode('utf-8')
            return self.cached_result


preview = Preview()


def preview_response(board_ip):
    return preview.fetch(board_ip)


def home_preview_response():
    """Fixed demonstration; deliberately never contacts ESP32."""
    return json.dumps({
        'status': 'simulated', 'width': 264, 'height': 176,
        'readings': model['HOME_SAMPLE'], 'last_success': None,
        'rects': model['home_layout'](),
    }, separators=(',', ':'), allow_nan=False).encode('utf-8')


class HomePreview(Preview):
    """The same /api/badger response used by the physical device."""
    def fetch(self, board_ip):
        with self.lock:
            now = self.clock()
            if self.cached_result is not None and now - self.last_attempt < 3:
                return self.cached_result
            self.last_attempt = now
            try:
                def fetch_json(path):
                    limit = 8192 if path=='/api/badger' else 32768
                    try:
                        with self.opener(f'http://{board_ip}{path}', timeout=5) as response:
                            body = response.read(limit+1)
                    except HTTPException as error:
                        raise OSError(str(error)) from error
                    if len(body)>limit: raise ValueError('Response too large')
                    return json.loads(body)
                values = model['read_home'](fetch_json)
                self.readings = values
                self.last_success = self.wall_clock()
                state = 'ok'
            except (OSError, ValueError, HTTPException, TypeError):
                state = 'stale' if self.readings is not None else 'data_error'
            rects = model['home_layout'](self.readings if self.readings is not None else model['EMPTY_HOME'], state)
            self.cached_result = json.dumps({'status': state, 'width': 264, 'height': 176,
                'readings': self.readings, 'last_success': self.last_success, 'rects': rects},
                separators=(',', ':'), allow_nan=False).encode('utf-8')
            return self.cached_result


home_preview = HomePreview()

def home_live_response(board_ip):
    return home_preview.fetch(board_ip)
