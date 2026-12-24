#version 450
#include "hw_common.inc"
/* Motion of static geometry from depth: u.mvp takes this frame's clip
 * space to the last frame's, u.params.xy is this frame's jitter in clip
 * units.  Output is the way back, from where a thing is to where it was,
 * in units of the target's size. */
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(location = 0) in vec4 v_uv;
layout(location = 0) out vec4 o_color;
void main()
{
   float d   = texture(tex0, v_uv.xy).r;
   vec2  ndc = v_uv.zw - u.params.xy;
   vec4  p   = u.mvp * vec4(ndc, d, 1.0);
   vec2  mv  = (p.xy / p.w - ndc) * 0.5;
   o_color   = vec4(mv, 0.0, 1.0);
}
