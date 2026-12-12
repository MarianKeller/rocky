#version 460
/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#pragma import_defines(ROCKY_HAS_ATMOSPHERE, ROCKY_HAS_SLUGHORN, ROCKY_RELATIVE_TERRAIN)
#pragma import_defines(ROCKY_RELIEF_MATERIAL, ROCKY_ENHANCED_RELIEF, ROCKY_RELIEF_DEPTH)
#pragma import_defines(ROCKY_GROUND_DETAIL, ROCKY_METRIC_GRID, ROCKY_GRAIN_LIGHT, ROCKY_GRAIN_STANDARD, ROCKY_GRAIN_STRONG)
#define ROCKY_SLUG_DISTANCE_STROKES

#pragma include "rocky.defines.h.glsl"
#pragma include "rocky.viewdependentstate.glsl"
#pragma include "rocky.lighting.glsl"
#pragma include "rocky.atmo.glsl"
#pragma include "rocky.debug.frag.glsl"
#pragma include "rocky.frustumgrid.h.glsl"
#pragma include "rocky.decal.h.glsl"
#pragma include "rocky.terrain.vector.glsl"

layout(push_constant) uniform PushConstants {
    mat4 projection;
    mat4 modelview;
} pc;

// inter-stage interface block
layout(location = 0) in Varyings {
    vec2 uv;
    vec2 vectorUV;
    vec3 normalVs;
    vec3 vertexVs;
    vec3 lookWs;
    vec3 cameraWs;
    vec3 sunDirEcef;
    float discardVert;
    vec4 relief;
    vec2 grid;
#ifdef ROCKY_GROUND_DETAIL
    vec2 metres;
#endif
} vary;

// uniforms (TerrainState.h)
layout(set = DESCRIPTOR_SET_GLOBAL, binding = BINDING_TERRAIN_SETTINGS) uniform TerrainSettings {
    vec4 backgroundColor;
    float atmosphere;
    float lighting;
    float debugTriangles;
    float debugNormals;
    vec4 reliefStyle;
} u_terrain;

layout(set = DESCRIPTOR_SET_LOCAL, binding = BINDING_TERRAIN_COLOR) uniform sampler2D u_colorTex;

// outputs
layout(location = 0) out vec4 outColor;

// Elevation tints blended continuously, with stable relief from a northwestern light.
vec3 terrainColor(float elevation, float shade)
{
    vec3 low = vec3(0.29, 0.40, 0.25);
    vec3 high = vec3(0.64, 0.51, 0.36);
    vec3 ridge = vec3(0.82, 0.82, 0.77);
    vec3 base = mix(low, high, smoothstep(200.0, 2500.0, elevation));
    return mix(base, ridge, smoothstep(2200.0, 4100.0, elevation)) * (0.53 + 0.54 * shade);
}

#ifdef ROCKY_GROUND_DETAIL
// OpenSimplex2S 2D, adapted from KdotJPG (CC0), https://github.com/KdotJPG/OpenSimplex2
// The reference hash uses signed 64-bit products. Work in low/high words to avoid requiring shaderInt64.
uvec2 latticeProduct(int coordinate, uvec2 prime)
{
    uint lo, hi;
    umulExtended(uint(coordinate), prime.x, hi, lo);
    hi += uint(coordinate) * prime.y;
    if (coordinate < 0) hi -= prime.x;
    return uvec2(lo, hi);
}

