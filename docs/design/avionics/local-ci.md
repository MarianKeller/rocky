# Local Rocky CI

Run from the repository root in the RK3588 devcontainer. Rebuild the image after changing tool pins.
Use the populated board sysroot and matching target Qt headers described in
[Radxa static analysis](static-analysis.md). The first invocation can fetch dependencies, StrictDoc and the
NGA EGM96 grid used by the projection tests. The grid is checked against a pinned SHA-256 on every run.
For offline runs, populate those caches first. No command schedules a hosted workflow or pushes changes.

| Use | Command |
| --- | --- |
| Local edits | `bash build/local-ci.sh quick` |
| Review the last commit and local edits | `ROCKY_CI_BASE=HEAD^ bash build/local-ci.sh quick` |
| Before merging | `ROCKY_CI_BASE=$(git merge-base HEAD main) bash build/local-ci.sh full` on a feature branch |
| Dedicated Radxa with an idle X server | `bash build/local-ci.sh hardware rock@radxa` after configuring the board below |

Each run records the current commit and comparison revision, checks the requirements and exports a private
StrictDoc site. The default comparison is against HEAD, so a clean checkout needs an explicit base to review
committed changes with quick mode. Set the base to the merge base for a branch review.
Working tree changes are included. Keep the sources stable while collecting coverage and diagnostics.
Only one invocation may use the CI trees at once.

## What runs

- Quick incrementally builds `rocky_tests`, runs its default Catch suite via CTest and QEMU, and checks
  affected production translation units with the [three analyzers](static-analysis.md). Headers, deleted
  sources, WSI patches and build changes can trigger full analysis. With no relevant changes the script
  reports a skip. Tests and out-of-scope applications do not count as production analysis inputs.
- Full installs the Release build, runs the same suite, then rebuilds and tests with GCC coverage in
  a separate directory. It clears old execution counters there and reports engine line, function and
  branch counts with gcovr. The filter excludes the demo, tests, contrib and tinyxml. Coverage must be
  nonempty. Review the counts and missed paths when changing behavior. There is no percentage threshold.
  It builds the display stack and runs all configured analyzers over the entire Release scope.
- Hardware includes full, then stages the current library and executables into a private directory on
  the board, runs the tests natively and verifies an offline camera replay. It removes its deployment
  on exit and keeps the reports locally. It refuses to benchmark alongside a competing Rocky display.
- All modes fail for a missing test suite, test failure or a failed required step. The QEMU suite may warn
  and return early from Vulkan traversal when no graphics device is present. The board test rejects that
  skip. Catch cases explicitly tagged hidden remain opt-in. The test binary can also be run directly.
  These runs do not establish MISRA compliance, structural coverage objectives or airworthiness.

The log prints a fresh directory under `${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa/ci`. Look for
`release.xml`, `release.log`, `review/html/index.html`, `coverage/index.html`, `coverage/summary.json` and
`analysis-directory` as applicable. The latter points to the CodeChecker reports, including `html/index.html`.
The CTest XML represents one executable. The log shows individual Catch cases, warnings and totals.
Control parallelism with `CMAKE_BUILD_PARALLEL_LEVEL` and `ROCKY_ANALYSIS_JOBS`.

## Board setup

Use noninteractive SSH with a verified host key. An optional `ROCKY_CI_SSH_CONFIG` selects an absolute
SSH config path without spaces. The remote user needs rsync, Python 3, the Mali Vulkan ICD and a writable
home cache. After a successful full install, the following runs only the native suite without claiming
benchmark results or taking over the screen.

```bash
cache="${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa"
export ROCKY_CI_REPORT_DIR="$(mktemp -d "$cache/ci/board.XXXXXXXX")"
export ROCKY_CI_PROJ_GRID="$cache/proj-data/us_nga_egm96_15.tif"
bash build/verify-radxa-hardware.sh --tests-only rock@radxa
```

For the hardware tier set `ROCKY_CI_RADXA_MAP` to an absolute board-local map file with appropriate terrain.
Set `RADXA_DISPLAY` and optionally `RADXA_XAUTHORITY` for the board's X server. Match the available display
with `ROCKY_CI_RADXA_WIDTH` and `ROCKY_CI_RADXA_HEIGHT` (defaults 1920 by 1080). Select the benchmark
using `ROCKY_CI_RADXA_SITE` (default innsbruck), `ROCKY_CI_RADXA_FRAMES_PER_LEG` (180) and
`ROCKY_CI_RADXA_REPLAYS` (2). The default timeout is 300 seconds per board executable.

The verifier checks frame counts, order, dimensions, monotonic timing and evidence of elevation on every replay.
It evaluates moving frame wall time and return intervals against `ROCKY_CI_RADXA_MAX_FRAME_MS` (60)
and peak benchmark process RSS against `ROCKY_CI_RADXA_MAX_RSS_MIB` (1024). These are configurable
development checks. They cannot demonstrate complete terrain coverage, physical display latency, memory
isolation or integrated system budgets. Retain the workload, inputs and raw data with the result.
