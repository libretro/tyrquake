#version 450
#include "hw_common.inc"
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_st;
layout(location = 2) in vec2 a_lm;
layout(location = 3) in vec4 a_color;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec4 v_pos;
void main()
{
   v_uv    = vec4(a_st, a_lm);
   v_color = a_color * u.color;
   v_pos   = vec4(a_pos, 1.0);
   gl_Position = u.mvp * vec4(a_pos, 1.0);
}