// Reference seed zero. The gradient index uses just the low byte and the sign-extended upper six bits.
vec2 simplexGradient(ivec2 vertex)
{
    uvec2 key = latticeProduct(vertex.x, uvec2(0x9270C86Fu, 0x5205402Bu))
              ^ latticeProduct(vertex.y, uvec2(0x003817B5u, 0x598CD327u));
    uint lo, hi;
    umulExtended(key.x, 0xEEC546F5u, hi, lo);
    hi += key.x * 0x53A3F72Du + key.y * 0xEEC546F5u;
    uint index = ((lo ^ uint(int(hi) >> 26)) >> 1u) & 127u;
    const vec2 directions[24] = vec2[24](
        vec2( 0.38268343, 0.92387953), vec2( 0.92387953, 0.38268343),
        vec2( 0.92387953,-0.38268343), vec2( 0.38268343,-0.92387953),
        vec2(-0.38268343,-0.92387953), vec2(-0.92387953,-0.38268343),
        vec2(-0.92387953, 0.38268343), vec2(-0.38268343, 0.92387953),
        vec2( 0.13052619, 0.99144486), vec2( 0.60876143, 0.79335334),
        vec2( 0.79335334, 0.60876143), vec2( 0.99144486, 0.13052619),
        vec2( 0.99144486,-0.13052619), vec2( 0.79335334,-0.60876143),
        vec2( 0.60876143,-0.79335334), vec2( 0.13052619,-0.99144486),
        vec2(-0.13052619,-0.99144486), vec2(-0.60876143,-0.79335334),
        vec2(-0.79335334,-0.60876143), vec2(-0.99144486,-0.13052619),
        vec2(-0.99144486, 0.13052619), vec2(-0.79335334, 0.60876143),
        vec2(-0.60876143, 0.79335334), vec2(-0.13052619, 0.99144486));
    return directions[index % 24u];
}

// Unskew a lattice displacement and evaluate its compact radial kernel.
float simplexContribution(ivec2 vertex, vec2 delta)
{
    vec2 d = delta - (delta.x + delta.y) * 0.21132486540518713;
    float a = max(0.0, 2.0 / 3.0 - dot(d, d));
    float a2 = a * a;
    return (a2 * a2) * dot(simplexGradient(vertex), d);
}

// Select the diagonal pair and the two other possible contributors in the triangular lattice.
float openSimplex2S(vec2 p)
{
    vec2 skewed = p + (p.x + p.y) * 0.366025403784439;
    ivec2 base = ivec2(floor(skewed));
    vec2 f = fract(skewed);
    vec2 side = 2.0 * f - f.yx;
    ivec2 u = ivec2(1, 0), v = ivec2(0, 1);
    if (f.x + f.y > 1.0)
    {
        if (side.x > 1.0) v.x = 2;
        if (side.y > 1.0) u.y = 2;
    }
    else
    {
        if (side.x < 0.0) u.x = -1;
        if (side.y < 0.0) v.y = -1;
    }
    float total = simplexContribution(base, f)
                + simplexContribution(base + ivec2(1), f - 1.0)
                + simplexContribution(base + u, f - vec2(u))
                + simplexContribution(base + v, f - vec2(v));
    return total / 0.05481866495625118;
}

// Fade each octave before undersampling. Footprint is evaluated before any divergent branches.
float simplexBand(vec2 p, float footprint, float scale)
{
    float weight = 1.0 - smoothstep(0.20, 0.60, footprint / scale);
    if (weight <= 0.0) return 0.0;
    return weight * openSimplex2S(p / scale);
}

// Keep feature size fixed in world space. Rotate the middle octave to break up lattice alignment.
float groundDetail(vec2 p)
{
    vec2 dx = dFdx(p), dy = dFdy(p);
    float footprint = sqrt(max(dot(dx, dx), dot(dy, dy)));
    vec2 rotated = mat2(0.8, 0.6, -0.6, 0.8) * p;
    float value = 0.30 * simplexBand(p, footprint, 4.0)
                + 0.40 * simplexBand(rotated + vec2(71.0, 21.0), footprint, 16.0)
                + 0.30 * simplexBand(p + vec2(11.0, 59.0), footprint, 64.0);
#if defined(ROCKY_GRAIN_LIGHT)
    const float strength = 0.32;
#elif defined(ROCKY_GRAIN_STRONG)
    const float strength = 1.14;
#elif defined(ROCKY_GRAIN_STANDARD)
    const float strength = 0.76;
#else
    const float strength = 0.0;
#endif
    return 1.0 + clamp(strength * value, -0.55, 0.55);
}
#endif

