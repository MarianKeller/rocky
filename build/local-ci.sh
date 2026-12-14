#!/usr/bin/env bash
# Local RK3588 CI. Run in the devcontainer, with the same sysroot and dependency cache as the release build.
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
mode=${1:-quick}
case "$mode:$#" in
    quick:0|quick:1|full:1|hardware:2) ;;
    *) echo "Usage: bash build/local-ci.sh quick | full | hardware [user@]host" >&2; exit 2 ;;
esac
export PATH="/opt/rocky-ci/bin:$PATH"
cache="${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa"
export ROCKY_RADXA_BUILD_DIR="${ROCKY_RADXA_BUILD_DIR:-$cache/build}"
export ROCKY_RADXA_INSTALL_DIR="${ROCKY_RADXA_INSTALL_DIR:-$cache/install}"
export ROCKY_ENABLE_GCC_WARNINGS=ON
base="${ROCKY_CI_BASE:-HEAD}"
base=$(git rev-parse --verify --end-of-options "$base^{commit}")
mkdir -p "$cache/ci"
exec 9>"$cache/ci/build.lock"
flock -n 9 || { echo "Another local CI build owns the Radxa trees" >&2; exit 1; }
run=$(mktemp -d "$cache/ci/$mode.XXXXXXXX")
export ROCKY_CI_REPORT_DIR="$run"
echo "Local CI artifacts: $run"
git rev-parse HEAD > "$run/revision"
echo "$base" > "$run/base"

# Keep full diagnostics, returning the failing command's status even when a log is long.
run_step() {
    local name="$1" rc
    shift
    echo "Running $name"
    if "$@" > "$run/$name.log" 2>&1; then
        echo "PASS $name"
    else
        rc=$?
        tail -40 "$run/$name.log" >&2
        echo "FAIL $name ($rc), see $run/$name.log" >&2
        exit "$rc"
    fi
}

# Use CTest's no-tests guard and retain the actual Catch totals and any emulation limitations.
run_suite() {
    local name="$1" tree="$2"
    run_step "$name" ctest --test-dir "$tree" --no-tests=error -V -R '^rocky.engine$' --output-junit "$run/$name.xml"
    grep -i 'skipping' "$run/$name.log" || :
    grep -E 'All tests passed \([1-9][0-9]* assertions? in [1-9][0-9]* test cases?\)' "$run/$name.log" ||
        { echo "No passing Catch suite in $run/$name.log" >&2; exit 1; }
}

# Ninja can record a new object timestamp after a header changed during compilation, even though
# the compiler read the previous layout. Reject such runs and rebuild from clean objects for release gates.
snapshot_inputs() {
    find CMakeLists.txt src cmake build/rocky-benchmark -type f \
        \( -name '*.h' -o -name '*.hpp' -o -name '*.inl' -o -name '*.cpp' -o -name '*.cmake' -o -name CMakeLists.txt \) \
        -printf '%p %T@ %s\0' | LC_ALL=C sort -z | sha256sum
}

# Check before handing binaries to a board, and before reporting success.
check_inputs() {
    snapshot_inputs > "$run/latest-inputs"
    if ! cmp -s "$run/inputs" "$run/latest-inputs"; then
        echo "Build inputs changed during CI. Run full CI with stable sources before using these artifacts." >&2
        exit 1
    fi
}

snapshot_inputs > "$run/inputs"
run_step requirements python3 build/export-avionics-review.py --base "$base" --output-dir "$run/review"
run_step configure bash build/configure-radxa.sh -DROCKY_TEST_QEMU=ON -DROCKY_CI_COVERAGE=OFF
release=$ROCKY_RADXA_BUILD_DIR
share="$release/vcpkg_installed/arm64-radxa-linux-release/share"
export PROJ_NETWORK=OFF
export PROJ_DATA="$share/proj:$cache/proj-data" GDAL_DATA="$share/gdal" ROCKY_FILE_PATH="$ROCKY_RADXA_INSTALL_DIR/share/rocky"
grid=us_nga_egm96_15.tif
checksum=db493027562c9b004d7220fa881f5603adada4e1c5029b933fa7de4547b0e78d
export ROCKY_CI_PROJ_GRID="$cache/proj-data/$grid"
mkdir -p "$cache/proj-data"
if [[ ! -s "$cache/proj-data/$grid" ]]; then
    curl -fsSL "https://cdn.proj.org/$grid" -o "$run/$grid"
    echo "$checksum  $run/$grid" | sha256sum -c -
    cp "$run/$grid" "$ROCKY_CI_PROJ_GRID"
