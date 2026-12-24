#version 450
#include "hw_common.inc"

/* hw_motion.vert for the vertices of hw_model.vert; u.params.z is how
 * far the model is from its first pose to its second. */

layout(location = 0) in vec2 a_st;
layout(location = 1) in vec4 a_pos0;
layout(location = 2) in vec4 a_normal0;
layout(location = 3) in vec4 a_pos1;
layout(location = 4) in vec4 a_normal1;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;

void main()
{
   vec4 c = u.mvp * vec4(mix(a_pos0.xyz, a_pos1.xyz, u.params.z), 1.0);
   vec4 p = u.eye_time * c.x + u.params * c.y + u.tone * c.z + u.color * c.w;
   v_uv    = c;
   v_color = vec4(p.xy, u.eye_time.z, p.w);
   gl_Position = c;
}
