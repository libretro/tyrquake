#version 450
#include "hw_common.inc"
#include "hw_tone.inc"
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(set = 2, binding = 2) uniform sampler2D tex1;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_pos;
layout(location = 0) out vec4 o_color;
/* Texture alpha: 0 a hole, about 0.5 fullbright, 1 lit. */
void main()
{
   vec4 t = texture(tex0, v_uv.xy);
   vec3 l = texture(tex1, v_uv.zw).rgb * v_color.rgb * 4.0;
   if (t.a < 0.25)
      discard;
   if (t.a < 0.75)
      l = vec3(1.0);
   o_color = vec4(hw_tone(t.rgb * l), 1.0);
}
