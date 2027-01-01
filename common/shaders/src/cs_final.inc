/* What the shaders of the picture have in common (hw_compute.c) */
layout(set = 0, binding = 0, std430) readonly buffer Frame { uint frame[]; };
layout(set = 0, binding = 1, std430) readonly buffer Data { uint data[]; };
layout(set = 0, binding = 2, std430) readonly buffer Texels { uint texels[]; };

/* a: the view's x, y, width and height; no width: there is no view
 * b: the picture's width, where in texels it is (in bytes), where in frame
 *    the view is, where in data the motions are */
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

/* The colour, whose motion, 1/z */
uint view_at(ivec2 at)
{
    return frame[pc.b.z + uint(at.y) * pc.b.x + uint(at.x)];
}
