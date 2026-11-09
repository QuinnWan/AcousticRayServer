#!/usr/bin/env python3
"""Download regional WOA23 NetCDF subsets and derive TEOS-10 density/sound speed."""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import time
import urllib.parse
import urllib.request

import gsw
import netCDF4
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / 'data' / 'woa23'
BASE = 'https://tds.gdex.ucar.edu/thredds/ncss/grid/files/g/d285000/woa23_netcdf/'


def source_url(letter, period):
    name = f'woa23_decav91C0_{letter}{period:02d}_01.nc'
    query = urllib.parse.urlencode(dict(var=f'{letter}_an', north=42, south=0,
        east=135, west=105, horizStride=1, vertStride=1, addLatLon='true', accept='netcdf3'))
    return BASE + name + '?' + query


def download(letter, period):
    target = DATA / 'raw' / f'{letter}_{period:02d}.nc'
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.exists():
        with netCDF4.Dataset(target) as ds:
            if f'{letter}_an' not in ds.variables:
                raise ValueError(f'{target}: missing variable')
        return target
    temporary = target.with_suffix('.nc.part')
    for attempt in range(3):
        try:
            print('Downloading', source_url(letter, period), flush=True)
            with urllib.request.urlopen(source_url(letter, period), timeout=30) as response:
                with temporary.open('wb') as output:
                    while block := response.read(1024 * 1024):
                        output.write(block)
            with netCDF4.Dataset(temporary) as ds:
                if f'{letter}_an' not in ds.variables:
                    raise ValueError('Response is not the expected WOA dataset')
            temporary.replace(target)
            return target
        except Exception:
            if attempt == 2:
                raise
            time.sleep(2)


def read_source(path, letter):
    with netCDF4.Dataset(path) as ds:
        variable = ds.variables[f'{letter}_an']
        # WOA dimensions are time, depth, lat, lon; do not silently accept another layout.
        if variable.dimensions != ('time', 'depth', 'lat', 'lon'):
            raise ValueError(f'Unexpected WOA dimensions: {variable.dimensions}')
        values = np.ma.filled(variable[0], np.nan).astype('f8')
        coords = {name: np.asarray(ds.variables[name][:], dtype='f8') for name in ('depth', 'lat', 'lon')}
    # THREDDS NCSS recenters the depth coordinates on their cell bounds
    # (0 -> 1.25m; 5500 -> 5475m), while the data remain WOA standard levels.
    # Restore the WOA23 native levels, verified against the original DAP depth axis.
    standard = np.concatenate((np.arange(0, 101, 5), np.arange(125, 501, 25),
                               np.arange(550, 2001, 50), np.arange(2100, 5501, 100)))
    native = standard[:len(coords['depth'])].astype('f8')
    edges = np.concatenate(([native[0]], (native[:-1] + native[1:]) / 2, [native[-1]]))
    centers = (edges[:-1] + edges[1:]) / 2
    if len(native) != len(coords['depth']) or not (np.allclose(coords['depth'], centers) or np.allclose(coords['depth'], native)):
        raise ValueError('Unexpected WOA23 depth axis; refuse to guess depth coordinates')
    coords['depth'] = native
    for name, coordinate in coords.items():
        if len(coordinate) < 2 or not np.all(np.diff(coordinate) > 0):
            raise ValueError(f'{name} must be ascending')
    return values, coords


def prepare(period):
    t_path, s_path = download('t', period), download('s', period)
    temperature, coords = read_source(t_path, 't')
    salinity, other = read_source(s_path, 's')
    if any(not np.array_equal(coords[k], other[k]) for k in coords):
        raise ValueError('Temperature/salinity coordinates differ')
    z = coords['depth'][:, None, None]
    lat = coords['lat'][None, :, None]
    lon = coords['lon'][None, None, :]
    pressure = gsw.p_from_z(-z, lat)
    absolute_salinity = gsw.SA_from_SP(salinity, pressure, lon, lat)
    conservative_temperature = gsw.CT_from_t(absolute_salinity, temperature, pressure)
    common = np.isfinite(temperature) & np.isfinite(salinity)
    fields = dict(temperature=temperature, salinity=salinity,
        density=np.where(common, gsw.rho(absolute_salinity, conservative_temperature, pressure), np.nan),
        sound_speed=np.where(common, gsw.sound_speed(absolute_salinity, conservative_temperature, pressure), np.nan))
    target = DATA / f'china_seas_{period:02d}.nc'
    temporary = target.with_suffix('.nc.part')
    with netCDF4.Dataset(temporary, 'w', format='NETCDF4') as ds:
        ds.title = 'China seas and adjacent waters: WOA23 1991-2020 climatology'
        ds.Conventions = 'CF-1.8'
        ds.climatology_period = '1991-2020'
        ds.time_period = 'annual' if period == 0 else f'{period:02d}'
        ds.source = '\n'.join(source_url(c, period) for c in ('t', 's'))
        ds.derivation = 'density and sound_speed: TEOS-10 GSW; SA_from_SP, CT_from_t, rho, sound_speed; pressure from p_from_z'
        ds.spatial_resolution = '1 degree; interpolation does not add observations'
        ds.history = 'Downloaded regional subset, restored native WOA depth coordinates after NCSS recentering, derived fields with prepare_ocean.py'
        for name, coordinate in coords.items():
            ds.createDimension(name, len(coordinate))
            v = ds.createVariable(name, 'f8', (name,))
            v[:] = coordinate
            v.units = dict(depth='m', lat='degrees_north', lon='degrees_east')[name]
            if name == 'depth': v.positive = 'down'
        for name, values in fields.items():
            v = ds.createVariable(name, 'f4', ('depth', 'lat', 'lon'), fill_value=np.float32(-9999), zlib=True)
            v.units = dict(temperature='degree_Celsius', salinity='1', density='kg m-3', sound_speed='m s-1')[name]
            v.long_name = dict(temperature='In-situ sea water temperature', salinity='Practical salinity (PSU)',
                density='TEOS-10 in-situ density', sound_speed='TEOS-10 sound speed')[name]
            v[:] = np.ma.masked_invalid(values)
    temporary.replace(target)
    manifest = dict(file=target.name, source_urls=[source_url(c, period) for c in ('t', 's')],
        source_sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in (t_path, s_path)},
        output_sha256=hashlib.sha256(target.read_bytes()).hexdigest(),
        period='annual' if period == 0 else f'{period:02d}', climatology='1991-2020',
        bounds={k:[float(v[0]), float(v[-1])] for k,v in coords.items()},
        valid_count={k:int(np.isfinite(v).sum()) for k,v in fields.items()},
        ranges={k:[float(np.nanmin(v)), float(np.nanmax(v))] for k,v in fields.items()})
    target.with_suffix('.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n')
    print('Prepared', target, manifest['valid_count'], flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--periods', default='0', help='0=annual; 1..12=months; all=annual and all months')
    args = parser.parse_args()
    periods = list(range(13)) if args.periods == 'all' else [int(x) for x in args.periods.split(',')]
    if any(p < 0 or p > 12 for p in periods): parser.error('periods must be 0..12')
    failures = []
    for p in periods:
        try:
            prepare(p)
        except Exception as exc:
            failures.append(p)
            print(f'Failed period {p:02d}: {exc}', file=sys.stderr, flush=True)
    if failures:
        print('Retry with --periods ' + ','.join(map(str, failures)), file=sys.stderr)
        sys.exit(1)
