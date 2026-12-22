#version 450
#include "hw_common.inc"
/* Vertices already projected by the software pipeline: a_pos is clip
 * x/w, y/w and depth, a_lm.x is w. */
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_st;
layout(location = 2) in vec2 a_lm;
layout(location = 3) in vec4 a_color;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec4 v_pos;
void main()
{
   v_uv    = vec4(a_st, 0.5, 0.5);
   v_color = a_color * u.color;
   v_pos   = vec4(a_pos, 1.0);
   gl_Position = vec4(a_pos.xy * u.mvp[0].xy + u.mvp[1].xy, a_pos.z, 1.0) * a_lm.x;
}
