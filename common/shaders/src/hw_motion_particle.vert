#version 450
#include "hw_common.inc"

/* hw_motion.vert for the squares of hw_particle.vert, from where a
 * particle is to where it was.  u.params.z and u.tone.z are that
 * shader's u.params.xy. */

layout(location = 0) in vec2 a_corner;
layout(location = 1) in vec3 a_pos;
layout(location = 2) in vec4 a_color;
layout(location = 3) in vec3 a_was;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;

float size(float w)
{
   return max(min(w * 4.0, 256.0), w);
}

void main()
{
   vec2 unit = a_corner * vec2(u.params.z, u.tone.z);
   vec4 c = u.mvp * vec4(a_pos, 1.0);
   vec4 p = u.eye_time * a_was.x + u.params * a_was.y + u.tone * a_was.z + u.color;
   c.xy   += unit * size(c.w) * step(8.0, c.w);
   p.xy   += unit * size(p.w);
   v_uv    = c;
   v_color = vec4(p.xy, u.eye_time.z, p.w);
   gl_Position = c;
}
