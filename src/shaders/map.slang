// The three things a map is made of (tessera/gpu/gpu.h), for every API. What it compiles to is
// committed as map_spirv.h, map_dxbc.h, map_glsl.h, map_msl.h and map_wgsl.h; the target
// tessera_shaders makes them again (CLAUDE.md). The attribute locations and the constants are what a
// backend binds.
//
// What the APIs differ in is set where they are compiled (CMakeLists.txt):
//   TESSERA_CLIP_Y_UP   clip space has y up: Direct3D, Metal and WebGPU. GL has too, but a picture's
//                       first row is its bottom one, so left as it is it comes out the right way up.
//   TESSERA_CLIP_Z_BOTH clip space goes from -1 to 1 in z too: GL.
//   TESSERA_VERTEX_ID   the semantic of the vertex's number.
#ifndef TESSERA_VERTEX_ID
#define TESSERA_VERTEX_ID SV_VertexID
#endif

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
    float soft;
    float form;        // gpu.h says what each is
    float2 atlas;
};
[[vk::push_constant]] ConstantBuffer<Constants> constants;

// The glyphs' distances, in red; or for the ground, a picture of the map.
[[vk::binding(0, 0)]] Sampler2D<float4> glyphs;

float2 to_pixels(float2 p)
{
    return constants.transform.xy * p.x + constants.transform.zw * p.y + constants.offset;
}

float4 to_clip_space(float2 pixel)
{
    const float2 p = pixel / constants.target * 2.0 - 1.0;
#if defined(TESSERA_CLIP_Y_UP)
    return float4(p.x, -p.y, 0.0, 1.0);
#else
    return float4(p, 0.0, 1.0);
#endif
}

// How far inside each side of the clip rectangle a point is. A pixel whose middle is outside one is
// dropped, so a tile that stands in for part of another ends exactly where its neighbour starts,
// turned or not. Not SV_ClipDistance: WebGPU need not have it, and slangc writes it wrong for Metal.
float4 inside_of(float2 p)
{
    return float4(p - constants.clip.xy, constants.clip.zw - p);
}

void keep_inside(float4 inside)
{
    if (any(inside < 0.0))
        discard;
}

float4 premultiplied_linear(float4 c)
{
    const float3 rgb = select(c.rgb <= 0.04045, c.rgb / 12.92, pow(abs(c.rgb + 0.055) / 1.055, 2.4));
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
    float4 inside : INSIDE;
    nointerpolation float4 color : COLOR;
};

[shader("vertex")]
Fill fill_vertex([[vk::location(0)]] int2 position : POSITION)
{
    Fill out;
    const float2 p = float2(position);
    out.position = to_clip_space(to_pixels(p));
    out.inside = inside_of(p);
    out.color = premultiplied_linear(constants.color);
    return out;
}

[shader("fragment")]
float4 fill_fragment(Fill v) : SV_Target
{
    keep_inside(v.inside);
    return v.color;
}

// ---- line: a segment with round ends, by the distance to it.

struct Line
{
    float4 position : SV_Position;
    float4 inside : INSIDE;
    float2 at : AT;                         // pixels along and across, from the start
    nointerpolation float2 size : SIZE;     // length and half width, pixels
    nointerpolation float along : ALONG;    // pixels of line before this segment
    nointerpolation float4 color : COLOR;
};

