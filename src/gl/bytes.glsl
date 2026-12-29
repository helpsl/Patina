// To the 8 bits read back, all the images in one: uOrigin is where this one's corner is.
uniform ivec2 uOrigin;
uniform bool uSrgb;
layout(location = 0) out vec4 oBytes;
vec4 Bytes(vec4 v) {
    vec3 c = uSrgb ? vec3(ToSrgb(v.x), ToSrgb(v.y), ToSrgb(v.z)) : v.xyz;
    return vec4(Byte(c.x), Byte(c.y), Byte(c.z), Byte(v.w)) * (1.0 / 255.0);
}
