#version 450
#include "hw_common.inc"

/* hw_motion.vert for the vertices of hw_model.vert: from the pose the
 * model has to the one it had.  u.params.z is how far it is from its
 * first pose to its second, u.tone.z how far it was between the two of
 * the last frame. */

layout(location = 0) in vec2 a_st;
layout(location = 1) in vec4 a_pos0;
layout(location = 2) in vec4 a_normal0;
layout(location = 3) in vec4 a_pos1;
layout(location = 4) in vec4 a_normal1;
layout(location = 5) in vec4 a_was0;
layout(location = 6) in vec4 a_was1;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;

void main()
{
   vec4 c = u.mvp * vec4(mix(a_pos0.xyz, a_pos1.xyz, u.params.z), 1.0);
   vec3 w = mix(a_was0.xyz, a_was1.xyz, u.tone.z);
   vec4 p = u.eye_time * w.x + u.params * w.y + u.tone * w.z + u.color;
   v_uv    = c;
   v_color = vec4(p.xy, u.eye_time.z, p.w);
   gl_Position = c;
}
