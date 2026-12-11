#!/usr/bin/env bash
set -euo pipefail

install_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
app="$install_dir/bin/rocky_demo"
if [[ "${1:-}" == "--flythrough" ]]; then
    app="$install_dir/bin/rocky_benchmark"
    shift
    set -- --loop "$@"
fi

export LD_LIBRARY_PATH="$install_dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export ROCKY_FILE_PATH="$install_dir/share/rocky"
export PROJ_DATA="$install_dir/share/proj"
export GDAL_DATA="$install_dir/share/gdal"
export DISPLAY="${DISPLAY:-:0}"

# Radxa OS can install Mesa's implicit device-selection layer alongside the
# proprietary Mali ICD. Keep that layer out of the Mali call chain; it is not
# needed on this single-GPU target and some versions lack vkGetDeviceProcAddr.
export NODEVICE_SELECT="${NODEVICE_SELECT:-1}"

wsi_layer_dir="$install_dir/share/vulkan/implicit_layer.d"
if [[ -f "$wsi_layer_dir/VkLayer_window_system_integration.json" ]]; then
    # Radxa OS's Vulkan loader predates VK_IMPLICIT_LAYER_PATH. Point its
    # standard per-user data lookup at the bundled implicit layer instead.
    export XDG_DATA_HOME="$install_dir/share"
    export VK_ICD_FILENAMES="${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/mali.json}"
fi

if [[ "${ROCKY_INHIBIT_IDLE:-0}" == 1 ]]; then
    exec kde-inhibit --screenSaver --power "$app" "$@"
fi

exec "$app" "$@"
