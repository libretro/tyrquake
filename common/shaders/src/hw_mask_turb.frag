#version 450
#include "hw_common.inc"
/* hw_mask.frag for water, whose alpha is u.params.x */
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(location = 0) in vec4 v_uv;
layout(location = 0) out vec4 o_color;
void main()
{
   if (gl_FragCoord.z > texelFetch(tex0, ivec2(gl_FragCoord.xy), 0).r + 0.00002)
      discard;
   o_color = vec4(1.0, 1.0, 1.0, u.params.x);
}
