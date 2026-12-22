#version 450
#include "hw_common.inc"
#include "hw_tone.inc"
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(set = 2, binding = 2) uniform sampler2D tex1;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_pos;
layout(location = 0) out vec4 o_color;
void main()
{
   vec4 t = texture(tex0, v_uv.xy) * v_color;
   if (t.a < 0.004)
      discard;
   o_color = vec4(hw_tone(t.rgb), t.a);
}
