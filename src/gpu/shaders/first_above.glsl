// The first covered texel above one that isn't, from the smaller images (pyramid.comp), one after the other.
bool FirstAbove(uvec2 at, uint w, uint h, U1 covers, out uint found) {
    found = 0;
    uint from = 0;
    uvec2 s = at;
    while (w > 1 || h > 1) {
        w = (w + 1) / 2, h = (h + 1) / 2, s /= 2;
        found = from + s.y * w + s.x;
        if (covers.v[found] != 0)
            return true;
        from += w * h;
    }
    return false;
}
uint Packed(vec4 v) { return Byte(v.x) | Byte(v.y) << 8 | Byte(v.z) << 16 | Byte(v.w) << 24; }
