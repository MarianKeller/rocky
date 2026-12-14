#!/usr/bin/env bash
# Run on a reserved board display with the same regional assets as the native portrait replay.
set -euo pipefail
if (( $# < 5 )); then
    echo "Usage: $0 BENCHMARK PACKAGE_DIR DEM OUTPUT_DIR off|camera|aircraft [extra benchmark arguments]" >&2
    exit 2
fi
binary=$(realpath -e "$1")
pack=$(realpath -e "$2")
dem=$(realpath -e "$3")
output=$4
policy=$5
shift 5
tour=$(dirname "$(realpath "$0")")/cache-tour.json
laps=${ROCKY_CACHE_LAPS:-9}
cartography=${ROCKY_CACHE_CARTOGRAPHY_MIB:-512}
chart_tiles=${ROCKY_CACHE_CHART_TILES:-1280}
mkdir "$output"
"$binary" --map "$pack/scene.json" --survey-visual "$pack/survey.tif" --valley-dem "$dem" \
    --valley-tour "$tour" --side-map "$pack/navigation.chart.json" --airspace-pack "$pack/smooth-agl.json" \
    --glide-inset --width 1200 --height 1920 --window-x 0 --window-y 0 --unmanaged-window \
    --chart-pixels-per-mm 11.14 --dem-cache-mib 256 --cartography-cache-mib "$cartography" \
    --tile-cache 1400 --chart-tile-cache "$chart_tiles" --seconds-per-leg 4 --loop --laps "$laps" \
    --terrain-profile enhanced-depth --relief-material "$pack/relief-v1.tif" --terrain-texture standard \
    --metric-grid --rk3588-scheduling --replay-hz 60.07 --prefetch-policy "$policy" \
    --output "$output/frames.csv" --cache-report "$output/cache.json" "$@" >"$output/replay.log" 2>&1
