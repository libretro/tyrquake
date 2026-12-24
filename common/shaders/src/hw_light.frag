#version 450
/* hw_common.inc's block and what follows it (hw_consts_t) */
layout(std140, set = 0, binding = 0) uniform HwBlock
{
   mat4 mvp;
   vec4 radius;    /* of the four lights */
   vec4 minlight;  /* what one adds at least where it adds anything */
   vec4 tone;
   vec4 color;
   vec4 pos0, pos1, pos2, pos3;  /* in the model's space */
   vec4 rgb0, rgb1, rgb2, rgb3;
} u;
#include "hw_tone.inc"
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(set = 2, binding = 2) uniform sampler2D tex1;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_pos;
layout(location = 0) out vec4 o_color;
/* hw_world.frag with four moving lights added to the lightmap.  A light
 * loses its distance from the surface's plane, and along the plane the
 * distance from its foot there, as R_AddDynamicLights has it; that
 * measures in the texture's space, which is short on a slope, and in an
 * octagon, this in the circle of the same area.  v_color is the plane's normal, 128 for 0. */
void main()
{
   vec4 t = texture(tex0, v_uv.xy);
   vec3 l = texture(tex1, v_uv.zw).rgb;
   vec3 n = v_color.rgb * 2.0078740 - 1.0078740;
   vec3 a = u.pos0.xyz - v_pos.xyz;
   vec3 b = u.pos1.xyz - v_pos.xyz;
   vec3 c = u.pos2.xyz - v_pos.xyz;
   vec3 d = u.pos3.xyz - v_pos.xyz;
   vec4 h = vec4(dot(a, n), dot(b, n), dot(c, n), dot(d, n));
   vec4 q = vec4(dot(a, a), dot(b, b), dot(c, c), dot(d, d));
   vec4 v = u.radius - abs(h) - sqrt(max(q - h * h, vec4(0.01))) * 1.0854;
   v = max(v, vec4(0.0)) * clamp((v - u.minlight) * 0.0625 + 0.5, 0.0, 1.0);
   l += u.rgb0.rgb * v.x + u.rgb1.rgb * v.y + u.rgb2.rgb * v.z + u.rgb3.rgb * v.w;
   l = min(l, vec3(1.0)) * 2.0078431;
   if (t.a < 0.25)
      discard;
   if (t.a < 0.75)
      l = vec3(1.0);
   o_color = vec4(hw_tone(t.rgb * l), 1.0);
}
