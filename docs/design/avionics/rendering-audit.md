# Rendering audit · Rocky and Slughorn

Source audit at `26f8a972`, 2026-12-12. **Rocky uses Slughorn for vector overlays. The aviation
benchmark draws the chart text, aviation symbols and inset scale through a separate Vulkan pipeline.**
There is no reason to add the same SDK to the project twice. The useful experiment is whether a small,
reusable screen-space symbol atlas improves legibility or cost on the RK3588.

## Evidence by path

| Scope | Code to follow | Finding |
| --- | --- | --- |
| Build | [Option][opt], [resolver][resolve], [pin][pin], [target][cmake] | VSG support defaults on. Check package and flags. |
| Adapter | [Header][adapter], [implementation][impl] | C++17 input, isolated C++20 Canvas producer, packed curves and bands |
| Decals | [SlugSystem][system], [DecalSystem][decals], [shader][shader] | Atlas resources, descriptors and shader evaluation |
| Other consumers | [Terrain vectors][terrain], [SlugPass][pass], [demo][demo] | Tile textures, extra pass and city benchmark |
| Generic labels | [LabelSystem][labels] | ImGui font and image handling in this path |
| Aviation view | [PlanChart][chart], [renderer][render], [inset][inset] | VSG layout, distance atlas and shape batches |

- `ROCKY_SUPPORTS_SLUGHORN` defaults to ON. VSG builds set `ROCKY_HAS_SLUGHORN` when enabled.
  The resolver accepts an override, an installed target or a verified download. The recipe pins **0.0.2**
  at `1e09656e5fe2da7a24c164fe8697187ebf28f673`. Local Windows cache and staged Version.h indicate
  support. That does not identify a live board process. The host-visible ARM cache has no confirming entry.
  The devcontainer uses a separate build volume. No running ARM binary or GPU capture was verified here.
- The [upstream SDK][sdk] prepares curves. The consuming application supplies the graphics pipeline.
  The [pinned FreeType backend][ft] exists upstream. The [local recipe][recipe] installs slughorn,
  canvas, render and serial headers. It does not install freetype.hpp or link FreeType for this backend.
  The Rocky adapter includes canvas, render and serial. No FreeType Slughorn consumer was found in src.
  VSG loading a font through FreeType elsewhere cannot establish Slughorn glyph rendering.
- [Overlay semantics][support] matter. The requested Vector mode can fall back to Raster. Some unsupported
  styles produce simplified geometry with warnings, including loss of stipple. An airspace drawn solid
  in place of its required broken boundary is a semantic defect. Count actual backend, omitted styles,
  failed shapes, reduced bands and fallback reason per view. A log message alone cannot satisfy MAP-013.
- The [Tokyo measurements][tokyo] exercise city overlays. Neither their timings nor the presence of
  `rocky_demo_slughorn` establish a benefit for aircraft labels, the chart or Mali.

### Flight demo trace

1. [rocky_benchmark.cpp][bench] sets up a [projected plan view][plan]. The background uses the
   terrain pager as a plane. The interactive feature layer uses `planFeatures` GeoJSON.
2. `PlanChart` loads each label through `PlanChartRenderer::layout` at nominal size 14, the heliport
   H at 11. `WindowImGuiHUD` retains control handling and installs a native draw callback. The label
   geometry drawn here is independent of ImGui's TTF rendering. The benchmark still gates the inset
   on ImGui. Inspect the active configuration before comparing screenshots.
3. `PlanChartRenderer` reads `B612-Regular.vsgb`, decodes codepoints and uses `vsg::StandardLayout`.
   Glyph quads sample a signed-distance atlas in fragment mode 3 with derivative smoothing. Unsupported
   codepoints can become a question mark. This is unacceptable for a required identifier or unit.
4. `PlanChart::symbol` and helpers draw lines, circles, polygons, rectangles and occasional glyphs.
   The renderer uses analytic edge tests and triangle geometry. `GlideInset::draw` calls the same
   text path for its scale. None of these calls builds a Slughorn atlas.
5. The chart queries an R-tree, sorts visible indices, and tries three anchors with prior-slot preference.
   Each clearance test scans the occupied boxes. Each frame generates vertices and indices. Recording
   maps a command-buffer-specific allocation, copies both arrays and unmaps. Pipeline setup may wait on
   first use or a render-pass change. These are **profiling candidates**, with no measured ranking yet.

