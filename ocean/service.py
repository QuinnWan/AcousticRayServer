#!/usr/bin/env python3
"""WOA23 NetCDF reader and OdRenderer binary HTTP API. No generated/mock observations."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re
import struct
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

import netCDF4
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
FIELDS = {'温度': ('temperature', '℃'), '盐度': ('salinity', 'PSU'),
          '密度': ('density', 'kg/m³'), '声速': ('sound_speed', 'm/s')}


class QueryError(Exception):
    def __init__(self, status, message):
        self.status, self.message = status, message
        super().__init__(message)


def period_for_date(value):
    if value in ('', 'annual', '1991-2020'):
        return 0
    try:
        if re.fullmatch(r'(?:[1-9]|1[0-2])月', value):
            return int(value[:-1])
        if re.fullmatch(r'\d{2}', value) and 1 <= int(value) <= 12:
            return int(value)
        if re.fullmatch(r'\d{6}', value):
            return datetime.strptime(value, '%Y%m').month
        if re.fullmatch(r'\d{8}', value):
            return datetime.strptime(value, '%Y%m%d').month
    except ValueError:
        pass
    raise QueryError(400, 'date must be annual, 1991-2020, MM, YYYYMM, YYYYMMDD or 1月–12月; dates select climatological month, not real-time observations')


def number(params, key, default=None):
    raw = params.get(key, default)
    try:
        result = float(raw)
        if not np.isfinite(result): raise ValueError()
        return result
    except (ValueError, TypeError):
        raise QueryError(400, f'{key} must be a finite number') from None


def count(params, key, default):
    v = number(params, key, default)
    if not v.is_integer() or not 2 <= v <= 256:
        raise QueryError(400, f'{key} must be an integer in [2,256]')
    return int(v)


class OceanStore:
    def __init__(self, directory):
        self.directory = Path(directory)
        self._lock = threading.Lock()
        self._datasets = {}

    def load(self, period):
        # netCDF/HDF5 access is serialized. Cached numpy arrays are read-only and safe to share.
        with self._lock:
            if period in self._datasets: return self._datasets[period]
            path = self.directory / f'china_seas_{period:02d}.nc'
            if not path.exists():
                raise QueryError(404, f'Climatology period {period:02d} is not installed; run scripts/prepare_ocean.py --periods {period}')
            with netCDF4.Dataset(path) as ds:
                coords = [np.asarray(ds.variables[k][:], dtype='f8') for k in ('depth', 'lat', 'lon')]
                if any(len(c) < 2 or not np.all(np.diff(c) > 0) for c in coords):
                    raise ValueError('NC coordinates must be ascending')
                arrays = {field: np.ma.filled(ds.variables[field][:], np.nan).astype('f4') for field, _ in FIELDS.values()}
                if any(a.shape != tuple(map(len, coords)) for a in arrays.values()):
                    raise ValueError('NC field dimensions must be depth,lat,lon')
                for a in arrays.values(): a.setflags(write=False)
            self._datasets[period] = (coords, arrays)
            return coords, arrays

    def catalog(self):
        periods = sorted(int(p.stem.rsplit('_', 1)[1]) for p in self.directory.glob('china_seas_??.nc'))
        if not periods: raise QueryError(503, 'No ocean data installed')
        coords, _ = self.load(periods[0])
        z, y, x = coords
        return {'code': 200, 'data': {
            'source': 'NOAA WOA23 1991-2020 climatology; 1 degree grid',
            'types': [{'label': label, 'value': label, 'unit': unit, 'derived': label in ('密度', '声速')}
                      for label, (_, unit) in FIELDS.items()],
            'dates': [{'label': 'annual' if p == 0 else f'{p:02d}', 'value': 'annual' if p == 0 else f'{p:02d}',
                       'maxDepth': float(self.load(p)[0][0][-1])} for p in periods],
            'bounds': dict(lng_min=float(x[0]), lng_max=float(x[-1]), lat_min=float(y[0]), lat_max=float(y[-1])),
            'maxDepth': float(z[-1]),
            'dateMeaning': 'YYYYMM/ YYYYMMDD selects month of 1991-2020 climatology; years and days do not select daily observations',
            'missingValue': 0,
        }}

    def environment_list(self):
        """Legacy sandTable tree contract; list only locally installed periods.

        dim=1 means a scalar field (not a spatial dimension). The frontend
        sends child.label back as date, including the Chinese month suffix.
        """
        catalog = self.catalog()['data']
        return {'code': 200, 'data': [
            {'label': field['label'], 'dim': 1,
             'unit': field['unit'], 'derived': field['derived'],
             'source': catalog['source'],
             'children': [
                 {'label': f"{int(date['value'])}月" if date['value'] != 'annual' else 'annual',
                  'value': date['value'], 'maxDepth': date['maxDepth']}
                 for date in sorted(catalog['dates'], key=lambda d: 13 if d['value'] == 'annual' else int(d['value']))
             ]}
            for field in catalog['types']
        ]}

    def query(self, params):
        label = params.get('type', '')
        if label not in FIELDS: raise QueryError(400, 'type must be 温度 / 盐度 / 密度 / 声速')
        period = period_for_date(params.get('date', ''))
        xmin, xmax, ymin, ymax = [number(params, k) for k in ('lng_min', 'lng_max', 'lat_min', 'lat_max')]
        if xmin >= xmax or ymin >= ymax: raise QueryError(400, 'bbox minimum must be smaller than maximum')
        nx, ny = count(params, 'lng_count', 64), count(params, 'lat_count', 64)
        coords, arrays = self.load(period)
        depths, latitudes, longitudes = coords
        if xmin < longitudes[0] or xmax > longitudes[-1] or ymin < latitudes[0] or ymax > latitudes[-1]:
            raise QueryError(422, 'bbox exceeds installed dataset; inspect /environ/ocean/catalog for supported bounds')
        max_depth = number(params, 'max_depth', depths[-1])
        if not 0 < max_depth <= 11000:
            raise QueryError(400, 'max_depth must be in (0,11000] meters')
        field, unit = FIELDS[label]
        source = arrays[field]
        if max_depth > depths[-1]:
            # Keep the requested physical box (e.g. terrain deeper than monthly data),
            # but append missing layers instead of repeating the deepest observation.
            extra = np.unique([min(max_depth, depths[-1] + 1), max_depth])
            depths = np.concatenate((depths, extra))
            source = np.concatenate((source, np.full((len(extra), *source.shape[1:]), np.nan, dtype='f4')))
        # Retain nonuniform native depth levels and one bracketing layer for interpolation.
        nz = min(len(depths), max(2, int(np.searchsorted(depths, max_depth, side='left')) + 1))
        source = source[:nz]
        xs, ys = np.linspace(xmin, xmax, nx), np.linspace(ymin, ymax, ny)
        ix = np.clip(np.searchsorted(longitudes, xs, side='right') - 1, 0, len(longitudes) - 2)
        iy = np.clip(np.searchsorted(latitudes, ys, side='right') - 1, 0, len(latitudes) - 2)
        wx = (xs - longitudes[ix]) / (longitudes[ix + 1] - longitudes[ix])
        wy = (ys - latitudes[iy]) / (latitudes[iy + 1] - latitudes[iy])
        total = np.zeros((nz, ny, nx), dtype='f8')
        weight = np.zeros_like(total)
        for dy in (0, 1):
            for dx in (0, 1):
                a = source[:, (iy + dy)[:, None], (ix + dx)[None, :]]
                w = (wy if dy else 1 - wy)[:, None] * (wx if dx else 1 - wx)[None, :]
                valid = np.isfinite(a)
                total += np.where(valid, a, 0) * w
                weight += valid * w
        # Do not fill land/below-bottom cells from another grid corner.
        valid = weight > (1 - 1e-6)
        values = np.divide(total, weight, out=np.full_like(total, np.nan), where=valid)
        # The retained bracketing layer lies beyond max_depth and is needed for sampling.
        if not np.any(valid): raise QueryError(404, 'No valid ocean observations in requested area')
        actual_min, actual_max = float(np.nanmin(values)), float(np.nanmax(values))
        # Reserve zero for missing. Padding keeps all valid values away from zero and
        # keeps physical min/max normalization exactly consistent with the color bar.
        pad = max((actual_max - actual_min) * 0.01, 0.01)
        min_v, max_v = actual_min - pad, actual_max + pad
        encoded = np.zeros(values.shape, dtype='<u2')
        encoded[valid] = np.rint(np.clip((values[valid] - min_v) / (max_v - min_v), 0, 1) * 65535).astype('<u2')
        mapping_count = 2048
        # Map physical depth to the centers of nonuniform native depth texture layers.
        physical_depths = np.linspace(0, max_depth, mapping_count)
        indices = np.interp(physical_depths, depths[:nz], np.arange(nz))
        layer_map = (((indices + 0.5) / nz) * 40).astype('<f4')
        head = struct.pack('<11f', xmin, xmax, ymin, ymax, max_v, min_v, nx, ny, nz, max_depth, mapping_count)
        body = head + layer_map.tobytes() + encoded.tobytes(order='C')
        headers = {
            'X-Ocean-Source': 'NOAA-WOA23-1991-2020-climatology',
            'X-Ocean-Period': 'annual' if period == 0 else f'{period:02d}',
            'X-Ocean-Field': field,
            'X-Ocean-Missing': '0',
            'X-Ocean-Derived': 'TEOS-10' if label in ('密度', '声速') else 'false',
        }
        return body, headers


class OceanHandler(BaseHTTPRequestHandler):
    store = None
    slots = threading.BoundedSemaphore(2)

    def respond(self, status, body, mime='application/json; charset=utf-8', headers=None):
        if isinstance(body, dict): body = json.dumps(body, ensure_ascii=False).encode('utf-8')
        self.send_response(status)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Access-Control-Allow-Origin', '*')
        self.send_header('Access-Control-Allow-Methods', 'GET, OPTIONS')
        self.send_header('Access-Control-Allow-Headers', 'Content-Type')
        self.send_header('Access-Control-Expose-Headers', 'X-Ocean-Source, X-Ocean-Period, X-Ocean-Field, X-Ocean-Missing, X-Ocean-Derived')
        for k, v in (headers or {}).items(): self.send_header(k, v)
        self.end_headers()
        if body: self.wfile.write(body)

    def do_OPTIONS(self): self.respond(204, b'')

    def do_GET(self):
        route = urlsplit(self.path)
        try:
            if route.path == '/health':
                return self.respond(200, {'status': 'ok', 'service': 'ocean-netcdf'})
            if route.path == '/environ/list':
                return self.respond(200, self.store.environment_list())
            if route.path == '/environ/ocean/catalog':
                return self.respond(200, self.store.catalog())
            if route.path != '/environ/queryArea_v2':
                raise QueryError(404, 'Route not found')
            if not self.slots.acquire(blocking=False): raise QueryError(503, 'Ocean query capacity reached; retry shortly')
            try:
                raw = parse_qs(route.query, keep_blank_values=True, max_num_fields=24)
                if any(len(v) != 1 for v in raw.values()): raise QueryError(400, 'Duplicate query parameters')
                data, headers = self.store.query({k: v[0] for k, v in raw.items()})
            finally:
                self.slots.release()
            self.respond(200, data, 'application/octet-stream', headers)
        except QueryError as exc:
            self.respond(exc.status, {'code': exc.status, 'message': exc.message})
        except ValueError as exc:
            self.respond(400, {'code': 400, 'message': str(exc)})
        except Exception as exc:
            self.log_error('Ocean error: %r', exc)
            self.respond(500, {'code': 500, 'message': 'Ocean data processing failed; inspect server log'})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--host', default='127.0.0.1')
    parser.add_argument('--port', type=int, default=8081)
    parser.add_argument('--data-dir', type=Path, default=ROOT / 'data' / 'woa23')
    args = parser.parse_args()
    OceanHandler.store = OceanStore(args.data_dir)
    print(json.dumps(OceanHandler.store.catalog(), ensure_ascii=False), flush=True)
    server = ThreadingHTTPServer((args.host, args.port), OceanHandler)
    print(f'Ocean NetCDF API: http://{args.host}:{args.port}', flush=True)
    try: server.serve_forever()
    except KeyboardInterrupt: pass
    finally: server.server_close()


if __name__ == '__main__': main()