[shader("vertex")]
Line line_vertex([[vk::location(0)]] int4 ends : ENDS, [[vk::location(1)]] float along : ALONG, uint vertex : TESSERA_VERTEX_ID)
{
    const float2 corner = corner_of(vertex);
    const float2 a = to_pixels(float2(ends.xy));
    const float2 b = to_pixels(float2(ends.zw));
    const float len = length(b - a);
    const float2 forward = len > 1e-4 ? (b - a) / len : float2(1.0, 0.0);
    const float2 side = float2(-forward.y, forward.x);
    // The matrix turns and scales evenly, so a pixel is the same number of units every way.
    const float scale = length(constants.transform.xy);
    // A line thinner than a pixel is drawn a pixel wide and fainter.
    float half_width = max(constants.width, 1.0) * 0.5;
    float2 round_ends = float2(1.0, 1.0);
    if (constants.form > 1.5)
    {
        const float ends_of = floor(along / 512.0);
        half_width = min(half_width, (along - ends_of * 512.0) * scale);
        round_ends = float2(ends_of == 1.0 || ends_of == 3.0 ? 1.0 : 0.0, ends_of >= 2.0 ? 1.0 : 0.0);
    }
    const float reach = half_width + 1.0 + constants.soft;
    const float2 past = lerp(float2(0.5, 0.5), float2(reach, reach), round_ends);
    const float2 at = float2(lerp(-past.x, len + past.y, corner.x), lerp(-reach, reach, corner.y));

    const float2 moved = (forward * at.x + side * at.y);
    const float2 back = float2(dot(moved, constants.transform.xy), dot(moved, constants.transform.zw)) / (scale * scale);

    Line out;
    out.position = to_clip_space(a + moved);
    out.inside = inside_of(float2(ends.xy) + back);
    out.at = at;
    out.size = float2(len, half_width);
    out.along = along * scale;
    out.color = premultiplied_linear(constants.color) * min(constants.width, 1.0);
    return out;
}

[shader("fragment")]
float4 line_fragment(Line v) : SV_Target
{
    keep_inside(v.inside);
    const float beyond = max(-v.at.x, v.at.x - v.size.x);
    const float past = max(beyond, 0.0);
    const float distance = length(float2(past, v.at.y));
    // Sharp to a pixel, or fading out over `soft` more on each side of the edge.
    float coverage = saturate((v.size.y + 0.5 + constants.soft - distance) / (1.0 + 2.0 * constants.soft));
    // See-through segments that overlap where they meet would leave a dot there, so these end square,
    // each with its half of the pixel in the middle.
    if (v.color.a < 0.99)
        coverage *= saturate(0.5 - beyond);
    if (constants.form > 0.5)
    {
        // Of a road's round end only what is within some 30 degrees of straight across is kept, which
        // fills the outside of a bend. A shore says itself which of its ends are round.
        coverage *= constants.form > 1.5 ? saturate(v.at.y + 0.5) : saturate(abs(v.at.y) * 0.6 + 1.0 - past);
    }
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
                   [[vk::location(3)]] float4 color : COLOR, [[vk::location(4)]] float grow : GROW, uint vertex : TESSERA_VERTEX_ID)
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
    const float value = glyphs.SampleLevel(v.texel / constants.atlas, 0.0).r;
    const float distance = (value - 128.0 / 255.0) * (255.0 / 127.0) * constants.spread * v.distance.x + v.distance.y;
    return v.color * saturate(distance + 0.5);
}

// ---- a scene (gpu::scene_constants_t). It is the same block of constants with other things in it:
// the matrix is where transform to color are, and what is each draw's own is in the rest.

float4 own_first()
{
    return float4(constants.width, constants.dash, constants.gap, constants.spread);
}

float4 own_last()
{
    return float4(constants.soft, constants.form, constants.atlas);
}

// Not yet what the API wants.
float4 scene_place(float3 p)
{
    return constants.transform * p.x + float4(constants.offset, constants.target) * p.y + constants.clip * p.z + constants.color;
}

float4 to_scene_clip_space(float4 p)
{
#if defined(TESSERA_CLIP_Y_UP)
    p.y = -p.y;
#endif
#if defined(TESSERA_CLIP_Z_BOTH)
    p.z = p.z * 2.0 - p.w;
#endif
    return p;
}

// Bytes to -1 to 1, so that 128 is exactly 0.
float3 facing(float4 look)
{
    return look.xyz * (255.0 / 127.0) - 128.0 / 127.0;
}

