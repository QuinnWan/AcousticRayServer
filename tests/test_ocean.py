import json
from pathlib import Path
import struct
import tempfile
import threading
import unittest
import urllib.error
import urllib.parse
import urllib.request
from http.server import ThreadingHTTPServer

import gsw
import netCDF4
import numpy as np
from ocean.service import FIELDS, OceanHandler, OceanStore, QueryError, period_for_date

ROOT = Path(__file__).resolve().parents[1]


class OceanTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls): cls.store = OceanStore(ROOT / 'data/woa23')

    def params(self, **changes):
        return dict(type='温度', date='annual', lng_min='120', lng_max='122',
                    lat_min='18', lat_max='20', lng_count='8', lat_count='8', **changes)

    def unpack(self, params):
        b, headers = self.store.query(params)
        head = struct.unpack('<11f', b[:44])
        nx, ny, nz, count = int(head[6]), int(head[7]), int(head[8]), int(head[10])
        self.assertEqual(len(b), 44 + count * 4 + nx * ny * nz * 2)
        mapping = np.frombuffer(b, '<f4', count=count, offset=44) / 40
        values = np.frombuffer(b, '<u2', offset=44 + count * 4).reshape(nz, ny, nx)
        return head, mapping, values, headers

    def test_four_fields_binary_contract(self):
        for label in FIELDS:
            params = self.params(); params['type'] = label
            head, mapping, values, headers = self.unpack(params)
            self.assertEqual(head[:4], (120, 122, 18, 20))
            self.assertEqual(head[9], 5500)
            self.assertGreater(head[4], head[5])
            self.assertTrue(np.all(np.diff(mapping) >= 0))
            self.assertTrue(np.all((mapping > 0) & (mapping < 1)))
            self.assertGreater(np.count_nonzero(values), 0)
            self.assertGreater(np.count_nonzero(values == 0), 0)
            self.assertEqual(headers['X-Ocean-Field'], FIELDS[label][0])

    def test_value_matches_nc_at_exact_grid_point(self):
        params = self.params()
        params.update(lng_min='120.5',lng_max='121.5',lat_min='18.5',lat_max='19.5',lng_count='2',lat_count='2')
        h, _, v, _ = self.unpack(params)
        coords, arrays = self.store.load(0)
        z, lat, lon = coords
        original = arrays['temperature'][0, np.where(lat == 18.5)[0][0], np.where(lon == 120.5)[0][0]]
        restored = h[5] + int(v[0,0,0]) / 65535 * (h[4] - h[5])
        self.assertAlmostEqual(original, restored, delta=(h[4] - h[5]) / 65535 + 1e-5)
        self.assertEqual(z[0], 0)
        self.assertEqual(z[20], 100)
        self.assertEqual(z[-1], 5500)

    def test_nonuniform_depth_mapping(self):
        h, mapping, _, _ = self.unpack(self.params())
        sampled = np.interp(100 / h[9], np.linspace(0,1,len(mapping)), mapping)
        self.assertAlmostEqual(sampled, (20 + 0.5) / h[8], delta=0.001)
        p = self.params(); p['max_depth'] = '200'
        h, mapping, _, _ = self.unpack(p)
        self.assertEqual(h[9], 200)
        self.assertEqual(h[8], 25)

    def test_teos10_reference(self):
        # Official GSW reference example for in-situ density.
        self.assertAlmostEqual(float(gsw.rho(34.7118, 28.8099, 10)), 1021.839935738108, places=8)
        coords, arrays = self.store.load(0)
        z, lat, lon = coords
        k,y,x=10,18,15
        p=gsw.p_from_z(-z[k],lat[y])
        sa=gsw.SA_from_SP(float(arrays['salinity'][k,y,x]),p,lon[x],lat[y])
        ct=gsw.CT_from_t(sa,float(arrays['temperature'][k,y,x]),p)
        self.assertAlmostEqual(float(arrays['density'][k,y,x]),float(gsw.rho(sa,ct,p)),delta=0.001)
        self.assertAlmostEqual(float(arrays['sound_speed'][k,y,x]),float(gsw.sound_speed(sa,ct,p)),delta=0.001)

    def test_dates_and_errors(self):
        self.assertEqual(period_for_date('20261026'), 10)
        self.assertEqual(period_for_date('202001'), 1)
        for value in ('20260230','202613','garbage','2026'):
            with self.assertRaises(QueryError): period_for_date(value)
        for update, status in [({'type':'invalid'},400),({'lng_min':'nan'},400),
                               ({'lng_count':'999999'},400),({'lng_min':'100'},422),
                               ({'lng_min':'123','lng_max':'122'},400)]:
            p=self.params();p.update(update)
            with self.assertRaises(QueryError) as ctx: self.store.query(p)
            self.assertEqual(ctx.exception.status,status)
        p=self.params();p.update(lng_min='110',lng_max='111',lat_min='30',lat_max='31')
        with self.assertRaises(QueryError) as ctx: self.store.query(p)
        self.assertEqual(ctx.exception.status,404)

    def test_monthly_climatology_and_missing_deeper_layers(self):
        params=self.params();params.update(date='20260131',max_depth='2000')
        h, mapping, values, headers=self.unpack(params)
        self.assertEqual(headers['X-Ocean-Period'],'01')
        self.assertEqual(h[9],2000)
        self.assertTrue(np.all(values[-1] == 0))
        self.assertGreater(np.count_nonzero(values[0]),0)
        coords,_=self.store.load(1)
        self.assertEqual(coords[0][-1],1500)
        annual=self.unpack(self.params())[2][0]
        self.assertFalse(np.array_equal(annual,values[0]))

    def test_environment_list_frontend_contract(self):
        result = self.store.environment_list()
        self.assertEqual(result['code'], 200)
        self.assertEqual([item['label'] for item in result['data']], list(FIELDS))
        for item in result['data']:
            self.assertEqual(item['dim'], 1)
            self.assertEqual([child['label'] for child in item['children']],
                             [f'{month}月' for month in range(1, 13)] + ['annual'])
            for child in item['children']:
                period = period_for_date(child['label'])
                self.assertEqual(period, period_for_date(child['value']))
                params = self.params()
                params.update(type=item['label'], date=child['label'], lng_count='2', lat_count='2')
                _, _, values, headers = self.unpack(params)
                self.assertGreater(np.count_nonzero(values), 0)
                self.assertEqual(headers['X-Ocean-Period'], 'annual' if period == 0 else f'{period:02d}')
        for invalid in ('0月', '13月', '-1月', '一月'):
            with self.assertRaises(QueryError): period_for_date(invalid)

    def test_environment_list_only_installed_periods(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'china_seas_02.nc').symlink_to(ROOT / 'data/woa23/china_seas_02.nc')
            store = OceanStore(path)
            for item in store.environment_list()['data']:
                self.assertEqual([c['label'] for c in item['children']], ['2月'])
            empty = OceanStore(path / 'missing')
            with self.assertRaises(QueryError) as ctx: empty.environment_list()
            self.assertEqual(ctx.exception.status, 503)

    def test_http(self):
        class Handler(OceanHandler):
            store = self.store
            def log_message(self, *args): pass
        server=ThreadingHTTPServer(('127.0.0.1',0),Handler)
        thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
        local=urllib.request.build_opener(urllib.request.ProxyHandler({}))
        base=f'http://127.0.0.1:{server.server_port}'
        try:
            with local.open(base+'/environ/queryArea_v2?'+urllib.parse.urlencode(self.params())) as r:
                self.assertEqual(r.status,200)
                self.assertEqual(r.headers['Content-Type'],'application/octet-stream')
                self.assertEqual(r.headers['Access-Control-Allow-Origin'],'*')
                self.assertTrue(r.read())
            with local.open(base+'/environ/ocean/catalog') as r:
                self.assertEqual(len(json.load(r)['data']['types']),4)
            with local.open(base+'/environ/list?unused=1') as r:
                self.assertEqual(r.status, 200)
                self.assertIn('application/json', r.headers['Content-Type'])
                self.assertEqual(r.headers['Access-Control-Allow-Origin'], '*')
                self.assertEqual(json.load(r), self.store.environment_list())
            with self.assertRaises(urllib.error.HTTPError) as ctx:
                local.open(base+'/environ/queryArea_v2?type=bad')
            self.assertEqual(ctx.exception.code,400)
        finally:
            server.shutdown();server.server_close();thread.join()


if __name__ == '__main__': unittest.main()
