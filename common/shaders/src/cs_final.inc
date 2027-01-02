/* What the shaders of the picture have in common (hw_compute.c) */
layout(set = 0, binding = 0, std430) readonly buffer Frame { uint frame[]; };
layout(set = 0, binding = 1, std430) readonly buffer Data { uint data[]; };
layout(set = 0, binding = 2, std430) readonly buffer Texels { uint texels[]; };

/* a: the view's x, y, width and height; no width: there is no view
 * b: the picture's width, where in texels it is (in bytes), the phase the
 *    view ripples in and one more or 0, where in data the motions are */
layout(push_constant) uniform PC { uvec4 a; uvec4 b; } pc;

layout(location = 0) out vec4 o_color;

uint layer_at(ivec2 at)
{
    uint t = pc.b.y + uint(at.y) * pc.b.x + uint(at.x);
    return (texels[t >> 2] >> ((t & 3u) * 8u)) & 255u;
}

/* Is this the view's, and not what is drawn over it or beside it? */
bool is_view(ivec2 at)
{
    ivec2 v = at - ivec2(pc.a.xy);
    return v.x >= 0 && v.y >= 0 && v.x < int(pc.a.z) && v.y < int(pc.a.w)
        && layer_at(at) == 255u;
}

/* Where what the view shows is drawn: under water it ripples, as D_WarpScreen
 * has it.  In data are the waves, D_WarpLine's rows and its columns
 * (hw_compute.c). */
ivec2 drawn_at(ivec2 at)
{
    if (pc.b.z == 0u)
        return at;
    uvec2 v = uvec2(at) - pc.a.xy;
    return ivec2(pc.a.xy)
        + ivec2(int(data[1976u + v.x + data[511u + pc.b.z + (v.y & 127u)]]),
                int(data[768u  + v.y + data[511u + pc.b.z + (v.x & 127u)]]));
}

/* The colour, whose motion, 1/z */
uint view_at(ivec2 at)
{
    at = drawn_at(at);
    return frame[uint(at.y) * pc.b.x + uint(at.x)];
}

/* A colour of the palette */
vec3 shade(uint c)
{
    uint rgb = data[c];
    return vec3(float(rgb & 255u), float((rgb >> 8) & 255u), float((rgb >> 16) & 255u)) / 255.0;
}

/* The picture's, where the view has there: an upscaler takes the part of a
 * pixel off again by which each frame is moved, so what is over the view has
 * to be as well, and a pixel is what the moved ones cover of it.  After the
 * motions data has the way, and the height. */
vec3 picture(ivec2 at, uint there)
{
    vec2  way = vec2(uintBitsToFloat(data[pc.b.w + 3076u]), uintBitsToFloat(data[pc.b.w + 3077u]));
    bool  inside;
    ivec2 v, last;
    vec2  p, w;
    vec3  sum = vec3(0.0);
    int   i;

    if (way == vec2(0.0))
        return shade(is_view(at) ? there : layer_at(at));
    v      = at - ivec2(pc.a.xy);
    inside = v.x >= 0 && v.y >= 0 && v.x < int(pc.a.z) && v.y < int(pc.a.w);
    last   = ivec2(int(pc.b.x), int(data[pc.b.w + 3078u])) - 1;
    p      = vec2(at) - way;
    w      = fract(p);
    for (i = 0; i < 4; i++) {
        ivec2 q    = clamp(ivec2(floor(p)) + ivec2(i & 1, i >> 1), ivec2(0), last);
        float part = ((i & 1) != 0 ? w.x : 1.0 - w.x) * ((i >> 1) != 0 ? w.y : 1.0 - w.y);

        sum += part * shade(is_view(q) ? (inside ? there : view_at(q) & 255u) : layer_at(q));
    }
    return sum;
}
