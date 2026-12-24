#version 450
#include "hw_common.inc"

/* An entity that moved, drawn again for its motion: u.mvp as in the
 * colour pass, the four vectors after it the columns of the matrix
 * that took it to the last frame's clip space (z unused, and
 * eye_time.z is 1 where clip space +Y is up). */

layout(location = 0) in vec3 a_pos;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;

void main()
{
   vec4 c = u.mvp * vec4(a_pos, 1.0);
   vec4 p = u.eye_time * a_pos.x + u.params * a_pos.y + u.tone * a_pos.z + u.color;
   v_uv    = c;
   v_color = vec4(p.xy, u.eye_time.z, p.w);
   gl_Position = c;
}
