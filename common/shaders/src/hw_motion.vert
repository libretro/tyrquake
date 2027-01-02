#version 450
#include "hw_common.inc"

/* An entity that moved, drawn again for its motion: u.mvp as in the
 * colour pass, the four vectors after it the columns of the matrix
 * that took it to the last frame's clip space (z unused, and
 * eye_time.z is 1 where clip space +Y is up).  Where params.z is 1 each
 * vertex has a way of its own: a_lm is where in the picture it was, or
 * 1e9 for what is not to be drawn here. */

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_st;
layout(location = 2) in vec2 a_lm;
layout(location = 3) in vec4 a_color;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec3 v_st;     /* (hw_motion_cut.frag) */

void main()
{
   vec4 c = u.mvp * vec4(a_pos, 1.0);
   vec4 p = u.eye_time * a_pos.x + u.params * a_pos.y + u.tone * a_pos.z + u.color;
   if (u.params.z > 0.5)
      p = vec4(a_lm * c.w, 0.0, c.w);
   v_uv    = c;
   v_st    = vec3(a_st, a_color.a);
   v_color = vec4(p.xy, u.eye_time.z, p.w);
   gl_Position = u.params.z > 0.5 && a_lm.x > 1e8 ? vec4(2.0, 2.0, 0.0, 1.0) : c;
}
