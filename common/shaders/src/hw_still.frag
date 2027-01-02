#version 450
#include "hw_common.inc"
/* For an upscaler: what is drawn over the view (hw_flat.frag) stays where
 * it is, whatever moves behind it.  Alpha is how much of it there is, of
 * what is added as well. */
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 o_color;
void main()
{
   if (texture(tex0, v_uv.xy).a * v_color.a < 0.2)
      discard;
   o_color = vec4(0.0);
}
