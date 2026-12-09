#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${ROCKY_RADXA_BUILD_DIR:-$script_dir/arm64-radxa-linux}"
cmake --build "$build_dir" --parallel --target install
