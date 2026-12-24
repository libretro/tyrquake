#version 450
#include "hw_common.inc"

/* An alias model between two of its poses (hw_pose_t), and its light.
 * u.mvp takes the poses' bytes (as 0..1) to clip space,
 * u.eye_time is the light's direction in the model's space and the
 * ambient colormap row in 8.8, u.params.x the shade it adds and
 * u.params.y how far the model is from the first pose to the second. */
layout(location = 0) in vec2 a_st;
layout(location = 1) in vec4 a_pos0;
layout(location = 2) in vec4 a_normal0;
layout(location = 3) in vec4 a_pos1;
layout(location = 4) in vec4 a_normal1;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec4 v_pos;
void main()
{
   vec4  p   = vec4(mix(a_pos0.xyz, a_pos1.xyz, u.params.y), 1.0);
   vec3  n   = mix(a_normal0.xyz, a_normal1.xyz, step(0.5, u.params.y)) * 2.0 - 1.0;
   float row = max(u.eye_time.w + min(dot(n, u.eye_time.xyz), 0.0) * u.params.x, 0.0);
   float l   = clamp((16128.0 - row) / 32640.0, 0.0, 1.0);
   v_uv      = vec4(a_st, 0.5, 0.5);
   v_color   = vec4(l, l, l, 1.0) * u.color;
   v_pos     = vec4(n, 1.0);     /* for hw_phong.frag */
   gl_Position = u.mvp * p;
}
