# Radxa static analysis

Use this profile for early defect detection and MISRA C++:2023 review. It uses stock open-source tools.
A passing run means the selected tools covered the selected translation units and found no new High or
Critical report hashes relative to the supplied baseline. It does not establish rule coverage, compliance,
tool qualification, airworthiness or DO-178C verification credit. No custom MISRA rules are implemented.

## Reproduce the build

Use the RK3588 devcontainer. Rebuild the image when the tool pins change. Populate the Radxa sysroot
and stage the matching ARM64 Qt headers as described in the [four-plane trial](demo-validation.md).
The full profile requires QtPage as well as the supervisor and overlay. Run from the repository root.
Set `qt_stage` to the unpacked target qt6-base-dev package. The example uses the bench cache location.

```bash
set -eo pipefail
cache="${XDG_CACHE_HOME:-$HOME/.cache}/rocky-radxa"
qt_stage="$cache/panel-qt-6.4.2"
export ROCKY_BUILD_PANEL_SUPERVISOR=1
export ROCKY_PANEL_QT_INCLUDE="$qt_stage/usr/include/aarch64-linux-gnu/qt6"
export ROCKY_ENABLE_GCC_WARNINGS=ON
mkdir -p "$cache/analysis"
bash build/configure-radxa.sh
bash build/build-radxa.sh 2>&1 | tee "$cache/analysis/build.log"
bash build/build-radxa-wsi-layer.sh 2>&1 | tee "$cache/analysis/display-build.log"
```

The optional GCC profile adds conversion, shadowing, format, switch and related diagnostics privately to Rocky
targets. Missing return values fail compilation. Review the build logs separately. The CodeChecker baseline
does not cover GCC build warnings. Reconfigure with `ROCKY_ENABLE_GCC_WARNINGS=OFF` for routine builds.
Rebuild after changing source selection, generated headers, dependencies or target flags.

## Run the checks

| When | Command | Result |
| --- | --- | --- |
| Editing a source file | `bash build/analyze-radxa.sh scan src/rocky/TerrainGrid.cpp` | HTML for the listed translation units |
| Before merging | `bash build/analyze-radxa.sh check` | Full analysis and comparison to the repository baseline |
| Reviewing existing findings | `bash build/analyze-radxa.sh scan` | Full HTML and a candidate baseline in a fresh directory |
| Periodic deeper review | `bash build/analyze-radxa.sh ctu` | Cross-translation-unit Clang analysis outside the gate |

Pass multiple source paths for quick checks. Use the full profile after header, patch, build or configuration
changes. A partial scan cannot approve a merge or generate a baseline. CTU uses on-demand parsing and accepts
an optional list of translation units. A subset limits the definitions available across files.
Set `ROCKY_ANALYSIS_JOBS` to limit parallel workers. The default follows `CMAKE_BUILD_PARALLEL_LEVEL` or four.
Use a provisioned cross-build environment for pre-merge and periodic jobs. The hosted x64 jobs lack the board
sysroot and Qt staging area. No cloud service, CodeChecker server or running board is needed for analysis.

Each invocation prints its fresh directory under `$cache/analysis`. Preserve the revision, build logs, tool
versions, compilation database, reports, status, HTML and diff with the review. HTML contains source snippets.
Keep artifacts private. Capture local modifications separately when analyzing a dirty checkout.
For a local copy outside the container, copy the run's `html` directory to `build/analysis/results/`.
That location is ignored by Git. Native Linux storage substantially reduces repeated reads during report export.
The script checks the compilation databases against Ninja, verifies the detected architecture and compares
the expected file paths with each analyzer's current results. Any failure or skipped unit fails the gate.
CodeChecker also lists unselected GCC and Infer analyzers as missing. Only the three selected tools count here.
Only a zero exit from `check` passes. A diff exit of 2 reports new blocking findings. Check the stage and logs
for every nonzero exit, including build, tool, coverage and export failures.

## Scope and limitations

- The configured SDK, Slughorn adapter, benchmark programs, shared HUD, four panel sources and five patched
  WSI sources are in scope. Review the WSI selection whenever the patch series changes. Standalone examples,
  tests, tinyxml, contrib and other upstream WSI translation units are outside this profile. Headers are
  analyzed in the context of their includers. No analysis here covers shader execution, Python or the GPU.
- Clang Static Analyzer and clang-tidy use the GCC cross compiler's target, headers and sysroot. The script
  rewrites GCC's combined A76/A55 tuning to Cortex-A76 for Clang and makes the Release definition
  `-DNDEBUG=1` explicit to preserve it during CodeChecker argument filtering. Production flags are unchanged.
  The existing Slughorn adapter retains its separate C++20 mode. Review it separately from C++17 rules.
