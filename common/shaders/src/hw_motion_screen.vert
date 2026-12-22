#version 450
#include "hw_common.inc"

/* hw_motion.vert for vertices the software pipeline projected. */

layout(location = 0) in vec3 a_pos;
layout(location = 2) in vec2 a_lm;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;

void main()
{
   vec4 c = vec4(a_pos.xy * u.mvp[0].xy + u.mvp[1].xy, a_pos.z, 1.0) * a_lm.x;
   vec4 p = u.eye_time * c.x + u.params * c.y + u.tone * c.z + u.color * c.w;
   v_uv    = c;
   v_color = vec4(p.xy, u.eye_time.z, p.w);
   gl_Position = c;
}
