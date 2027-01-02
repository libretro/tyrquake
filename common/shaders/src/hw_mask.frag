#version 450
#include "hw_common.inc"
/* For an upscaler: how much of what is seen comes from things that light
 * comes through, which no depth and no motion says anything of.  Laid over
 * one another as they are in the picture. */
layout(set = 1, binding = 1) uniform sampler2D tex0;    /* the depth */
layout(set = 2, binding = 2) uniform sampler2D tex1;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 o_color;
void main()
{
   float a = texture(tex1, v_uv.xy).a * v_color.a;
   if (a < 0.004 || gl_FragCoord.z > texelFetch(tex0, ivec2(gl_FragCoord.xy), 0).r + 0.00002)
      discard;
   o_color = vec4(1.0, 1.0, 1.0, a);
}
