#!/usr/bin/env bash
set -euo pipefail

# Fail the hardware tier with a diagnostic.
die() {
    echo "Error: $*" >&2
    exit 1
}

# Quote one value for the remote POSIX login shell used by OpenSSH.
shell_quote() {
    local value="${1//\'/\'\\\'\'}"
    printf "'%s'" "$value"
}

# Run a noninteractive command on the selected board with bounded SSH inactivity.
board() {
    local command=(ssh "${ssh_options[@]}" "$remote" "$1")
    "${command[@]}"
}

# Remove the private deployment created by this invocation, preserving the local evidence.
cleanup() {
    if ! board "rm -rf -- $(shell_quote "$remote_dir")" </dev/null; then
        echo "Warning: could not remove private deployment $remote:$remote_dir" >&2
    fi
}

tests_only=0
if [[ "${1:-}" == --tests-only ]]; then
    tests_only=1
    shift
fi
if (( $# != 1 )) || [[ ! "$1" =~ ^[A-Za-z0-9_.:@-]+$ || "$1" == -* ]]; then
    die "Usage: $0 [--tests-only] [user@]radxa-host"
fi

remote="$1"
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
install_dir="${ROCKY_RADXA_INSTALL_DIR:?Set ROCKY_RADXA_INSTALL_DIR to the staged Release install}"
build_dir="${ROCKY_RADXA_BUILD_DIR:?Set ROCKY_RADXA_BUILD_DIR to the Release build directory}"
report_dir="${ROCKY_CI_REPORT_DIR:?Set ROCKY_CI_REPORT_DIR to the CI report directory}/radxa-hardware"
map="${ROCKY_CI_RADXA_MAP:-}"
site="${ROCKY_CI_RADXA_SITE:-hohenems}"
width="${ROCKY_CI_RADXA_WIDTH:-1200}"
height="${ROCKY_CI_RADXA_HEIGHT:-1920}"
frames="${ROCKY_CI_RADXA_FRAMES_PER_LEG:-180}"
replays="${ROCKY_CI_RADXA_REPLAYS:-2}"
max_frame_ms="${ROCKY_CI_RADXA_MAX_FRAME_MS:-60}"
max_rss_mib="${ROCKY_CI_RADXA_MAX_RSS_MIB:-3584}"
timeout_seconds="${ROCKY_CI_RADXA_TIMEOUT_SECONDS:-300}"
device="${ROCKY_CI_RADXA_DEVICE:-/dev/dri/card0}"
dependency_share="$build_dir/vcpkg_installed/arm64-radxa-linux-release/share"
grid_name="us_nga_egm96_15.tif"
grid="${ROCKY_CI_PROJ_GRID:-$dependency_share/proj/$grid_name}"
wsi_dir="$install_dir/panel/share/vulkan/implicit_layer.d"
font=share/rocky/data/B612-Regular.ttf
ssh_options=(-o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 -o ServerAliveCountMax=3)

if (( tests_only )); then
    map=""
else
    [[ "$map" == /* ]] || die "ROCKY_CI_RADXA_MAP must be an absolute path on the board."
    [[ "$device" =~ ^/dev/dri/card[0-9]+$ ]] || die "ROCKY_CI_RADXA_DEVICE must select a primary DRM card node."
fi
if [[ -n "${ROCKY_CI_SSH_CONFIG:-}" ]]; then
    # rsync reparses its remote shell string, so only pass simple absolute paths here.
    [[ "$ROCKY_CI_SSH_CONFIG" =~ ^/[a-zA-Z0-9_./-]+$ && -r "$ROCKY_CI_SSH_CONFIG" ]] || die "Invalid SSH config path."
    ssh_options+=(-F "$ROCKY_CI_SSH_CONFIG")
fi
[[ "$site" =~ ^(berlin|zurich|innsbruck|hohenems|salzburg|klagenfurt|linz|graz|vienna|neusiedl)$ ]] ||
    die "ROCKY_CI_RADXA_SITE must select one benchmark site."
for setting in width height frames replays max_frame_ms max_rss_mib timeout_seconds; do
    [[ "${!setting}" =~ ^[1-9][0-9]{0,5}$ ]] || die "$setting must be a positive integer of at most six digits."
done
(( max_rss_mib <= 3584 )) || die "The standalone RSS limit exceeds RKY-RT-022 (3584 MiB)."
(( tests_only || (width == 1200 && height == 1920) )) || die "The supervised HDMI mode is fixed at 1200x1920."
(( frames >= 2 )) || die "The camera replay needs at least two frames per leg."
(( frames * replays <= 10000 )) || die "The replay supports at most 10,000 frames per leg across replays."

for tool in file python3 rsync ssh; do
    command -v "$tool" >/dev/null || die "Required tool '$tool' is unavailable."
done
library=$(realpath -e "$install_dir/lib/librocky.so")
[[ "$library" == "$install_dir"/lib/librocky.so.* ]] || die "Unexpected Rocky library location: $library"
targets=(rocky_tests)
if (( ! tests_only )); then targets+=(rocky_benchmark rocky_panel_supervisor rocky_panel_overlay); fi
for target in "${targets[@]}"; do
    binary="$install_dir/bin/$target"
    [[ -x "$binary" ]] || die "Missing staged executable: $binary"
    description="$(file -bL -- "$binary")"
    [[ "$description" == "ELF 64-bit"*"ARM aarch64"* ]] || die "Expected AArch64 executable: $binary"
done
[[ -r "$dependency_share/proj/proj.db" && -d "$dependency_share/gdal" ]] ||
    die "Missing matching PROJ or GDAL data under $dependency_share."
[[ -r "$grid" && -s "$grid" ]] || die "Set ROCKY_CI_PROJ_GRID to the NGA EGM96 test grid ($grid_name)."
if (( ! tests_only )); then
    grep -Fxq 'ROCKY_HEADLESS_PANEL:BOOL=ON' "$build_dir/CMakeCache.txt" ||
        die "Configure the staged benchmark with ROCKY_HEADLESS_PANEL=ON using build/configure-radxa.sh."
    [[ -r "$wsi_dir/VkLayer_window_system_integration.json" && -r "$wsi_dir/libVkLayer_window_system_integration.so" ]] ||
        die "The staged headless Mali WSI layer is missing. Run build/build-radxa-wsi-layer.sh first."
    [[ -r "$install_dir/bin/rocky-panel.py" && -r "$install_dir/$font" ]] || die "Missing panel launcher or overlay font."
fi

mkdir -p -- "$(dirname -- "$report_dir")"
mkdir -- "$report_dir"

# Check for competing Rocky workloads before transferring files and again under the measurement lock.
board_setup="$(cat <<'BOARD_SETUP'
set -eu
command -v pgrep >/dev/null
if pgrep -f '(^|/)(rocky_(benchmark|simple|panel_supervisor|panel_overlay|panel_qt)|rocky-panel\.py)( |$)' >/dev/null; then
    echo 'Error: a Rocky demo, benchmark or panel display process is active on the board.' >&2
    exit 1
fi
for display_process in X Xorg Xwayland Xvfb weston; do
    if pgrep -x "$display_process" >/dev/null; then
        echo "Error: stop $display_process before the dedicated KMS benchmark." >&2
        exit 1
    fi
done
BOARD_SETUP
)"
# A unit run requires no exclusive display or timing measurements.
if (( tests_only )); then board_setup="set -eu"; fi
remote_dir="$(board "$board_setup
umask 077
mkdir -p -- .cache
mktemp -d -- .cache/rocky-ci.XXXXXXXX" </dev/null)"
[[ "$remote_dir" =~ ^\.cache/rocky-ci\.[A-Za-z0-9]{8}$ ]] || die "Unexpected board staging path: $remote_dir"
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

echo "Staging Radxa hardware checks on $remote in $remote_dir"
rsync_ssh="ssh ${ssh_options[*]}"
# Select the current ABI only. A developer install may still contain older librocky versions.
files=("./lib/${library##*/}" ./share/rocky)
for target in "${targets[@]}"; do files+=("./bin/$target"); done
if (( ! tests_only )); then files+=(./panel/share/vulkan ./bin/rocky-panel.py); fi
(
    cd -- "$install_dir"
    rsync -aR --timeout=60 -e "$rsync_ssh" -- "${files[@]}" "$remote:$remote_dir/install/"
)
rsync -a --timeout=60 -e "$rsync_ssh" -- "$dependency_share/proj" "$dependency_share/gdal" \
    "$remote:$remote_dir/install/share/"
if [[ "$grid" != "$dependency_share/proj/$grid_name" ]]; then
    rsync -a --timeout=60 -e "$rsync_ssh" -- "$grid" "$remote:$remote_dir/install/share/proj/$grid_name"
fi

remote_command="bash -s --"
for argument in "$remote_dir" "$map" "$site" "$width" "$height" "$frames" "$replays" \
    "$device" "$font" "$timeout_seconds" "$board_setup"; do
    remote_command+=" $(shell_quote "$argument")"
done
remote_status=0
board "$remote_command" <<'BOARD_RUN' || remote_status=$?
set -euo pipefail
remote_dir="$1"
map="$2"
site="$3"
width="$4"
height="$5"
frames="$6"
replays="$7"
device="$8"
font="$9"
timeout_seconds="${10}"
board_setup="${11}"

for tool in flock python3 timeout; do
    command -v "$tool" >/dev/null || { echo "Error: missing board tool: $tool" >&2; exit 1; }
done
exec 9>.cache/rocky-ci-board.lock
flock -xn 9 || { echo "Error: another CI run holds the board measurement lock." >&2; exit 1; }
bash -c "$board_setup"
cd -- "$remote_dir"
mkdir results
results="$PWD/results"
install="$PWD/install"

compatible="$(tr '\000' '\n' </proc/device-tree/compatible)"
[[ "$(uname -m)" == aarch64 && "$compatible" == *rockchip,rk3588* ]] ||
    { echo "Error: an AArch64 RK3588 board is required." >&2; exit 1; }
if [[ -n "$map" && ! -r "$map" ]]; then
    echo "Error: cannot read the offline benchmark map: $map" >&2
    exit 1
fi

if [[ -n "$map" ]] && [[ ! -c "$device" || ! -r "$device" || ! -w "$device" ]]; then
    echo "Error: cannot access the primary DRM node: $device" >&2
    exit 1
fi
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY
export LD_LIBRARY_PATH="$install/lib" ROCKY_FILE_PATH="$install/share/rocky"
export ROCKY_TEST_RESOURCE_ROOT="$install/share/rocky"
export PROJ_DATA="$install/share/proj" GDAL_DATA="$install/share/gdal" PROJ_NETWORK=OFF
export XDG_DATA_HOME="$install/panel/share" NODEVICE_SELECT=1
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/mali.json
export VK_DRIVER_FILES="$VK_ICD_FILENAMES"
[[ -r "$VK_ICD_FILENAMES" ]] || { echo "Error: Mali Vulkan ICD unavailable." >&2; exit 1; }
unset ROCKY_BENCHMARK_TRACE ROCKY_PANEL_TRANSPORT ROCKY_PANEL_FD ROCKY_TERRAIN_AUDIT ROCKY_TOUCH_DEVICE

cd -- "$install"
{
    uname -a
    printf '%s\n' "$compatible"
    sha256sum -- bin/rocky_tests lib/librocky.so.* "$PROJ_DATA/us_nga_egm96_15.tif" "$VK_ICD_FILENAMES"
    if [[ -n "$map" ]]; then
        printf 'DRM_DEVICE=%s\n' "$device"
        sha256sum -- bin/rocky_benchmark bin/rocky-panel.py bin/rocky_panel_supervisor bin/rocky_panel_overlay \
            "$font" panel/share/vulkan/implicit_layer.d/VkLayer_window_system_integration.json \
            panel/share/vulkan/implicit_layer.d/libVkLayer_window_system_integration.so "$map"
    fi
} >"$results/inputs.txt"
manifest="$(dirname -- "$map")/manifest.json"
if [[ -n "$map" && -f "$manifest" ]]; then
    cp -- "$manifest" "$results/dataset.json"
fi

echo "Running the complete rocky_tests suite on the board"
test_status=0
timeout --kill-after=10s "${timeout_seconds}s" ./bin/rocky_tests --durations yes >"$results/tests.log" 2>&1 || test_status=$?
printf '%s\n' "$test_status" >"$results/tests-exit-code.txt"
echo "rocky_tests exit code: $test_status"
if [[ -z "$map" ]]; then exit 0; fi
bash -c "$board_setup"

benchmark=(python3 ./bin/rocky-panel.py --device "$device" --font "$font" --benchmark-report "$results" --
    ./bin/rocky_benchmark --map "$map" --site "$site" --width "$width" --height "$height"
    --frames-per-leg "$frames" --replays "$replays" --output "$results/frames.csv")
printf '%q ' "${benchmark[@]}" >"$results/command.txt"
printf '\n' >>"$results/command.txt"
echo "Running the $site hardware rendering replay at ${width}x${height} on $device"
benchmark_status=0
# Timeout signals only the launcher. It owns bounded shutdown of the supervisor and every producer.
timeout --foreground --kill-after=10s "${timeout_seconds}s" "${benchmark[@]}" \
    >"$results/benchmark.log" 2>&1 || benchmark_status=$?
printf '%s\n' "$benchmark_status" >"$results/benchmark-exit-code.txt"
echo "Panel benchmark exit code: $benchmark_status"
BOARD_RUN

rsync -a --timeout=60 -e "$rsync_ssh" -- "$remote:$remote_dir/results/" "$report_dir/" ||
    die "Could not retrieve board evidence from $remote."
(( remote_status == 0 )) || die "Board checks did not finish (SSH command exit $remote_status)."
[[ -s "$report_dir/tests.log" && -s "$report_dir/tests-exit-code.txt" ]] ||
    die "The board did not record the complete unit-test invocation."
[[ "$(<"$report_dir/tests-exit-code.txt")" == 0 ]] ||
    die "Radxa unit tests failed. See $report_dir/tests.log."
grep -E '^All tests passed \([1-9][0-9]* assertions? in [1-9][0-9]* test cases?\)$' "$report_dir/tests.log" ||
    die "Radxa unit tests did not report a passing suite. See $report_dir/tests.log."
if grep -Fq 'skipping NodePager traversal test' "$report_dir/tests.log"; then
    die "Radxa unit tests skipped Vulkan traversal. See $report_dir/tests.log."
fi
if (( tests_only )); then exit 0; fi
[[ -s "$report_dir/benchmark.log" && -s "$report_dir/benchmark-exit-code.txt" ]] ||
    die "The board did not record the rendering workload."
[[ "$(<"$report_dir/benchmark-exit-code.txt")" == 0 ]] ||
    die "The board rendering workload failed. See $report_dir/benchmark.log."

verification_status=0
PYTHONDONTWRITEBYTECODE=1 python3 "$script_dir/rocky-benchmark/verify-hardware.py" "$report_dir" "$site" \
    "$width" "$height" "$frames" "$replays" "$max_frame_ms" "$max_rss_mib" || verification_status=$?
presentation_status=0
python3 "$script_dir/rocky-benchmark/analyze-panel.py" --supervised --kms-log "$report_dir/kms.log" \
    "$report_dir/frames.csv" "$report_dir/flips.csv" >"$report_dir/presentation.json" || presentation_status=$?
(( verification_status == 0 )) || die "Radxa hardware measurement verification failed. See $report_dir."
(( presentation_status == 0 )) || die "Radxa hardware presentation evidence is invalid. See $report_dir."
echo "Validated KMS scanout for the replay. See $report_dir/presentation.json."
