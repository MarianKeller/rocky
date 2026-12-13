# Rendering audit · Rocky and Slughorn

Source audit at `26f8a972`, 2026-12-12. **Rocky uses Slughorn for vector overlays. The aviation
benchmark draws the chart text, aviation symbols and inset scale through a separate Vulkan pipeline.**
**Next implementation decision.** Use Slughorn consistently for Rocky's flight-demo text and vector
symbology. Start with B612 lettering. The old paths are comparison controls during migration.

The [execution report](demo-validation.md) records the implemented shared renderer and its Radxa runs.
The inventory below describes the original comparison baseline.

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

## Local feasibility check · 2026-12-12

Two transient x64 CPU probes used the repository assets. This checks packing and the scale of the
current text. It provides no Vulkan image comparison, scanout result or Mali timing.

1. With MSVC 14.44, the installed slughorn.lib and FreeType, compile the pinned
   `slughorn/freetype.hpp` implementation in one private translation unit. The header came from the
   matching SDK source tree for this probe. The installed package currently omits it. The initial
   default toolset failed to link STL symbols. The explicit matching toolset and a separate build
   from the pinned SDK source gave the same counts. Keep toolset identity in the build manifest.
2. Open [B612 Regular][b612] with FreeType, enumerate its charmap, load every codepoint into a
   2048-texel-wide Slughorn atlas, add a named Canvas circle and build once. Check returned metrics
   for drawable entries and look up the symbol by name. Results for this specific library and width:

| Measurement | Result |
| --- | ---: |
| Mapped codepoints | 592 |
| Drawable entries with positive dimensions and finite advance | 588 |
| Entries with no outline | 4 |
| Decomposition or drawable lookup failures | 0 |
| Named test symbol found | Yes |
| Curve / band payload | 360448 / 581632 bytes |
| Total texture bytes | 920 KiB |

The font SHA-256 is `139dce659100a83bf95b48474696e448bee95631ef84fd3d0437ced2bf33cf73`.
This excludes metadata, alignment, staging and GPU allocation overhead. A single circle is a packing
check. Validate the entire symbol set, generated metrics and rendered contours separately.
The font includes degree, prime, true minus and German umlauts. It lacks U+FFFD. Treat missing
required characters as explicit data errors. Do not rely on a font replacement character.

3. Read the [current VSG atlas][vsgb] with VSG. For each level-zero glyph rectangle account for the
   reversed vertical UV direction and count the vertical span of positive signed-distance samples.
   Multiply the layout height by the ratio of ink rows to texture rows. For H and 0, the positive
   span is 35 of 49 rows. At the chart's 14 px layout scale that implies about **10 px of ink**.
   Lowercase a is about 7.4 px. The minus sign is about 0.82 px thick. Filtering, display scale and
   subpixel phase affect actual output. Verify the estimated sizes on native captures.

Switching the shader alone would leave small strokes vulnerable. B612's unhinted H is 0.76 em high.
For a first approximation divide the requested capital height by 0.76, then measure the resulting
digits, accents and stroke coverage. A 39 px operational capital suggests about 51.3 px/em on the
nominal Model 1 trial. Recompute using physical pitch and viewing distance for the HDMI control.
Report fewer optional labels if needed. Never fit the same density by shrinking critical text.

## Target architecture

