#!/usr/bin/env bash
# Launch the native portrait evaluation with matched terrain and existing chart/survey assets.
set -euo pipefail

if (( $# != 2 )); then
    echo "Usage: rocky-panel-tour TERRAIN_DIRECTORY CHART_DIRECTORY" >&2
    exit 2
fi
root=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
terrain=$(realpath -e -- "$1")
chart=$(realpath -e -- "$2")
workload="$root/share/rocky/benchmarks"
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY ROCKY_X11_PRESENT
export LD_LIBRARY_PATH="$root/lib"
export ROCKY_FILE_PATH="$root/share/rocky" XDG_DATA_HOME="$root/panel/share"
export PROJ_DATA="${PROJ_DATA:-$root/share/proj}" GDAL_DATA="${GDAL_DATA:-$root/share/gdal}" PROJ_NETWORK=OFF
export NODEVICE_SELECT=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/mali.json
export VK_ICD_FILENAMES="$VK_DRIVER_FILES"
export ROCKY_PRESENT_TRACE=1

# Prefer the declared package artifact. Some earlier evaluation exports used the alias quality.dem.
dem="$terrain/terrain.dem"
if [[ ! -r "$dem" ]]; then dem="$terrain/quality.dem"; fi
launcher=(python3 "$root/bin/rocky-panel.py" --qt-page --font "$root/share/rocky/data/B612-Regular.ttf")
workload_name="cache-${ROCKY_CACHE_WORKLOAD:-tour}"
tour="$workload/$workload_name.json"
config="$chart/navigation.chart.json"
startup="${ROCKY_STARTUP_CHART:-$chart/$workload_name.rkchart}"
if [[ -n "${ROCKY_STARTUP_CHART:-}" || -f "$startup" ]]; then
    launcher+=(--startup-chart "$startup" "$config" "$tour")
fi
replay=("$root/bin/rocky_benchmark" --map "$terrain/scene.json" --survey-visual "$chart/survey.tif" --valley-dem "$dem"
    --valley-tour "$tour" --side-map "$config"
    --airspace-pack "$chart/smooth-agl.json" --glide-inset --width 1200 --height 1920
    --chart-pixels-per-mm 11.14 --dem-cache-mib 256 --dem-source-mib 320 --cartography-cache-mib 256
    --workers 4 --tile-cache 1024 --chart-tile-cache 256 --seconds-per-leg 4 --loop --terrain-profile enhanced-depth
    --relief-material "$terrain/relief-v1.tif" --compact-relief --prime-view
    --terrain-texture standard --metric-grid --rk3588-scheduling
    --replay-hz 60.07 --prefetch-policy aircraft --shared-astar --safety-height-m "${ROCKY_SAFETY_HEIGHT_M:-150}"
    --glide-region "$workload/glide-evaluation.json")

case "${ROCKY_FIXED_RASTER_POOLS:-1}" in
    1) replay+=(--fixed-raster-pools) ;;
    0) ;;
    *) echo "ROCKY_FIXED_RASTER_POOLS must be 0 or 1" >&2; exit 2 ;;
esac
launcher+=(--scene-buffers "${ROCKY_SCENE_BUFFERS:-4}")
if [[ "${ROCKY_SAMPLE_AFTER_ACQUIRE:-1}" == 1 ]]; then replay+=(--sample-after-acquire); fi
# Only opt into the compact profile for an explicitly selected or matching installed visual package.
# The installer verifies the immutable source files. Avoid hashing gigabytes on the display startup path.
overview=${ROCKY_COMPACT_OVERVIEW:-auto}
if [[ -n "${ROCKY_VISUAL_DIRECTORY:-}" || -n "${ROCKY_VISUAL_REVISION:-}" ]]; then
    replay+=(--prepared-visual "${ROCKY_VISUAL_DIRECTORY:?}" "${ROCKY_VISUAL_REVISION:?}")
elif [[ "$overview" == auto && -d "$workload/visual-65" && -r "$terrain/deploy.sha256" ]]; then
    revision=$(sha256sum < "$terrain/deploy.sha256")
    revision=${revision%% *}
    prepared="$workload/visual-65/$revision"
    # A release can select compact GDAL reads without installing any derived tile payload.
    if [[ -f "$prepared/compact" ]]; then overview=1; fi
    if [[ -f "$prepared/elevation.rkv" && -f "$prepared/relief.rkv" ]]; then
        overview=1
        replay+=(--prepared-visual "$prepared" "$revision")
    fi
fi
case "$overview" in
    1) replay+=(--compact-overview) ;;
    auto|0) ;;
    *) echo "Expected ROCKY_COMPACT_OVERVIEW=auto, 0 or 1" >&2; exit 2 ;;
esac

case "${ROCKY_CACHE_WORKLOAD:-tour}" in
    tour) laps=9 ;;
    stress) laps=5; replay+=(--script-chart) ;;
    *) echo "Expected ROCKY_CACHE_WORKLOAD=tour or stress" >&2; exit 2 ;;
esac
if [[ -n "${ROCKY_PANEL_REPORT:-}" ]]; then
    mkdir -- "$ROCKY_PANEL_REPORT"
    launcher+=(--benchmark-report "$ROCKY_PANEL_REPORT")
    replay+=(--laps "$laps" --output "$ROCKY_PANEL_REPORT/frames.csv" --cache-report "$ROCKY_PANEL_REPORT/cache.json")
    exec >"$ROCKY_PANEL_REPORT/replay.log" 2>&1
fi
exec "${launcher[@]}" -- "${replay[@]}"
