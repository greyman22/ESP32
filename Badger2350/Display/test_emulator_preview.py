"""Tests for the read-only, cached Badger display endpoint."""
import io
from datetime import datetime, timezone
import json
import unittest
from pathlib import Path
import sys

sys.path.insert(0,str(Path(__file__).resolve().parent))
from emulator_preview import Preview, HomePreview, layout, model, home_preview_response


class PreviewTest(unittest.TestCase):
    def setUp(self):
        self.now=0
        self.calls=0
        self.reply={'battery_soc':74.4,'watts':-1200,'simulated':False}
        self.fail=False
        def open_board(url, timeout):
            self.calls+=1
            self.assertEqual(url,'http://192.168.1.198/api/battery')
            self.assertEqual(timeout,5)
            if self.fail:
                raise OSError('offline')
            return io.BytesIO(json.dumps(self.reply).encode())
        self.preview=Preview(clock=lambda:self.now,wall_clock=lambda:123+self.now,opener=open_board)

    def get(self):
        return json.loads(self.preview.fetch('192.168.1.198'))

    def test_exact_display_and_cache(self):
        out=self.get()
        self.assertEqual(out['status'],'ok')
        self.assertEqual(out['readings'],[74.4,-1200])
        self.assertEqual(out['rects'],[list(r) for r in layout('ok',(74.4,-1200))])
        self.assertEqual(self.get(),out)
        self.assertEqual(self.calls,1)

    def test_stale_and_recovery(self):
        self.get(); self.fail=True; self.now=5
        stale=self.get()
        self.assertEqual(stale['status'],'stale')
        self.assertEqual(stale['last_success'],123)
        self.assertEqual(stale['readings'],[74.4,-1200])
        self.fail=False; self.now=10; self.reply['watts']=999
        current=self.get()
        self.assertEqual(current['status'],'ok')
        self.assertEqual(current['readings'],[74.4,999])

    def test_first_failure_has_no_fake_readings(self):
        self.fail=True
        out=self.get()
        self.assertEqual(out['status'],'data_error')
        self.assertIsNone(out['readings'])
        self.assertIsNone(out['last_success'])

    def test_simulation_rejected(self):
        self.reply['simulated']=True
        self.assertEqual(self.get()['status'],'data_error')


class HomePreviewTest(unittest.TestCase):
    def test_simulated_home_and_prices(self):
        data=json.loads(home_preview_response())
        self.assertEqual(data['status'],'simulated')
        v=data['readings']; prices=v['price_hourly']
        self.assertEqual(len(prices),24)
        self.assertEqual(v['house_w'],v['solar_w']+v['grid_w']-v['battery_w']-v['car_w'])
        self.assertEqual(v['house_day_wh'],v['solar_day_wh']+v['grid_in_day_wh']-v['grid_out_day_wh']-v['battery_in_day_wh']+v['battery_out_day_wh']-v['car_day_wh'])
        self.assertEqual(v['price_min'],min(prices))
        self.assertEqual(v['price_max'],max(prices))
        self.assertEqual(v['price_mean'],round(sum(prices)/len(prices)))
        self.assertEqual(data['rects'],[list(r) for r in model['home_layout']()])
        self.assertIn([3,3,76,13,170],data['rects'])  # solar inactive
        self.assertIn([185,3,76,13,0],data['rects'])  # grid active
        self.assertIn([3,89,76,13,0],data['rects'])  # battery active
        self.assertIn([185,89,76,13,170],data['rects'])  # car inactive
        self.assertIn([89,88,1,15,0],data['rects'])  # battery arrow points right
        self.assertIn([174,29,1,15,0],data['rects'])  # grid arrow points left
        self.assertIn([97,14,70,1,85],data['rects'])  # raised house
        self.assertIn([85,165,94,1,170],data['rects'])  # wider price axis
        for x,y,w,h,grey in data['rects']:
            self.assertTrue(0<=x<=x+w<=264 and 0<=y<=y+h<=176)
            self.assertIn(grey,(0,85,170,255))

    def test_current_hour_stockholm_and_dst(self):
        hour=model['stockholm_hour']
        def unix(month,day,h): return datetime(2026,month,day,h,tzinfo=timezone.utc).timestamp()
        for stamp,expected in [(unix(12,25,16),17),(unix(7,1,16),18),
                               (unix(3,29,0),1),(unix(3,29,1),3),
                               (unix(10,25,0),2),(unix(10,25,1),2),
                               (unix(12,25,23),0),(None,None)]:
            self.assertEqual(hour(stamp),expected)

    def test_current_bar_and_marker(self):
        data=dict(model['HOME_SAMPLE'],price_hourly=[100]*24,price_mean=100)
        rects=model['home_layout'](data)
        self.assertIn((151,124,3,41,0),rects)  # 17:00 bar in black
        self.assertIn((147,124,3,41,85),rects) # previous hour stays grey
        self.assertIn((152,167,3,2,0),rects)  # marker below the graph
        self.assertNotIn((152,167,3,2,0),model['home_layout'](data,'stale'))
        data['price_hourly']=[None]*24
        self.assertIn((152,167,3,2,0),model['home_layout'](data))

    def test_reverse_flow_and_negative_prices(self):
        v=dict(model['HOME_SAMPLE'],solar_w=4000,grid_w=-1000,battery_w=1000,car_w=1500,house_w=500,
               price_hourly=[-20,0,50]*8,price_mean=10,price_min=-20,price_max=50)
        rects=model['home_layout'](v)
        for x,y,w,h,grey in rects:
            self.assertTrue(0<=x<=x+w<=264 and 0<=y<=y+h<=176)
        self.assertIn((86,88,1,15,0),rects)  # battery charging: points left
        self.assertIn((177,29,1,15,0),rects)  # grid export: points right


