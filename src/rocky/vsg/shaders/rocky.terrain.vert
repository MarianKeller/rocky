#version 450
/**
 * rocky c++
 * Copyright 2026 Pelican Mapping
 * MIT License
 */
#pragma import_defines(ROCKY_HAS_ATMOSPHERE, ROCKY_RELATIVE_TERRAIN, ROCKY_GROUND_DETAIL)

#pragma include "rocky.defines.h.glsl"
#pragma include "rocky.viewdependentstate.glsl"
#pragma include "rocky.lighting.glsl"
#pragma include "rocky.projection.glsl"

layout(push_constant) uniform PushConstants {
    mat4 projection;
    mat4 modelview;
} pc;

// input vertex attributes
layout(location = 0) in vec3 in_vertex_ts;
layout(location = 1) in vec3 in_up_ts;
layout(location = 2) in vec3 in_uvw;

layout(set = DESCRIPTOR_SET_LOCAL, binding = BINDING_TERRAIN_ELEVATION) uniform sampler2D u_elevationTex;

// rocky::TerrainTileDescriptors
layout(set = DESCRIPTOR_SET_LOCAL, binding = BINDING_TERRAIN_TILE) uniform TileData {
    mat4 elevationMatrix;
    mat4 colorMatrix;
    mat4 modelMatrix;
    mat4 vectorMatrix;
    float minHeight;
    float maxHeight;
    vec2 span;
    vec4 elevationStatus;
    vec4 geographicExtent;
} u_tile;

layout(set = DESCRIPTOR_SET_GLOBAL, binding = BINDING_TERRAIN_SETTINGS) uniform TerrainSettings {
    vec4 backgroundColor;
    float atmosphere;
    float lighting;
    float debugTriangles;
    float debugNormals;
    vec4 reliefStyle;
} u_terrain;

