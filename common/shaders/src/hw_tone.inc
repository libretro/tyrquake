vec3 hw_tone(vec3 c)
{
   c = (c + u.tone.z - 0.5) * u.tone.y + 0.5;
   return pow(clamp(c, 0.0, 1.0), vec3(u.tone.x));
}
