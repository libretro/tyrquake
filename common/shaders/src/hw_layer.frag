#version 450
#include "hw_common.inc"
/* What is drawn over the view, for an upscaler: that one takes the part of a
 * pixel off again by which each frame is moved, so all of the picture has to
 * be.  A pixel is what the moved ones cover of it.  u.tone.xy is the way, in
 * pixels, and zw the picture's last; the colours have their alpha in them. */
layout(set = 1, binding = 1) uniform sampler2D tex0;
layout(location = 0) out vec4 o_color;
void main()
{
   vec2  p  = gl_FragCoord.xy - 0.5 - u.tone.xy;
   vec2  w  = fract(p);
   ivec2 a  = clamp(ivec2(floor(p)), ivec2(0), ivec2(u.tone.zw));
   ivec2 b  = min(ivec2(floor(p)) + 1, ivec2(u.tone.zw));
   vec4  up = mix(texelFetch(tex0, a, 0), texelFetch(tex0, ivec2(b.x, a.y), 0), w.x);
   vec4  lo = mix(texelFetch(tex0, ivec2(a.x, b.y), 0), texelFetch(tex0, b, 0), w.x);
   o_color  = mix(up, lo, w.y);
}