// The light comes from the north-west, as on printed maps: from anywhere else hills look like holes.
// What is level has 1.
float lit(float3 normal)
{
    const float3 light = float3(-0.5, -0.5, 0.70710678);
    return max(dot(normalize(normal), light), 0.0) / light.z;
}

struct Ground
{
    float4 position : SV_Position;
    float2 at : AT;       // in the picture, 0 to 1
    float away : AWAY;
    float3 normal : NORMAL;
};

[shader("vertex")]
Ground ground_vertex([[vk::location(0)]] int2 position : POSITION, [[vk::location(1)]] float height : HEIGHT, [[vk::location(2)]] float4 look : LOOK)
{
    Ground out;
    const float2 p = float2(position);
    const float4 place = scene_place(float3(p, height));
    out.position = to_scene_clip_space(place);
    out.at = own_first().xy * p.x + own_first().zw * p.y + own_last().xy;
    out.away = place.w;
    out.normal = facing(look);
    return out;
}

[shader("fragment")]
float4 ground_fragment(Ground v) : SV_Target
{
    // Leant back, a pixel is a strip of the picture, some times as long as it is wide: it is the
    // middle of several places along that.
    const float2 across = ddx(v.at);
    const float2 down = ddy(v.at);
    const float2 longer = dot(across, across) > dot(down, down) ? across : down;
    const float2 shorter = dot(across, across) > dot(down, down) ? down : across;
    const float2 along = longer * (1.0 - length(shorter) / max(length(longer), 1e-12));
    float4 color = float4(0.0, 0.0, 0.0, 0.0);
    for (int i = 0; i < 6; ++i)
        color += glyphs.SampleLevel(v.at + along * ((float(i) + 0.5) / 6.0 - 0.5), 0.0);
    color /= 6.0;
    // A cliff in the dark is still a map: names and roads have to be seen on it.
    const float light = lerp(1.0, 0.5 + 0.5 * min(lit(v.normal), 1.3), own_last().w);
    const float ends = own_last().z;
    return float4(color.rgb * light, color.a) * (ends > 0.0 ? saturate((ends - v.away) / (ends * 0.13)) : 1.0);
}

struct Solid
{
    float4 position : SV_Position;
    float4 color : COLOR;
};

[shader("vertex")]
Solid solid_vertex([[vk::location(0)]] int2 position : POSITION, [[vk::location(1)]] float height : HEIGHT, [[vk::location(2)]] float4 look : LOOK)
{
    Solid out;
    out.position = to_scene_clip_space(scene_place(float3(float2(position), height)));
    const float4 color = premultiplied_linear(own_first());
    // Half of it is the sky's, which comes from everywhere.
    out.color = float4(color.rgb * (0.5 + 0.5 * lit(facing(look))) * look.w, color.a);
    return out;
}

[shader("fragment")]
float4 solid_fragment(Solid v) : SV_Target
{
    return v.color;
}

struct Point
{
    float4 position : SV_Position;
    nointerpolation float4 color : COLOR;
    float2 corner : CORNER; // -1 to 1
};

[shader("vertex")]
Point point_vertex([[vk::location(0)]] int2 position : POSITION, [[vk::location(1)]] float height : HEIGHT, [[vk::location(2)]] float4 look : LOOK, uint vertex : TESSERA_VERTEX_ID)
{
    Point out;
    float4 place = scene_place(float3(float2(position), height));
    const float size = max(own_first().z / max(place.w, 1e-3), own_first().w);
    out.corner = corner_of(vertex) * 2.0 - 1.0;
    place.xy += out.corner * size / own_first().xy * place.w;
    out.position = to_scene_clip_space(place);
    out.color = premultiplied_linear(look * own_last());
    return out;
}

[shader("fragment")]
float4 point_fragment(Point v) : SV_Target
{
    // Round, where it is large enough for that to be seen.
    if (dot(v.corner, v.corner) > 1.3)
        discard;
    return v.color;
}
