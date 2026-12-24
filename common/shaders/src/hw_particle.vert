#version 450
#include "hw_common.inc"

/* A particle (hw_particle_t), an instance of a square of four corners.
 * clip.w is how far off it is: its side is 256 units over that far, as
 * the software renderer has it, held to four times and once; u.params.xy
 * is a unit across and down in clip space.  One closer than
 * PARTICLE_Z_CLIP has no size. */
layout(location = 0) in vec2 a_corner;
layout(location = 1) in vec3 a_pos;
layout(location = 2) in vec4 a_color;
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec4 v_pos;
void main()
{
   vec4  c    = u.mvp * vec4(a_pos, 1.0);
   float size = max(min(c.w * 4.0, 256.0), c.w) * step(8.0, c.w);
   v_uv    = vec4(0.5);
   v_color = a_color * u.color;
   v_pos   = vec4(a_pos, 1.0);
   gl_Position = vec4(c.xy + a_corner * u.params.xy * size, c.zw);
}
