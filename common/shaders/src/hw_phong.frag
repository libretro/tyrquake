#version 450
#include "hw_common.inc"
#include "hw_tone.inc"
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_pos;     /* a model's normal */
layout(location = 0) out vec4 o_color;
/* A model lit at every pixel (r_phongshading), with hw_model.vert's
 * constants and, in what is free of them, the direction halfway between
 * the light and the eye: all 0 for no highlight.  The row and the
 * highlight, 5120 of it to the 16th power, are d_polyse.c's. */
void main()
{
   vec4  t   = texture(tex0, v_uv.xy);
   vec3  n   = v_pos.xyz / sqrt(max(dot(v_pos.xyz, v_pos.xyz), 0.0001));
   float row = max(u.eye_time.w + min(dot(n, u.eye_time.xyz), 0.0) * u.params.x, 0.0);
   float s   = max(dot(n, vec3(u.params.zw, u.tone.w)), 0.0);
   vec3  l;
   s   = s * s;
   s   = s * s;
   s   = s * s;
   s   = s * s;
   row = max(row - s * 5120.0, 0.0);
   l   = u.color.rgb * clamp((16128.0 - row) / 8160.0, 0.0, 4.0);
   if (t.a < 0.25)
      discard;
   if (t.a < 0.75)
      l = vec3(1.0);
   o_color = vec4(hw_tone(t.rgb * l), 1.0);
}