// inter-stage interface block
layout(location = 0) out Varyings {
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

// GL built-ins
out gl_PerVertex {
    vec4 gl_Position;
};


// in_uvw.w marker bits:
#define VERTEX_VISIBLE       1 // draw it
#define VERTEX_BOUNDARY      2 // vertex lies on a skirt boundary
#define VERTEX_HAS_ELEVATION 4 // not subject to elevation texture
#define VERTEX_SKIRT         8 // it's a skirt vertex (bitmask)
#define VERTEX_CONSTRAINT   16 // part of a non-morphable constraint


// Samples height and coverage. Complete textures take the hardware linear path.
vec2 heightAt(in vec2 uv)
{
    vec2 size = vec2(textureSize(u_elevationTex, 0));
    if (any(lessThanEqual(size, vec2(1.0))))
        return vec2(0.0);

    // Texel-level scale and bias allow us to sample the elevation texture
    // on texel center instead of edge.
    vec2 scale = vec2(u_tile.elevationMatrix[0][0], u_tile.elevationMatrix[1][1]);
    vec2 sampleUV = clamp(uv * scale + u_tile.elevationMatrix[3].st, vec2(0.0), vec2(1.0));
    vec2 elevc = (sampleUV * (size - 1.0) + 0.5) / size;

    float h;
    if (u_tile.elevationStatus.x != 0.0)
    {
        // A hardware linear sample cannot distinguish the reserved value from real high terrain.
        // Substitute the valid neighbor within each gathered row before interpolating.
        vec4 samples = textureGather(u_elevationTex, elevc);
        vec2 f = fract(elevc * size - 0.5);
        float bottom = samples.w == 1.0 ? samples.z :
            samples.z == 1.0 ? samples.w : mix(samples.w, samples.z, f.x);
        float top = samples.x == 1.0 ? samples.y :
            samples.y == 1.0 ? samples.x : mix(samples.x, samples.y, f.x);
        if (bottom == 1.0 && top == 1.0)
            return vec2(0.0);
        h = bottom == 1.0 ? top : top == 1.0 ? bottom : mix(bottom, top, f.y);
    }
    else
        h = texture(u_elevationTex, elevc).r;

    if (u_tile.maxHeight >= u_tile.minHeight)
        h = h * (u_tile.maxHeight - u_tile.minHeight) + u_tile.minHeight;
    return vec2(h, 1.0);
}

// Uses the center height when a neighbor lies beyond the available elevation coverage.
float heightOr(in vec2 uv, in float center)
{
    vec2 sampleHeight = heightAt(uv);
    return mix(center, sampleHeight.x, sampleHeight.y);
}

vec3 computeNormal_ts(in vec2 uv, in vec2 centerHeight)
{
    ivec2 size = textureSize(u_elevationTex, 0);

    if (centerHeight.y == 0.0)
        return vec3(0,0,1);

    // Measure derivatives over the rendered mesh scale. A finer DEM may otherwise light
    // features smaller than a triangle, making bands on the visible surface.
    vec2 demScale = vec2(u_tile.elevationMatrix[0][0], u_tile.elevationMatrix[1][1]);
    vec2 stepUV = min(vec2(0.5), max(vec2(u_terrain.reliefStyle.y * 0.5),
        1.0 / max((vec2(size) - 1.0) * demScale, vec2(1.0))));
    vec2 lo = max(vec2(0.0), uv - stepUV);
    vec2 hi = min(vec2(1.0), uv + stepUV);
    vec2 run = max((hi - lo) * u_tile.span, vec2(0.01));
    float dx = heightOr(vec2(hi.x, uv.y), centerHeight.x) - heightOr(vec2(lo.x, uv.y), centerHeight.x);
    float dy = heightOr(vec2(uv.x, hi.y), centerHeight.x) - heightOr(vec2(uv.x, lo.y), centerHeight.x);
    return normalize(vec3(-dx / run.x, -dy / run.y, 1.0));
}

mat3 computeTBN_ts(in vec3 n)
{
    vec3 t = normalize(cross(vec3(0,1,0), n));
    vec3 b = normalize(cross(n, t));
    return mat3(t, b, n);
}

void main()
{
    vec2 height = heightAt(in_uvw.st);
    vec3 position_ts = in_vertex_ts + in_up_ts * height.x;
    vec4 position_vs = pc.modelview * vec4(position_ts, 1.0);

    mat3 normalMatrix = mat3(transpose(inverse(pc.modelview)));

    vary.uv = (u_tile.colorMatrix * vec4(in_uvw.st, 0, 1)).st;
    vary.vectorUV = (u_tile.vectorMatrix * vec4(in_uvw.st, 0, 1)).st;
    vec3 normal = computeNormal_ts(in_uvw.st, height);
    vary.normalVs = normalize(normalMatrix * computeTBN_ts(in_up_ts) * normal);
    vary.relief = vec4(height.x, max(0.0, dot(normal, vec3(-0.43, 0.32, 0.844))), height.y, 0.0);
#ifdef ROCKY_RELATIVE_TERRAIN
    // Resolve eye-to-ground displacement along geodetic up, then remove the local curvature term.
    // Camera-relative vectors avoid subtracting two single-precision ECEF radii. Display only within 15 km.
    float vertical = dot(position_vs.xyz, normalize(normalMatrix * in_up_ts));
    float horizontal2 = max(0.0, dot(position_vs.xyz, position_vs.xyz) - vertical * vertical);
    vary.relief.w = vertical - horizontal2 / 12742000.0;
#endif
    vary.grid = u_terrain.reliefStyle.z > 0.0 ?
        (u_tile.geographicExtent.xy + in_uvw.xy * u_tile.geographicExtent.zw) *
        (60.0 / u_terrain.reliefStyle.z) : vec2(0.0);

#ifdef ROCKY_GROUND_DETAIL
    // Regional tangent grid for the DACH replay. Subtract the origin before scaling to retain sub-metre precision.
    vec2 offset = (u_tile.geographicExtent.xy - vec2(11.0, 47.3)) + in_uvw.xy * u_tile.geographicExtent.zw;
    vary.metres = offset * vec2(75635.0, 111170.0);
#endif

    // Rotation from view space to world space
    mat3 rotate_vs_to_ws = getRotateVsToWs(pc.modelview);

    // Sun direction in ECEF
    vary.sunDirEcef = rotate_vs_to_ws * (-getSunlightDirection());

    // in an ortho projection, discard SKIRT verts.
    vary.discardVert = pc.projection[3][3] > 0.0 && (int(in_uvw.z) & VERTEX_SKIRT) != 0 ? 1.0 : 0.0;

    // apply an optional screen projection
    position_vs = applyProjection(position_vs, pc.projection);

    vary.vertexVs = position_vs.xyz / position_vs.w;

    // For lighting:
    vec3 camera_ts = -transpose(mat3(pc.modelview)) * pc.modelview[3].xyz;
    vary.cameraWs = (u_renderParams.inverseViewMatrix * pc.modelview * vec4(camera_ts, 1.0)).xyz;
    vary.lookWs = rotate_vs_to_ws * normalize(vary.vertexVs);

    gl_Position = pc.projection * position_vs;
}
