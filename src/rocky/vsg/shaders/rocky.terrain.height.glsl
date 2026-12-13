// Rocky terrain elevation sampling shared by displacement and synthetic coverage. MIT License.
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
    vec4 nativeLimits;
    uvec4 nativeGaps[8];
} u_tile;

// Transform child coordinates into the published texture, including inherited subregions.
vec2 elevationUV(vec2 uv)
{
    vec2 scale = vec2(u_tile.elevationMatrix[0][0], u_tile.elevationMatrix[1][1]);
    return clamp(uv * scale + u_tile.elevationMatrix[3].st, vec2(0.0), vec2(1.0));
}

// Gather at the cell midpoint so hardware coordinate rounding cannot change which posts we test.
// At an exact post or edge a missing neighbor with zero weight does not invalidate the sample.
vec2 maskedElevation(vec2 uv, vec2 size)
{
    vec2 post = uv * (size - 1.0);
    vec2 f = fract(post);
    vec4 h = textureGather(u_elevationTex, (floor(post) + 1.0) / size);
    if (h.w == 1.0 || (f.x > 0.0 && h.z == 1.0) || (f.y > 0.0 && h.x == 1.0) ||
        (f.x > 0.0 && f.y > 0.0 && h.y == 1.0))
        return vec2(0.0);
    return vec2(mix(mix(h.w, h.z, f.x), mix(h.x, h.y, f.x), f.y), 1.0);
}
