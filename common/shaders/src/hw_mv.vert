#version 450
#include "hw_common.inc"
/* One triangle over the target. u.color.x: 1 where clip space +Y is up. */
layout(location = 0) out vec4 v_uv;
void main()
{
   vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
   vec2 c = p * 2.0 - 1.0;
   v_uv   = vec4(p.x, mix(p.y, 1.0 - p.y, u.color.x), c);
   gl_Position = vec4(c, 0.0, 1.0);
}
