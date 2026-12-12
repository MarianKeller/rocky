#version 460
/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#pragma import_defines(ROCKY_HAS_ATMOSPHERE, ROCKY_HAS_SLUGHORN, ROCKY_RELATIVE_TERRAIN)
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
        float water = u_terrain.reliefStyle.w > 0.0 ? texture(u_colorTex, vary.uv).a : 0.0;
        vec3 surface = mix(terrainColor(vary.relief.x, vary.relief.y), vec3(0.24, 0.44, 0.56), water);
#ifdef ROCKY_RELATIVE_TERRAIN
        // A neutral contour follows the aircraft's height. Keep the higher side distinct from alert colors.
        float delta = vary.relief.w;
        float reach = (1.0 - smoothstep(10000.0, 15000.0, length(vary.vertexVs))) * (1.0 - water);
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
        if (u_terrain.reliefStyle.z > 0.0)
            outColor.rgb *= 1.0 - 0.20 * groundGrid(vary.grid) * supported * (1.0 - water);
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
