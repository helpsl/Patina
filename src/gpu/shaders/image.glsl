// A host's image at a place, over a texel. Shared by C++ (images.hpp), Vulkan and WebGL2, which have ImageWord. The words
// (images.cpp): four an image -- how many pixels across and down (0: not given), where its first pixel is, and whether it
// repeats -- and two a pixel, 16 bits each of red and green, then blue and alpha: linear, the colours times the alpha.
// Each image is followed by itself at half the size, down to one pixel.
vec4 Between(const vec4 a, const vec4 b, const float t) {
    return vec4(a.xyz + (b.xyz - a.xyz) * t, a.w + (b.w - a.w) * t);
}
vec4 NoImage() { return vec4(vec3(0.0f, 0.0f, 0.0f), 0.0f); }
// (no further out than one pixel)
vec4 ImagePixel(const uint first, const int across, const int down, const bool repeats, const int x, const int y) {
    int i = x, j = y;
    if (repeats) {
        i = i < 0 ? i + across : i >= across ? i - across : i;
        j = j < 0 ? j + down : j >= down ? j - down : j;
    } else if (i < 0 || j < 0 || i >= across || j >= down)
        return NoImage();
    const uint at = first + 2u * uint(j * across + i);
    const uint rg = ImageWord(at), ba = ImageWord(at + 1u);
    const float one = 1.0f / 65535.0f;
    return vec4(vec3(float(rg & 0xffffu) * one, float(rg >> 16u) * one, float(ba & 0xffffu) * one), float(ba >> 16u) * one);
}
// u, v: 0 to 1 over it, v down.
vec4 ImageAtSize(const uint first, const int across, const int down, const bool repeats, const float u, const float v) {
    const float x = u * float(across) - 0.5f, y = v * float(down) - 0.5f;
    if (!(x >= -1.0f && y >= -1.0f && x <= float(across) && y <= float(down)))
        return NoImage();
    const int i = int(floor(x)), j = int(floor(y));
    const float s = x - floor(x), t = y - floor(y);
    return Between(Between(ImagePixel(first, across, down, repeats, i, j), ImagePixel(first, across, down, repeats, i + 1, j), s),
                   Between(ImagePixel(first, across, down, repeats, i, j + 1), ImagePixel(first, across, down, repeats, i + 1, j + 1), s), t);
}
// x, y: metres from its middle, y up; width: metres it is across; texel: metres.
vec4 ImageOver(const int image, const float x, const float y, const float width, const float texel) {
    const uint head = 4u * uint(image);
    int across = int(ImageWord(head)), down = int(ImageWord(head + 1u));
    uint first = ImageWord(head + 2u);
    const bool repeats = ImageWord(head + 3u) != 0u;
    if (across == 0 || !(width > 0.0f))
        return NoImage();
    float u = Div(x, width) + 0.5f, v = 0.5f - Div(Div(y, width) * float(across), float(down));
    if (repeats)
        u = u - floor(u), v = v - floor(v);
    float pixels = Div(texel, width) * float(across);   // that the texel is across
    while (pixels >= 2.0f && (across > 1 || down > 1)) {
        first += 2u * uint(across * down);
        across = max(1, across / 2), down = max(1, down / 2);
        pixels *= 0.5f;
    }
    const vec4 finer = ImageAtSize(first, across, down, repeats, u, v);
    if (pixels <= 1.0f || (across == 1 && down == 1))
        return finer;
    first += 2u * uint(across * down);
    return Between(finer, ImageAtSize(first, max(1, across / 2), max(1, down / 2), repeats, u, v), pixels - 1.0f);
}
vec3 ImageColour(const vec4 pixel) {
    return pixel.w > 0.0f ? vec3(Div(pixel.xyz.x, pixel.w), Div(pixel.xyz.y, pixel.w), Div(pixel.xyz.z, pixel.w)) : vec3(0.0f, 0.0f, 0.0f);
}
