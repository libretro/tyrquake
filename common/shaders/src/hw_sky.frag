#version 450
#include "hw_common.inc"
#include "hw_tone.inc"
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(set = 2, binding = 2) uniform sampler2D tex1;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_pos;
layout(location = 0) out vec4 o_color;
void main()
{
   vec3 d    = v_pos.xyz - u.eye_time.xyz;
   float len;
   vec2 st;
   vec4 back;
   vec4 front;
   d.z  *= 3.0;
   len   = 378.0 / length(d);
   st    = d.xy * len;
   back  = texture(tex0, (st + u.eye_time.w * 8.0) / 128.0);
   front = texture(tex1, (st + u.eye_time.w * 16.0) / 128.0);
   o_color = vec4(hw_tone(mix(back.rgb, front.rgb, front.a)), 1.0);
}
