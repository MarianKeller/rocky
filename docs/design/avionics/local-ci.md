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
| Dedicated Radxa with the HDMI panel | `bash build/local-ci.sh hardware rock@radxa` after configuring the board below |

Each run records the current commit and comparison revision, checks the requirements and exports a private
StrictDoc site. The default comparison is against HEAD, so a clean checkout needs an explicit base to review
committed changes with quick mode. Set the base to the merge base for a branch review.
Working tree changes are included. Keep the sources stable while collecting coverage and diagnostics.
Only one invocation may use the CI trees at once. Full and hardware runs clean the Release,
coverage and panel targets before rebuilding. Quick runs remain incremental. The script compares
source paths, modification times and sizes before accepting results and before hardware staging.
This detects ordinary concurrent edits. It cannot detect restored timestamps with unchanged sizes
or changes to external dependencies. After an interrupted build or a header edit during compilation,
use a full run before deploying. An object written after a header edit may still contain the old layout.

## Refresh the Radxa raster dependencies

ABI 80 changes the Image layout. Rebuild consumers and refresh the pinned GDAL port before running the
panel profile. An existing release tree configured with manifest installation disabled will retain an
incompatible GDAL. For a container with a read-only vcpkg checkout or root-owned build trees, run this
once as the development user. The release tree remembers the writable paths. The coverage tree continues
to reuse the release dependencies.

```sh
ports="${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa/ports"
bash build/configure-radxa.sh -DVCPKG_MANIFEST_INSTALL=ON \
    "-DVCPKG_INSTALL_OPTIONS=--x-buildtrees-root=$ports/buildtrees;--x-packages-root=$ports/packages"
```

The [raster pool trial](cache-tour.md#fixed-visual-raster-storage-on-01790278) uses a Radxa-only GDAL
overlay and libpng. Recheck all payload release sites and the failure rollback when updating GDAL.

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
  the board, runs the tests natively and verifies an offline camera replay using the supervised display.
  It removes its deployment on exit and keeps the reports locally. It refuses to benchmark alongside
  a competing display server or Rocky display process.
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
Connect the 1200 by 1920 HDMI panel, stop any running display service and give the SSH user read and write
access to the primary DRM node. Set `ROCKY_CI_RADXA_DEVICE` if the node differs from `/dev/dri/card0`.
The supervisor takes exclusive DRM ownership and uses three hardware planes for scene, instruments and
the simulated alert overlay. Rocky renders through the headless Mali WSI into the supervisor's DMA-BUF
pool. `build/configure-radxa.sh` enables `ROCKY_HEADLESS_PANEL=ON`. Install the WSI layers and panel
supervisor before running the standalone hardware script. The installer publishes the headless layer
under `panel/share/vulkan` and the desktop layer under `share/vulkan`. The hardware runner stages
the headless layer for its replay. Select the benchmark using `ROCKY_CI_RADXA_SITE` (default hohenems),
`ROCKY_CI_RADXA_FRAMES_PER_LEG` (180) and `ROCKY_CI_RADXA_REPLAYS` (2). The default timeout is
300 seconds per test invocation or supervised replay.

The verifier checks frame counts, order, dimensions, monotonic timing and evidence of elevation on every replay.
It evaluates moving frame wall time and return intervals against `ROCKY_CI_RADXA_MAX_FRAME_MS` (60)
and peak benchmark process RSS against `ROCKY_CI_RADXA_MAX_RSS_MIB` (3584). The RSS override permits
stricter values only. `radxa-hardware/summary.json` reports the application timing and RSS limits.
`radxa-hardware/presentation.json` validates a matching KMS receipt for every frame, reports hidden and
visible receipts and confirms a sampled moving flip with both overlays available. Panel timestamps mark
kernel page-flip completion. Complete terrain coverage, optical latency, memory isolation and integrated
system budgets require dedicated verification.

Retain the workload, inputs and raw data with the result. For the proposed RKY-RT-022 workload use the
Bodensee scene with 1800 m prefetch. The RKY-V-54 cold and warm cache matrix is a separate planned test.

See the [native service and four-plane tour](demo-validation.md#native-rk3588-panel) for interactive
deployment. The standalone gate has three planes and no interactive touchscreen. The following
X11 numbers describe an earlier configuration.

## Hohenems memory comparison

On 2026-12-14 the Radxa CM5 ran the same Release executable and Bodensee map with only the offscreen
prefetch margin changed. Each native run used the Mali-G610 through the X11 WSI layer at 1200 by 1920
and two replays of 180 frames per leg. The supervised demo was stopped during each measurement and
restored afterward. The X server used a dummy output. These timings end at application return.

| Margin | Peak tiles | Peak RSS | Moving frames marked ready | Max frame | Max return interval |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1800 m | 6870 | 3094.8 MiB | 1080/1080 | 45.728 ms | 45.732 ms |
| 0 m | 78 | 507.5 MiB | 1045/1080 | 33.098 ms | 33.106 ms |

The 1800 m run failed the original 1024 MiB process limit. The retained capture fits the proposed
[standalone RSS ceiling](platform-budget.md#proposed-isolated-map-replay-limit) with 489.2 MiB to spare.
Both original captures were retained and evaluated again on copies. The peak comparison accepted
3,670,016 KiB and rejected one additional KiB. Readiness is the renderer's paging flag for the sampled
frame. It cannot establish native DEM accuracy or completeness. The higher RSS accompanied substantially
more resident terrain tiles. This comparison does not isolate individual allocation owners.

The executions used the renderer sources at `f356dfc0` and the test suite at `542730e0`. One process per
setting is insufficient for the planned cold and warm matrix. No integrated P1 result follows from these runs.