Use one **Slughorn coverage path inside Rocky's VSG/Vulkan renderer** for the demo's geographic
lettering, symbols, linework and vector annotations. Include airspace boundaries, route and ownship
marks, task sectors, screen-space synthetic-vision annotations and the glide inset scale and outline.
The same evaluator can have different projection, clipping, masking and depth policies. Do not drape
screen-fixed glyphs through the terrain decal projector. Terrain, imagery, relief samples and 3D
volume meshes keep their surface rendering. The proposed
[protected host processes](failure-response.md#protected-display-proposal) own instrument and alert
rendering independently of Qt 6.
Leave unrelated clients of the generic ImGui LabelSystem undisturbed.

### Asset preparation

- Extend [the SDK recipe][recipe] and provider checks to expose the matched FreeType header to a
  **host-side** compiler. Include the implementation once, link FreeType explicitly and keep SDK and
  font headers private. Run the compiler on the build host when cross-compiling for ARM64. Never depend
  on a vcpkg buildtrees path or run a target binary as a generator. Supply a verified prebuilt asset
  if the host tool is unavailable. Test installed package, explicit source and pinned download.
- Generate versioned, deterministic pages from B612 and reusable named Canvas shapes. Use separate
  namespaces for font face, glyph and symbol keys. Preserve baseline, advance, bearings, ink bounds,
  units, composite layers and empty advances. Keep a shaping step before glyph selection. The SDK
  codepoint helper alone cannot represent arbitrary shaped glyph IDs. For the initial repertoire,
  validate the supported mappings and combinations. For shaped runs map actual glyph indices to the
  compiled outlines, including substitutions, offsets and clusters. Fail unsupported required runs.
- Store the curve and band formats, width, row addressing, transforms, glyph/shape records, generator
  version, font and style hashes, licenses and checksum. Validate finite values, bounds, counts, byte
  lengths, IDs and texture capacities before activation. Test deterministic rebuilds and corrupted inputs.
  Keep immutable pages shared across views and independent of regional feature data. Draw changing
  distances and labels from resident runs or glyphs without generating textures on the frame thread.

### Screen-space integration

- Factor the reusable data contract from [SlugAdapter][adapter]. Carry per-shape EM bounds, band
  transform and texture addressing into an immutable GPU table. Use tightly bounded instanced quads
  with antialias padding, transform, color, shape index and clip identity. Keep feature IDs in the
  corresponding pick snapshot. Retire a page only after its final submitted use. Never rebuild a
  font atlas for a changed zoom, text value or aircraft pose.
- Share [rocky.slug.glsl][shader] through the shader build path. Feed `slug_Render` the local coordinates,
  true derivative footprint in EM units per physical pixel, band parameters, textures and width log2.
  Validate axis inversion, rotated and mirrored transforms, edge padding, winding, counters, small
  strokes and blend convention. Test the existing stroke evaluator or compiled filled contours for
  casings. Preserve semantic order even when batching by page. No second handwritten curve evaluator.
- Compile repeated line, ring, dash and tooth shapes as templates. Generate georeferenced placements
  from accepted source paths, preserving dash phase across tile boundaries, runway bearing, joins,
  scale and clipping. Bound dynamic path updates. Reuse the same vector evaluator for simple and
  complex marks. Keep the canonical geometry for containment and picking. A terrain sample grid or
  physical 3D wall still requires a different geometric representation.
- Use [interactive plan packages][packager] with `--interactive-plan` and the matching openAIP snapshot.
  Avoid baking a second set of glyphs or aviation marks into chart tiles. Inventory any remaining baked
  geographic names and exclude them at packaging when runtime text is enabled. Report effective paths
  and duplicate feature IDs for each view. Detect a missing or incompatible library before publication.
  Reject incomplete mandatory content visibly. Never silently substitute raster, SDF, ImGui or a solid
  stroke. Preserve an explicit entire previous build for rollback during evaluation.

## Controlled experiment

Freeze three **separate captures**. Keep the old implementation only as a control during migration.

| Run | Purpose |
| --- | --- |
| A · current demo | Record the original 11/14 layout, motion and visibility defects. |
| B · calibrated control | Correct sizes on the existing path. Freeze text, intended ink, anchors, style and workload. |
| C · unified Slughorn | Replay B with Slughorn for all in-scope drawing. First compare isolated text, then the full scene. |

Compare A/B for size, B/C for contour quality and cost. Lock the same glyph sequence, target ink
height and subpixel origins for the isolated comparison. Then allow native metrics and placement for
a complete operational comparison. Compare each to independent outline and chart fixtures. Include
H, 0/O, I/l/1, minus, degree, decimal, umlauts, units, two-line limits, holes, thin strokes, tightly
spaced marks, dense Vienna and Alpine passes. Log fractional 0.25 px pan phases, slow turns, repeated
zoom transitions, resize and static frames. Check sign survival, stem continuity, baseline stability,
clipped accents, selection, legibility, label churn and position residuals separately.

Alternate run order on the RK3588. Measure CPU layout, record and upload work, GPU timing when
available, atlas residency, overdraw, complete visible intervals, temperature and power. Require
V-10–12, D03, D06 and D08 evidence. Inspect native crops and motion sequences on the physical panel.
Fail on lost meaning, silent fallback or a missed mandatory deadline. If C misses, profile and improve
the common implementation, bound optional density or report the blocker. Keep the prior control
available until the unified candidate passes. Then retire the parallel demo paths. See
[implementation step 06](demo-implementation-plan.md).

[b612]: ../../../data/fonts/b612/B612-Regular.ttf
[vsgb]: ../../../data/fonts/b612/B612-Regular.vsgb
[packager]: ../../../build/rocky-benchmark/prepare-map-colors.py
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