#ifdef ROCKY_ENHANCED_RELIEF
// Linear-light tints under fixed northwest lighting. Signed openness distinguishes crests from enclosed terrain.
vec3 enhancedTerrain(float elevation, float shade, vec2 openness, float range)
{
    vec3 base = mix(vec3(0.19, 0.305, 0.12), vec3(0.38, 0.42, 0.19), smoothstep(200.0, 1300.0, elevation));
    base = mix(base, vec3(0.495, 0.385, 0.23), smoothstep(1200.0, 2050.0, elevation));
    base = mix(base, vec3(0.48, 0.425, 0.38), smoothstep(1950.0, 2750.0, elevation));
    base = mix(base, vec3(0.79, 0.785, 0.735), smoothstep(2600.0, 4100.0, elevation));

    // Suppress fine relief before it aliases. Keep a floor on illumination even in deep shadow.
    float fine = 1.0 - smoothstep(3500.0, 14000.0, range);
    float gain = 0.40 + 0.76 * shade + dot(openness, vec2(0.40 * fine, 0.46));
    vec3 surface = min(base * clamp(gain, 0.35, 1.45), vec3(0.91));
#ifdef ROCKY_GROUND_DETAIL
    // Limit highlights with a common multiplier so the terrain tint survives on bright slopes.
    float peak = max(max(surface.r, surface.g), surface.b);
    surface *= min(groundDetail(vary.metres), 1.0 / max(peak, 0.001));
#endif
#ifdef ROCKY_RELIEF_DEPTH
    // Bounded aerial perspective, independent of weather, heading and screen content.
    float distanceKm = max(0.0, range * 0.001 - 2.0);
    float haze = min(0.50, distanceKm / (distanceKm + 75.0));
    float luma = dot(surface, vec3(0.2126, 0.7152, 0.0722));
    surface = mix(surface, vec3(luma), 0.65 * haze);
    surface = mix(surface, vec3(0.41, 0.52, 0.62), haze);
#endif
    return surface;
}
#endif

// Analytic pixel coverage and a frequency fade avoid glitter when grid lines converge at the horizon.
float groundGrid(vec2 position)
{
    vec2 pixelWidth = fwidth(position);
    vec2 toLine = abs(fract(position + 0.5) - 0.5) / max(pixelWidth, vec2(0.00001));
    vec2 line = (1.0 - smoothstep(0.12, 0.95, toLine)) * (1.0 - smoothstep(0.075, 0.22, pixelWidth));
    line *= step(vec2(0.00001), pixelWidth);
    return max(line.x, line.y);
}

