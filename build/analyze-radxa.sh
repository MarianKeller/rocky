#!/usr/bin/env bash
# Run in the RK3588 devcontainer after configuring and building all three Release trees.
set -euo pipefail

src="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cache="${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa"
core="${ROCKY_RADXA_BUILD_DIR:-$src/build/arm64-radxa-linux}"
wsi="$cache/wsi-layer"
jobs="${ROCKY_ANALYSIS_JOBS:-${CMAKE_BUILD_PARALLEL_LEVEL:-4}}"
export PATH="/opt/codechecker/bin:/usr/lib/llvm-19/bin:$PATH"

mode="${1:-scan}"
if (( $# )); then shift; fi
analyzers=(clangsa clang-tidy cppcheck)
options=()
case "$mode" in
    scan) ;;
    affected)
        (( $# > 0 )) || { echo "Specify the affected source files" >&2; exit 1; }
        baseline="$src/build/analysis/radxa.baseline"
        test -f "$baseline"
        ;;
    check)
        baseline="${1:-$src/build/analysis/radxa.baseline}"
        if (( $# > 1 )) || [[ ! -f "$baseline" || "$baseline" != *.baseline ]]; then
            echo "Expected a trusted CodeChecker .baseline file at $baseline" >&2
            exit 1
        fi
        shift "$#"
        ;;
    ctu)
        analyzers=(clangsa)
        options=(--ctu --ctu-ast-mode parse-on-demand)
        ;;
    *)
        echo "Usage: $0 scan [source.cpp ...] | affected source.cpp ... | check [trusted.baseline] | ctu [source.cpp ...]" >&2
        exit 1
        ;;
esac

: "${RADXA_SYSROOT:?Set RADXA_SYSROOT to the board sysroot}"
mkdir -p "$cache/analysis"
run="$(mktemp -d "$cache/analysis/$mode.XXXXXXXX")"
echo "Analysis directory: $run"
if [[ -n "${ROCKY_CI_REPORT_DIR:-}" ]]; then printf '%s\n' "$run" > "$ROCKY_CI_REPORT_DIR/analysis-directory"; fi
git -C "$src" rev-parse HEAD > "$run/revision"
reports="$run/reports"
database="$run/compile_commands.json"
clang-tidy --verify-config --config-file="$src/.clang-tidy"
printf '%s\n' "--config-file=$src/.clang-tidy" > "$run/tidy.args"

# Detect missing inputs before applying scope filters. The Ninja trees are independent of CMake's JSON export.
for dir in "$core" "$wsi/build" "$wsi/panel"; do
    ninja -C "$dir" -t compdb | jq -e --slurpfile db "$dir/compile_commands.json" '
        ([.[] | select(.command | contains(" -c ")) | .file] | sort) == ($db[0] | map(.file) | sort)
    ' >/dev/null || { echo "Incomplete compilation database in $dir. Reconfigure and build." >&2; exit 1; }
done

# Select the benchmark's shared-source variant and the patched WSI units.
# Clang rejects GCC's combined core tuning. Spell NDEBUG explicitly so CodeChecker retains Release semantics.
jq -es --arg src "$src" --arg root "$RADXA_SYSROOT" '
    [.[0][] | select((.file | startswith($src + "/src/rocky/") and (test("/(tinyxml|contrib)/") | not))
                     or (.command | contains("src/apps/rocky_benchmark/CMakeFiles/")))]
    + [.[1][] | select(.file | test("/(util/timed_semaphore|wsi/swapchain_base|wsi/(x11|headless)/" +
                                    "(shm_presenter|surface_properties|swapchain))[.]cpp$"))]
    + .[2]
    | if (["TerrainTilePager.cpp", "rocky_benchmark.cpp", "rocky_dem_benchmark.cpp", "Supervisor.cpp",
           "Overlay.cpp", "OverlayPaint.cpp", "QtPage.cpp", "PanelWindow.cpp", "ChartTouch.cpp",
           "timed_semaphore.cpp", "swapchain_base.cpp",
           "shm_presenter.cpp", "surface_properties.cpp", "swapchain.cpp"] - map(.file | split("/") | last)) != []
         or (["headless/surface_properties.cpp", "headless/swapchain.cpp",
              "x11/surface_properties.cpp", "x11/swapchain.cpp"] -
             map(.file | split("/") | .[-2:] | join("/"))) != []
      then error("Missing required Rocky, benchmark, WSI or panel sources. Build the Qt panel profile.") else . end
    | if (length != (map(.file) | unique | length)) or
         any(.[]; .command | (contains("/aarch64-linux-gnu-g++ ") and contains("--sysroot=" + $root + " ")
                              and contains(" -DNDEBUG ")) | not)
      then error("Expected unique AArch64 Release commands for this sysroot") else . end
    | map(.command |= (sub("-DNDEBUG "; "-DNDEBUG=1 ") | sub("-mcpu=cortex-a76[.]cortex-a55 "; "-mcpu=cortex-a76 ")))
' "$core/compile_commands.json" "$wsi/build/compile_commands.json" "$wsi/panel/compile_commands.json" > "$run/full.json"

if (( $# )); then
    # Explicit quick scans must cover every requested file. Headers require a full run.
    realpath -e -- "$@" > "$run/files"
    jq -e --rawfile names "$run/files" '
        ($names | split("\n") | map(select(length > 0)) | unique) as $files
        | map(select(.file as $path | $files | index($path)))
        | if length == 0 or length != ($files | length) then error("Source outside analysis scope") else . end
    ' "$run/full.json" > "$database"
else
    cp "$run/full.json" "$database"
fi

if [[ "$mode" != ctu ]]; then
    options=(--analyzer-config clang-tidy:take-config-from-directory=true
        "clang-tidy:cc-verbatim-args-file=$run/tidy.args" cppcheck:platform=/opt/codechecker/arm64-linux.xml)
fi
CodeChecker analyze "$database" -o "$reports" -j "$jobs" --analyzers "${analyzers[@]}" "${options[@]}" \
    2>&1 | tee "$run/analyze.log"

# An empty or skipped analysis can return success. Compare actual file identities for each requested tool.
CodeChecker parse --status --detailed -e json "$reports" > "$run/status.json"
jq -e '.tools | length == 1 and .[0].skipped == 0' "$reports/metadata.json" >/dev/null
jq -e 'length > 0 and all(.[]; .target == "aarch64-linux-gnu")' "$reports/compiler_info.json" >/dev/null
jq -e --slurpfile db "$database" --arg tools "${analyzers[*]}" '
    ($db[0] | map(.file) | sort) as $files
    | .analyzers as $results
    | .total_available_compilation_commands == ($files | length)
      and .total_analyzed_compilation_commands == ($files | length)
      and all($tools | split(" ")[]; $results[.] |
          (."up-to-date" | sort) == $files and .summary.failed == 0 and .summary.missing == 0 and .summary.outdated == 0)
' "$run/status.json" >/dev/null || { echo "Incomplete coverage. See $run/status.json" >&2; exit 1; }

# Both readers revisit the same sources. Run them concurrently, retaining HTML even on a failed comparison.
# CodeChecker parse returns 2 for existing findings. Only the comparison decides whether they are new.
(CodeChecker parse "$reports" -e html -o "$run/html" > "$run/html.log" || [[ $? == 2 ]]) &
html_pid=$!
trap 'wait "$html_pid"' EXIT
result=0
if [[ "$mode" == check || "$mode" == affected ]]; then
    CodeChecker cmd diff -b "$baseline" -n "$reports" --new --severity high critical 2>&1 | tee "$run/diff.log" || result=$?
elif [[ "$mode" == scan && $# == 0 ]]; then
    # Keep only blocking hashes in the native baseline. The complete findings remain available in HTML.
    : > "$run/empty.baseline"
    CodeChecker cmd diff -b "$run/empty.baseline" -n "$reports" --new --severity high critical -o json \
        > "$run/blocking.json" || [[ $? == 2 ]]
    jq -er 'if .version == 1 and (.reports | type == "array") then
                [.reports[].report_hash] | unique | join("\n")
            else error("Invalid CodeChecker output") end' "$run/blocking.json" > "$run/candidate.baseline"
    echo "Candidate baseline: $run/candidate.baseline"
fi
trap - EXIT
wait "$html_pid"
test -s "$run/html/index.html"
echo "HTML report: $run/html/index.html"
exit "$result"
