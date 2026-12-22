/* Direct3D 9 shaders of the hardware rasteriser: the same stages as
 * hw*.vert / hw*.frag, for shader model 2.  Registers c0..c7 hold the
 * constant block as it is (the matrix by columns); c8.xy is the half
 * pixel a Direct3D 9 rasteriser is off by, in clip units. */
float4 m0 : register(c0);
float4 m1 : register(c1);
float4 m2 : register(c2);
float4 m3 : register(c3);
float4 eye_time : register(c4);
float4 params : register(c5);
float4 tone : register(c6);
float4 tint : register(c7);
float4 halfpixel : register(c8);
sampler2D tex0 : register(s0);
sampler2D tex1 : register(s1);

struct VIN
{
   float3 pos : POSITION;
   float2 st : TEXCOORD0;
   float2 lm : TEXCOORD1;
   float4 color : COLOR0;
};

struct VOUT
{
   float4 pos : POSITION;
   float4 uv : TEXCOORD0;
   float4 color : TEXCOORD1;
   float4 wpos : TEXCOORD2;
};

VOUT vs_world(VIN i)
{
   VOUT o;
   o.uv    = float4(i.st, i.lm);
   o.color = i.color * tint;
   o.wpos  = float4(i.pos, 1.0);
   o.pos   = m0 * i.pos.x + m1 * i.pos.y + m2 * i.pos.z + m3;
   o.pos.xy += halfpixel.xy * o.pos.w;
   return o;
}

VOUT vs_screen(VIN i)
{
   VOUT o;
   o.uv    = float4(i.st, 0.5, 0.5);
   o.color = i.color * tint;
   o.wpos  = float4(i.pos, 1.0);
   o.pos   = float4(i.pos.xy * m0.xy + m1.xy + halfpixel.xy, i.pos.z, 1.0) * i.lm.x;
   return o;
}

float3 hw_tone(float3 c)
{
   c = (c + tone.z - 0.5) * tone.y + 0.5;
   return pow(saturate(c), tone.x);
}

float4 ps_lit(VOUT i) : COLOR0
{
   float4 t = tex2D(tex0, i.uv.xy);
   float3 l = tex2D(tex1, i.uv.zw).rgb * i.color.rgb * 4.0;
   clip(t.a - 0.25);
   if (t.a < 0.75)
      l = float3(1.0, 1.0, 1.0);
   return float4(hw_tone(t.rgb * l), 1.0);
}

float4 ps_turb(VOUT i) : COLOR0
{
   float2 st = i.uv.xy + 0.125 * sin(i.uv.yx * 3.14159265 + eye_time.w * 0.98174770);
   float4 t  = tex2D(tex0, st);
   return float4(hw_tone(t.rgb), params.x);
}

float4 ps_sky(VOUT i) : COLOR0
{
   float3 d = i.wpos.xyz - eye_time.xyz;
   float len;
   float2 st;
   float4 back;
   float4 front;
   d.z  *= 3.0;
   len   = 378.0 / length(d);
   st    = d.xy * len;
   back  = tex2D(tex0, (st + eye_time.w * 8.0) / 128.0);
   front = tex2D(tex1, (st + eye_time.w * 16.0) / 128.0);
   return float4(hw_tone(lerp(back.rgb, front.rgb, front.a)), 1.0);
}

float4 ps_flat(VOUT i) : COLOR0
{
   float4 t = tex2D(tex0, i.uv.xy) * i.color;
   clip(t.a - 0.004);
   return float4(hw_tone(t.rgb), t.a);
}