fi
echo "$checksum  $ROCKY_CI_PROJ_GRID" | sha256sum -c -

# Include staged, unstaged, deleted and newly added files in the comparison.
analysis=(check)
if [[ "$mode" == quick ]]; then
    run_step build cmake --build "$release" --target rocky_tests
    git -c core.autocrlf=true -c core.safecrlf=false diff --no-renames --name-only -z "$base" -- > "$run/changed"
    git ls-files --others --exclude-standard -z >> "$run/changed"
    analysis=()
    while IFS= read -r -d '' path; do
        case "$path" in
            src/rocky/tinyxml/*|src/rocky/contrib/*|src/tests/*) continue ;;
            src/rocky/*.cpp|src/apps/rocky_benchmark/*.cpp|src/apps/shared/*.cpp|build/rocky-benchmark/supervisor/*.cpp)
                if [[ -f "$path" ]]; then
                    analysis+=("$path")
                    continue
                fi ;;
            src/rocky/*|src/apps/rocky_benchmark/*|src/apps/shared/*|build/rocky-benchmark/*.h|build/patches/*|build/analysis/*baseline|\
            *CMakeLists.txt|*.cmake|vcpkg*|.clang-tidy|.devcontainer/*|build/*radxa*.sh) ;;
            *) continue ;;
        esac
        # Header, toolchain and source-set changes can affect arbitrary translation units.
        analysis=(check)
        break
    done < "$run/changed"
    if (( ${#analysis[@]} )) && [[ "${analysis[0]}" != check ]]; then analysis=(affected "${analysis[@]}"); fi
else
    run_step release-clean cmake --build "$release" --target clean
    run_step build bash build/build-radxa.sh
fi
run_suite release "$release"

if [[ "$mode" != quick ]]; then
    coverage="$cache/coverage"
    [[ "$(realpath -m "$coverage")" != "$(realpath "$release")" ]] || { echo "Coverage requires a separate tree"; exit 1; }
    run_step coverage-configure env ROCKY_RADXA_BUILD_DIR="$coverage" ROCKY_RADXA_INSTALL_DIR="$cache/coverage-install" \
        ROCKY_ENABLE_GCC_WARNINGS=OFF bash build/configure-radxa.sh -DROCKY_TEST_QEMU=ON -DROCKY_CI_COVERAGE=ON \
        -DVCPKG_MANIFEST_INSTALL=OFF -DVCPKG_INSTALLED_DIR="$release/vcpkg_installed"
    run_step coverage-build cmake --build "$coverage" --clean-first --target rocky_tests
    # Delete counters from previous runs only in the dedicated instrumented tree.
    find "$coverage/src/rocky" "$coverage/src/tests" -name '*.gcda' -type f -delete
    run_suite instrumented "$coverage"
    mkdir "$run/coverage"
    run_step coverage gcovr --gcov-object-directory "$coverage" -j "${CMAKE_BUILD_PARALLEL_LEVEL:-4}" \
        --gcov-executable aarch64-linux-gnu-gcov \
        -r "$PWD" --filter 'src/rocky/' --exclude 'src/rocky/(contrib|tinyxml)/' \
        --json-summary "$run/coverage/summary.json" --txt "$run/coverage/report.txt" \
        --html-details "$run/coverage/index.html" --print-summary "$coverage/src/rocky" "$coverage/src/tests"
    jq -e '.line_total > 0 and .line_covered > 0' "$run/coverage/summary.json" >/dev/null ||
        { echo "Empty engine coverage report" >&2; exit 1; }
    tail -4 "$run/coverage.log"
fi

if (( ${#analysis[@]} )); then
    export ROCKY_BUILD_PANEL_SUPERVISOR=1
    export ROCKY_PANEL_QT_INCLUDE="${ROCKY_PANEL_QT_INCLUDE:-$cache/panel-qt-6.4.2/usr/include/aarch64-linux-gnu/qt6}"
    if [[ "$mode" != quick ]]; then export ROCKY_CI_CLEAN_DISPLAY=1; fi
    run_step display-build bash build/build-radxa-wsi-layer.sh
    run_step analysis bash build/analyze-radxa.sh "${analysis[@]}"
else
    echo "No in-scope production C++ changes against $base. Static analysis skipped."
fi
check_inputs
if [[ "$mode" == hardware ]]; then
    run_step hardware bash build/verify-radxa-hardware.sh "$2"
    check_inputs
fi
echo "PASS $mode. Reports in $run"