- The [clang-tidy configuration](../../../.clang-tidy) selects defect, conversion, allocation, recursion,
  portability and maintainability checks. The [devcontainer](../../../.devcontainer/Containerfile) pins
  LLVM 19, CodeChecker 6.29.3 and Cppcheck 2.10. Cppcheck uses the upstream ARM64 Linux LP64 platform
  description with unsigned plain char. Its preprocessor and compiler options approximate the target.
  The Cppcheck MISRA C add-on is outside this C++ workflow.
- Review bounded memory, allocation after initialization, recursion through callbacks, failure paths,
  integer and geographic precision, thread ownership, synchronization and worst-case timing independently.
  In particular, a clean allocation check cannot exclude allocations inside containers, Qt, VSG or drivers.

## Findings and baseline control

Use the [native CodeChecker comparison](https://codechecker.readthedocs.io/en/latest/web/diff/).
The reviewed file `build/analysis/radxa.baseline` is now empty. Any High or Critical report fails the gate.
Keep the empty file under version control. A hash can match more than one occurrence.
Lower-severity findings remain visible in HTML.
Review new diagnostics at every severity and investigate possible duplicates and false positives.
Record the checker, location, affected requirement, failure effect, disposition, evidence, owner and reviewer.
Keep any justification narrowly scoped. Revisit it when the code, tool or target changes.

For a trusted comparison in a review job, extract the baseline from the approved parent revision and supply
its path to `check`. Keep the baseline under separate review. Never regenerate it from the change being checked.
Use a full `scan` on a clean, trusted revision to prepare updates. Review `blocking.json` and compare
`candidate.baseline` to the previous file. Remove resolved hashes so a later reintroduction is detected.
Re-establish comparability when changing the tool versions, configuration, target profile or scope.

## Initial review on 2026-12-14

The initial baseline uses the C++ sources at `d957ea02` and the analysis profile at `dc6215b3`.
The Debian 12 cross-build used GCC 12.2, the Radxa sysroot and Qt 6.4.2 target headers. Each of the
three tools processed 131 Release translation units. There were 40 High reports, 38 distinct blocking
hashes and zero Critical reports. HTML also contains 871 Medium, 1,624 Low and 873 Style reports.
The fresh container reproduced the Release hashes and returned zero new blocking reports against them.
The checks below identify review priorities. They do not close findings.

| Area | Initial evidence and follow-up |
| --- | --- |
| Environment lookup | `Utils.cpp` passes `string_view::data()` to `getenv`. Check callers with sliced or unterminated views. |
| WSI image recycling | `free_image_found` asserts that a pixmap exists. Verify queue invariants under the status mutex. |
| Terrain and display | Cppcheck flags two array accesses. Recheck the bounds described below when dimensions or roles change. |
| Lifetime | Check ownership transfer in `NodePager.cpp`, `VSGContext.cpp`, `weejobs.h` and the model loader. |
| Optional values | Review camera and chart access paths first. Confirm lock and stop conditions for the two terrain workers. |

The WSI optional access appears only with assertions disabled. This is why the gate keeps the Release definition.
The supervisor allocates six poll entries for four roles plus the display and control descriptors. The role loop
addresses entries one through four. The terrain search bounds both neighbor coordinates to 0 through 47 before
indexing its 2,304 entries. These two warnings look like false positives under the current bounds. Both were visible in the initial run.
The terrain workers hold their respective mutexes across the wait predicate, stop check and pending-value access.

A temporary fixture exercised the unchanged comparison, a new null dereference, a missing include,
an out-of-scope selection and an empty database. CTU was exercised on a subset only. No regression
fixture or generated report is part of the production sources.

## Follow-up on 2026-12-14

The Release sources at `f356dfc0` were compared to an empty baseline. Clang Static Analyzer, clang-tidy
and Cppcheck each processed all 131 translation units. All 393 results were current. There were zero High
or Critical findings, 866 Medium, 1,617 Low and 873 Style reports. The separate baseline change removes
38 old hashes. No checker was disabled or suppressed. Use [local CI](local-ci.md) for subsequent checks.

| Area | Disposition and residual review |
| --- | --- |
| Models and paging | Use the queued future, transfer callback ownership and construct the reference-counted VSG logger. |
| Camera and layers | Check transition endpoints, tether and evaluated paint before use. Preserve failed status access behavior. |
| Terrain | Retain the mutex and stop predicate. Check pending values after wakeup and expose both search dimensions. |
| Display | Consume only available pixmaps and forward constructor arguments once. Iterate the bounded poll entries. |
| Chart and glide | Use integer repetition indices and retain geometry phase. Check drag state and trace paths before use. |
| Strings | Terminate sliced environment keys, reject embedded NULs and copy bounded cockpit text without splitting UTF-8. |

The initial findings included potential defects and paths already protected by external invariants.
The analysis alone cannot verify lifetime, timing, cancellation or display equivalence. Retain the independent
review and board checks for those behaviors. This is engineering evidence and leaves the formal verification
records unchanged.
