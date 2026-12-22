layout(std140, set = 0, binding = 0) uniform HwBlock
{
   mat4 mvp;
   vec4 eye_time; /* xyz: eye in model space, w: seconds */
   vec4 params;   /* x: alpha */
   vec4 tone;     /* x: gamma, y: contrast, z: brightness */
   vec4 color;    /* vertex colour scale */
} u;