class LiveHomeTest(unittest.TestCase):
    def test_api_projection_and_stale(self):
        now=[0]; failed=[False]
        payload=dict(model['HOME_SAMPLE'],schema=1,simulated=False,price_partial=False)
        def open_board(url, timeout):
            if failed[0]:
                self.assertIn(url,('http://192.168.1.198/api/badger','http://192.168.1.198/api/battery'))
                raise OSError('offline')
            self.assertEqual(url,'http://192.168.1.198/api/badger')
            return io.BytesIO(json.dumps(payload).encode())
        p=HomePreview(clock=lambda: now[0],wall_clock=lambda:123+now[0],opener=open_board)
        live=json.loads(p.fetch('192.168.1.198'))
        self.assertEqual(live['status'],'ok')
        self.assertEqual(live['readings']['house_w'],1850)
        self.assertEqual(live['readings']['solar_day_wh'],232)
        self.assertEqual(live['readings']['battery_in_day_wh'],1800)
        self.assertEqual(live['rects'],[list(r) for r in model['home_layout'](live['readings'])])
        failed[0]=True; now[0]=4
        stale=json.loads(p.fetch('192.168.1.198'))
        self.assertEqual(stale['status'],'stale')
        self.assertEqual(stale['readings'],live['readings'])
        self.assertNotEqual(stale['rects'],live['rects'])

    def test_partial_live_payload_keeps_valid_values(self):
        calls=[]
        def open_board(url,timeout):
            calls.append(url)
            payload={'schema':1,'simulated':False,'battery_soc':72,'solar_w':0,'grid_w':'bad',
                     'price_hourly':[23,None,'invalid',-4],'price_max':125,'day_partial':'bad',
                     'battery_out_day_wh':500,'car_day_wh':-10}
            return io.BytesIO(json.dumps(payload).encode())
        result=json.loads(HomePreview(opener=open_board).fetch('192.168.1.198'))
        self.assertEqual(result['status'],'ok')
        self.assertEqual(calls,['http://192.168.1.198/api/badger'])
        readings=result['readings']
        self.assertEqual(readings['battery_soc'],72)
        self.assertEqual(readings['solar_w'],0)
        self.assertIsNone(readings['grid_w'])
        self.assertEqual(readings['battery_out_day_wh'],500)
        self.assertIsNone(readings['car_day_wh'])
        self.assertEqual(readings['price_hourly'],[23,None,None,-4]+[None]*20)
        self.assertEqual(readings['price_max'],125)
        self.assertTrue(readings['price_partial'])

    def test_legacy_fallback_only_if_home_unavailable(self):
        calls=[]
        def open_board(url,timeout):
            calls.append(url)
            if url.endswith('/api/badger'): raise OSError('404')
            return io.BytesIO(json.dumps({'simulated':False,'battery_soc':82,'watts':-670}).encode())
        result=json.loads(HomePreview(opener=open_board).fetch('192.168.1.198'))
        self.assertEqual(result['status'],'ok')
        self.assertEqual(result['readings']['battery_soc'],82)
        self.assertEqual(result['readings']['battery_w'],-670)
        self.assertIsNone(result['readings']['house_w'])
        self.assertEqual(calls,['http://192.168.1.198/api/badger','http://192.168.1.198/api/battery'])

    def test_only_price_stat_is_data(self):
        v=model['home_values']({'schema':1,'simulated':False,'price_min':0})
        self.assertTrue(model['home_has_data'](v))
        self.assertEqual(v['price_min'],0)

    def test_older_api_and_partial_day(self):
        payload=dict(model['HOME_SAMPLE'],schema=1,simulated=False,price_partial=False)
        for field in model['DAY_FIELDS']: payload.pop(field)
        self.assertIsNone(model['home_values'](payload)['solar_day_wh'])
        payload['solar_day_wh']=232; payload['day_partial']=['solar_day_wh']
        result=model['home_values'](payload)
        self.assertEqual(result['day_partial'],['solar_day_wh'])
        self.assertNotEqual(model['home_layout'](result),model['home_layout'](dict(result,day_partial=[])))

    def test_null_prices_and_measurements(self):
        v=dict(model['EMPTY_HOME'],schema=1,simulated=False)
        self.assertIsNone(model['home_values'](v)['solar_w'])
        for x,y,w,h,grey in model['home_layout'](model['home_values'](v),'data_error'):
            self.assertTrue(0<=x<=x+w<=264 and 0<=y<=y+h<=176)
        v['simulated']=True
        with self.assertRaises(ValueError): model['home_values'](v)


if __name__=='__main__':
    unittest.main()
