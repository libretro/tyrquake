#version 450
#include "hw_common.inc"

/* hw_motion.frag for what has holes in it, or that light comes through:
 * only where tex1 has it hide half or more of what is behind it. */

layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(set = 2, binding = 2) uniform sampler2D tex1;

layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec3 v_st;
layout(location = 0) out vec4 o_color;

void main()
{
   if (texture(tex1, v_st.xy).a * v_st.z < 0.5)
      discard;
   vec3  ndc  = v_uv.xyz / v_uv.w;
   vec2  prev = v_color.xy / v_color.w;
   vec2  uv   = ndc.xy * 0.5 + 0.5;
   float d    = texture(tex0, vec2(uv.x, mix(uv.y, 1.0 - uv.y, v_color.z))).r;
   o_color    = vec4((prev - ndc.xy) * 0.5, 0.0, step(ndc.z, d + 0.00002));
}