## Controlled experiment

Keep the current path as the visual and timing control. Use the same input IDs, placements, B612 file,
ink heights, projection, clipping, resolution and opacity in every run. Compare independently:

| Variant | Change | Question |
| --- | --- | --- |
| A | Current glyph atlas and analytic primitives | Baseline costs and defects |
| B | Retain atlas, batch static symbol templates and instance transforms | Can we cut CPU work and upload bytes? |
| C | Slughorn only for selected complex, repeated symbols | Does curve evaluation improve edges at acceptable cost? |
| D | Optional isolated Slughorn B612 outline trial | Is there a measured glyph defect left after B and calibration? |

For C, use validated unit-space shapes, cache one curve/band resource per symbol library revision and
store per-instance transform, ink, selection and feature ID. Reuse the private adapter where possible.
Add a screen-space consumer, bypassing terrain projection. Keep simple circles and lines on B. Keep
dash phase, airspace teeth, holes and runway orientation explicit. Bound atlas allocations and descriptor
counts. Validate overflow, order and lifetime on device reset. Do no curve decomposition per frame.

Only try D if A/B fail an identified visual requirement. Prefer an offline font compiler using the pinned
backend. Verify the provider and license, glyph coverage, shaping, metrics, kerning, missing glyph policy
and generated asset hashes. Keep placement and picking independent of rasterization. A font outline
backend alone does not provide text shaping. Keep Qt instrument text on the Qt side.

Alternate A/B/C order on the physical RK3588. Include Vienna density, Alpine valleys, near-parallel thin
strokes, 0.25 px pan steps, rotation, repeated zoom thresholds and both native mounts. Log CPU update
and record time, uploads, atlas bytes, GPU timestamps if supported, overdraw estimates, visible frame gaps,
power and temperature. Compare matched frames for identity, casing, stroke gaps, shape, measured heights,
motion residuals and selection. Reject any lost meaning, stale sample, wrong pick or D03/D08 regression.
Only promote a variant for a repeatable improvement beyond baseline run variation, with a working
fallback and equivalent evidence. Keep A or B if inconclusive. Record the decision separately for glyphs
and symbols. See the [implementation plan](demo-implementation-plan.md).

[opt]: ../../../CMakeLists.txt
[resolve]: ../../../cmake/ResolveSlughorn.cmake
[pin]: ../../../vcpkg-ports/slughorn/slughorn-version.cmake
[recipe]: ../../../vcpkg-ports/slughorn/CMakeLists.txt
[cmake]: ../../../src/rocky/CMakeLists.txt
[adapter]: ../../../src/rocky/vsg/ecs/slug/SlugAdapter.h
[impl]: ../../../src/rocky/vsg/ecs/slug/SlugAdapter.cpp
[system]: ../../../src/rocky/vsg/ecs/SlugSystem.cpp
[decals]: ../../../src/rocky/vsg/ecs/DecalSystem.cpp
[shader]: ../../../src/rocky/vsg/shaders/rocky.slug.glsl
[terrain]: ../../../src/rocky/vsg/terrain/TerrainVectorTexture.cpp
[pass]: ../../../src/rocky/vsg/ecs/SlugPass.cpp
[demo]: ../../../src/apps/rocky_demo_slughorn/rocky_demo_slughorn.cpp
[labels]: ../../../src/rocky/vsg/ecs/LabelSystem.cpp
[chart]: ../../../src/apps/rocky_benchmark/PlanChart.cpp
[render]: ../../../src/apps/rocky_benchmark/PlanChartRenderer.cpp
[inset]: ../../../src/apps/rocky_benchmark/GlideInset.cpp
[bench]: ../../../src/apps/rocky_benchmark/rocky_benchmark.cpp
[plan]: ../../../src/apps/rocky_benchmark/FlightMapView.cpp
[support]: ../../slughorn.md
[tokyo]: ../slughorn-pr269-tokyo-benchmark.md
[sdk]: https://github.com/AlphaPixel/slughorn
[ft]: https://github.com/AlphaPixel/slughorn/blob/1e09656e5fe2da7a24c164fe8697187ebf28f673/slughorn/freetype.hpp
