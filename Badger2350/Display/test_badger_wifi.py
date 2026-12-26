"""Exercise the physical app's WiFi lifecycle without a badge or network."""
import ast
import sys
import types
import unittest
from pathlib import Path
from unittest.mock import patch

APP = Path(__file__).resolve().parents[1]/"Firmware"/"esp32_display"/"__init__.py"

class WLAN:
    def __init__(self, fail_off=0):
        self.enabled=False
        self.fail_off=fail_off
        self.disconnects=0
    def active(self, value=None):
        if value is None: return self.enabled
        if value is False and self.fail_off:
            self.fail_off-=1
            raise OSError("temporary failure")
        self.enabled=value
    def isconnected(self): return self.enabled
    def disconnect(self): self.disconnects+=1

class WifiTest(unittest.TestCase):
    def setup_app(self, wlan, fetch_error=False):
        events=[]
        def read_home(_):
            self.assertTrue(wlan.active())
            if fetch_error: raise OSError("API unavailable")
            return {"battery_soc":74}
        def paint(layout): events.append(("paint",layout,wlan.active()))
        def arm(): events.append(("alarm",wlan.active()))
        g={"time":types.SimpleNamespace(ticks_ms=lambda:0,ticks_diff=lambda a,b:a-b,sleep_ms=lambda _:None),
           "network":types.SimpleNamespace(WLAN=lambda _:wlan,STA_IF=0),"readings":None,"wifi_pending":None,
           "state":{},"EMPTY_HOME":{},"read_home":read_home,"fetch_json":None,"home_layout":lambda data,status:status,
           "paint":paint,"arm_alarm":arm,"State":types.SimpleNamespace(modify=lambda *_:None),
           "rtc":types.SimpleNamespace(clear_alarm=lambda:None),"print":lambda *_:None}
        tree=ast.parse(APP.read_text(encoding="utf-8"))
        functions=[n for n in tree.body if isinstance(n,ast.FunctionDef) and n.name in ("shutdown_wifi","refresh","on_exit")]
        exec(compile(ast.Module(body=functions,type_ignores=[]),str(APP),"exec"),g)
        return g,events
    def run_refresh(self,g):
        fake=types.SimpleNamespace(WIFI_SSID="test",WIFI_PASSWORD="test")
        with patch.dict(sys.modules,{"wifi_local":fake}): g["refresh"]()
    def test_disconnect_before_render_and_alarm(self):
        wlan=WLAN(); g,events=self.setup_app(wlan)
        self.run_refresh(g)
        self.assertFalse(wlan.active())
        self.assertIsNone(g["wifi_pending"])
        self.assertEqual(events[-2:],[ ("paint","ok",False),("alarm",False)])
    def test_failed_fetch_also_disconnects(self):
        wlan=WLAN(); g,events=self.setup_app(wlan,True)
        self.run_refresh(g)
        self.assertEqual(events[-2:],[ ("paint","data_error",False),("alarm",False)])
    def test_retries_shutdown_and_confirms(self):
        wlan=WLAN(fail_off=2); g,events=self.setup_app(wlan)
        self.run_refresh(g)
        self.assertEqual(wlan.disconnects,3)
        self.assertFalse(wlan.active())
        self.assertEqual(events[-1],("alarm",False))
    def test_unconfirmed_shutdown_no_alarm_and_preserves_data(self):
        wlan=WLAN(fail_off=3); g,events=self.setup_app(wlan)
        self.run_refresh(g)
        self.assertIs(g["wifi_pending"],wlan)
        self.assertEqual(g["readings"],{"battery_soc":74})
        self.assertEqual(events[-1],("paint","wifi_shutdown_error",True))
        g["on_exit"]()
        self.assertFalse(wlan.active())

if __name__=="__main__": unittest.main()
