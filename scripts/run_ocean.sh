#!/bin/sh
set -eu
project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ "${1:-}" = "--full" ]; then
    shift
    executable="$project_root/build/AcousticRayServer"
else
    executable="$project_root/build/OceanDataServer"
fi
if [ ! -x "$executable" ]; then
    echo "Missing executable: $executable. Configure and build with CMake first." >&2
    exit 1
fi
cd "$project_root/build"
exec "$executable" "$@"
