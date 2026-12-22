// The three things a map is made of (tessera/gpu/gpu.h). The compiled SPIR-V is committed as
// map_spirv.h; `cmake --build <dir> --target tessera_shaders` makes it again, with
// -DTESSERA_FETCH_SLANG=ON. The attribute locations and the constants are what a backend binds.

struct Constants
{
    float4 transform;  // a 2x2 matrix, by columns
    float2 offset;
    float2 target;
    float4 clip;       // left, top, right, bottom, in the draw's units
    float4 color;      // sRGB, straight alpha
    float width;
    float dash;
    float gap;
    float spread;
};
[[vk::push_constant]] ConstantBuffer<Constants> constants;

[[vk::binding(0, 0)]] Sampler2D<float> glyphs;

float2 to_pixels(float2 p)
{
    return constants.transform.xy * p.x + constants.transform.zw * p.y + constants.offset;
}

float4 to_clip_space(float2 pixel)
{
    return float4(pixel / constants.target * 2.0 - 1.0, 0.0, 1.0);
}

// How far inside each side of the clip rectangle a point is. The rasterizer cuts where one of these
// is below zero, so a tile that stands in for part of another ends exactly where its neighbour
// starts, turned or not.
float[4] clip_distances(float2 p)
{
    const float2 low = p - constants.clip.xy;
    const float2 high = constants.clip.zw - p;
    return { low.x, low.y, high.x, high.y };
}

float4 premultiplied_linear(float4 c)
{
    const float3 rgb = select(c.rgb <= 0.04045, c.rgb / 12.92, pow((c.rgb + 0.055) / 1.055, 2.4));
    return float4(rgb * c.a, c.a);
}

// Two triangles, 0 1 2 and 2 1 3, over (0,0) (1,0) (0,1) (1,1).
float2 corner_of(uint vertex)
{
    const uint index = vertex < 3 ? vertex : (vertex == 3 ? 2 : (vertex == 4 ? 1 : 3));
    return float2(float(index & 1), float(index >> 1));
}

// ---- fill

struct Fill
{
    float4 position : SV_Position;
    float clip[4] : SV_ClipDistance;
    nointerpolation float4 color : COLOR;
};

[shader("vertex")]
Fill fill_vertex([[vk::location(0)]] int2 position : POSITION)
{
    Fill out;
    const float2 p = float2(position);
    out.position = to_clip_space(to_pixels(p));
    out.clip = clip_distances(p);
    out.color = premultiplied_linear(constants.color);
    return out;
}

[shader("fragment")]
float4 fill_fragment(Fill v) : SV_Target
{
    return v.color;
}

// ---- line: a segment with round ends, by the distance to it.

struct Line
{
    float4 position : SV_Position;
    float clip[4] : SV_ClipDistance;
    float2 at : AT;                         // pixels along and across, from the start
    nointerpolation float2 size : SIZE;     // length and half width, pixels
    nointerpolation float along : ALONG;    // pixels of line before this segment
    nointerpolation float4 color : COLOR;
};

[shader("vertex")]
Line line_vertex([[vk::location(0)]] int4 ends : ENDS, [[vk::location(1)]] float along : ALONG, uint vertex : SV_VulkanVertexID)
{
    const float2 corner = corner_of(vertex);
    const float2 a = to_pixels(float2(ends.xy));
    const float2 b = to_pixels(float2(ends.zw));
    const float len = length(b - a);
    const float2 forward = len > 1e-4 ? (b - a) / len : float2(1.0, 0.0);
    const float2 side = float2(-forward.y, forward.x);
    // A line thinner than a pixel is drawn a pixel wide and fainter.
    const float half_width = max(constants.width, 1.0) * 0.5;
    const float reach = half_width + 1.0;
    const float2 at = float2(lerp(-reach, len + reach, corner.x), lerp(-reach, reach, corner.y));

    // The matrix turns and scales evenly, so a pixel is the same number of units every way.
    const float scale = length(constants.transform.xy);
    const float2 moved = (forward * at.x + side * at.y);
    const float2 back = float2(dot(moved, constants.transform.xy), dot(moved, constants.transform.zw)) / (scale * scale);

    Line out;
    out.position = to_clip_space(a + moved);
    out.clip = clip_distances(float2(ends.xy) + back);
    out.at = at;
    out.size = float2(len, half_width);
    out.along = along * scale;
    out.color = premultiplied_linear(constants.color) * min(constants.width, 1.0);
    return out;
}

[shader("fragment")]
float4 line_fragment(Line v) : SV_Target
{
    const float past = max(max(-v.at.x, v.at.x - v.size.x), 0.0);
    const float distance = length(float2(past, v.at.y));
    float coverage = saturate(v.size.y + 0.5 - distance);
    if (constants.dash > 0.0)
    {
        const float period = constants.dash + constants.gap;
        const float along = v.along + clamp(v.at.x, 0.0, v.size.x);
        const float from_middle = abs(along - period * floor(along / period) - constants.dash * 0.5);
        coverage *= saturate(constants.dash * 0.5 + 0.5 - from_middle);
    }
    return v.color * coverage;
}

// ---- glyph: a quad from the distance field.

struct Glyph
{
    float4 position : SV_Position;
    float2 texel : TEXEL;
    nointerpolation float2 distance : DISTANCE;  // pixels per texel; pixels to grow by
    nointerpolation float4 color : COLOR;
};

[shader("vertex")]
Glyph glyph_vertex([[vk::location(0)]] float4 pen_axis : PEN, [[vk::location(1)]] float4 box : BOX, [[vk::location(2)]] uint4 texels : TEXELS,
                   [[vk::location(3)]] float4 color : COLOR, [[vk::location(4)]] float grow : GROW, uint vertex : SV_VulkanVertexID)
{
    const float2 corner = corner_of(vertex);
    const float2 p = box.xy + corner * box.zw;
    const float2 axis = pen_axis.zw;
    Glyph out;
    out.position = to_clip_space(pen_axis.xy + axis * p.x + float2(-axis.y, axis.x) * p.y);
    out.texel = float2(texels.xy) + corner * float2(texels.zw);
    out.distance = float2(length(axis) * box.z / float(texels.z), grow);
    out.color = premultiplied_linear(color);
    return out;
}

[shader("fragment")]
float4 glyph_fragment(Glyph v) : SV_Target
{
    uint width, height;
    glyphs.GetDimensions(width, height);
    const float value = glyphs.SampleLevel(v.texel / float2(float(width), float(height)), 0.0);
    const float distance = (value - 128.0 / 255.0) * (255.0 / 127.0) * constants.spread * v.distance.x + v.distance.y;
    return v.color * saturate(distance + 0.5);
}
