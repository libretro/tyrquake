#version 450
#include "hw_common.inc"

/* Blended over the motion the depth pass wrote: alpha is 1 where this
 * is the surface the colour pass left in front, 0 where something
 * covers it. */

layout(set = 1, binding = 1) uniform sampler2D tex0;

layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 o_color;

void main()
{
   vec3  ndc  = v_uv.xyz / v_uv.w;
   vec2  prev = v_color.xy / v_color.w;
   vec2  uv   = ndc.xy * 0.5 + 0.5;
   float d    = texture(tex0, vec2(uv.x, mix(uv.y, 1.0 - uv.y, v_color.z))).r;
   o_color    = vec4((ndc.xy - prev) * 0.5, 0.0, step(ndc.z, d + 0.00002));
}