void main()
{
#ifdef ROCKY_HAS_SLUGHORN
    vec2 vectorDx = dFdx(vary.vectorUV);
    vec2 vectorDy = dFdy(vary.vectorUV);
#endif
    if (vary.discardVert > 0.0)
        discard;

    // sample the imagery color
    if (u_terrain.reliefStyle.x > 0.0)
    {
        float gridStrength = 0.20;
        float range = length(vary.vertexVs);
#ifdef ROCKY_RELIEF_MATERIAL
        vec4 material = texture(u_colorTex, vary.uv);
        float water = material.b * material.a;
#else
        float water = u_terrain.reliefStyle.w > 0.0 ? texture(u_colorTex, vary.uv).a : 0.0;
#endif
#ifdef ROCKY_ENHANCED_RELIEF
        // Transparent placeholders must give neutral relief, including while a parent is being replaced.
        vec2 openness = (material.rg * 255.0 - 128.0) * (material.a / 126.0);
        vec3 land = enhancedTerrain(vary.relief.x, vary.relief.y, openness, range);
        vec3 surface = mix(land, vec3(0.064, 0.212, 0.376), water);
        float rugged = max(abs(openness.x), abs(openness.y));
        gridStrength = mix(0.245, 0.09, smoothstep(0.05, 0.55, rugged)) * (1.0 - smoothstep(6000.0, 18000.0, range));
#else
        vec3 surface = mix(terrainColor(vary.relief.x, vary.relief.y), vec3(0.24, 0.44, 0.56), water);
#endif
#ifdef ROCKY_RELATIVE_TERRAIN
        // A neutral contour follows the aircraft's height. Keep the higher side distinct from alert colors.
        float delta = vary.relief.w;
        float reach = (1.0 - smoothstep(10000.0, 15000.0, range)) * (1.0 - water);
        float rate = fwidth(delta);
        float line = 1.0 - smoothstep(0.65, 1.8, abs(delta) / max(rate, 0.01));
        line *= smoothstep(0.01, 0.12, rate) * (1.0 - smoothstep(15.0, 40.0, rate));
        surface = mix(surface, surface * vec3(1.11, 0.81, 0.74), reach * smoothstep(-10.0, 40.0, delta));
        surface = mix(surface, vec3(0.98, 0.98, 0.94), reach * line * 0.85);
#endif
        // A partly invalid interpolation footprint provides no surface for this pixel.
        // Keep unknown terrain visibly distinct from both sky and legitimate relief.
        float supported = step(0.99999, vary.relief.z);
        float phase = fract((gl_FragCoord.x + gl_FragCoord.y) / 14.0);
        vec3 unknown = mix(vec3(0.24, 0.26, 0.30), vec3(0.43, 0.45, 0.49), step(0.70, phase));
        outColor = vec4(mix(unknown, surface, supported), 1.0);
#ifdef ROCKY_METRIC_GRID
        // Every fifth line remains legible beyond the fine grid's frequency cutoff.
        float grid = max(0.52 * groundGrid(vary.metres / 150.0), groundGrid(vary.metres / 750.0));
        outColor.rgb *= 1.0 - gridStrength * grid * supported * (1.0 - water);
#else
        if (u_terrain.reliefStyle.z > 0.0)
            outColor.rgb *= 1.0 - gridStrength * groundGrid(vary.grid) * supported * (1.0 - water);
#endif
    }
    else
    {
        vec4 texel = texture(u_colorTex, vary.uv);
        outColor = mix(u_terrain.backgroundColor, clamp(texel, 0, 1), texel.a);
    }
#ifdef ROCKY_HAS_SLUGHORN
    applyTerrainVectors(outColor, vary.vectorUV, vectorDx, vectorDy);
#endif

    vec3 normalVs = normalize(vary.normalVs);

    // debug normals
    outColor.rgb = mix(outColor.rgb, (normalVs + 1.0) * 0.5, u_terrain.debugNormals);

#if defined(ROCKY_HAS_ATMOSPHERE)
    vec3 ground_color = applyAtmoColorToGround(
        outColor.rgb, vary.vertexVs, vary.lookWs,
        vary.cameraWs, normalize(vary.sunDirEcef), u_renderParams.ellipsoidAxes);

    outColor.rgb = mix(outColor.rgb, ground_color, u_terrain.lighting * u_terrain.atmosphere);
#endif

    // PBR lighting
    if (u_terrain.reliefStyle.x == 0.0 && u_terrain.lighting != 0.0)
    {
        vec4 lit_color = applyLighting(outColor, vary.vertexVs, normalVs);
        outColor = mix(outColor, lit_color, u_terrain.lighting);
    }

    // Keep diagnostic frustum reads out of the ordinary terrain fragment path.
    if (u_debugTiles != 0.0)
        outColor.rgb = mix(outColor.rgb, frustumTileTestColor(gl_FragCoord.xy, vary.vertexVs), u_debugTiles * 0.35);

#ifdef ROCKY_HAS_DECALS
#ifdef ROCKY_HAS_SLUGHORN
    // Evaluate these in uniform fragment-shader control flow. rocky.decal.h.glsl
    // is also compiled into the compute culler, so the Slug evaluator accepts
    // explicit derivatives instead of using dFdx/dFdy/fwidth itself.
    vec3 vertexVsDx = dFdx(vary.vertexVs);
    vec3 vertexVsDy = dFdy(vary.vertexVs);
#endif
    applyDecals(
        outColor.rgb,
        vary.vertexVs,
#ifdef ROCKY_HAS_SLUGHORN
        vertexVsDx,
        vertexVsDy,
#endif
        normalVs,
        gl_FragCoord.xy);
#endif

    // show triangle outlines
    applyDebugTriangles(outColor, u_terrain.debugTriangles);
}
