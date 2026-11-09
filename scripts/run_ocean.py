#!/usr/bin/env python3
"""Legacy launcher: only launches native C++; no worker or Python data packages.
Prefer scripts/run_ocean.sh or launch the C++ executable directly.
"""
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
if __name__ == '__main__':
    os.execv('/bin/sh', ['sh', str(ROOT / 'scripts/run_ocean.sh'), *sys.argv[1:]])
