#include "images.hpp"

#include <array>
#include <cmath>
#include <limits>

namespace patina::detail {

namespace {

using Pixel = std::array<float, 4>;   // linear, the colours times the alpha
struct Pixels {
    uint32_t width, height;
    std::vector<Pixel> values;
};

float Linear(uint8_t srgb) {
    const float x = srgb / 255.0f;
    return x <= 0.04045f ? x / 12.92f : shared::Pow((x + 0.055f) / 1.055f, 2.4f);
}

Pixels Decoded(const Image& image, bool linear) {
    std::array<float, 256> table;
    for (int i = 0; i < 256; ++i)
        table[i] = linear ? i / 255.0f : Linear(static_cast<uint8_t>(i));
    Pixels out{image.width, image.height, std::vector<Pixel>(image.rgba.size() / 4)};
    for (size_t i = 0; i < out.values.size(); ++i) {
        const uint8_t* p = &image.rgba[4 * i];
        const float alpha = p[3] / 255.0f;
        out.values[i] = {table[p[0]] * alpha, table[p[1]] * alpha, table[p[2]] * alpha, alpha};
    }
    return out;
}

// Along one side, to `to` pixels from more: each the mean of what it covers.
template <class At, class Put>
void Shrink(uint32_t from, uint32_t to, const At& at, const Put& put) {
    const float step = float(from) / float(to);
    for (uint32_t i = 0; i < to; ++i) {
        const float begin = i * step, end = begin + step;
        Pixel sum{};
        for (uint32_t j = static_cast<uint32_t>(begin); j < from && float(j) < end; ++j) {
            const float share = (std::min(end, float(j + 1)) - std::max(begin, float(j))) / step;
            for (int k = 0; k < 4; ++k)
                sum[k] += at(j)[k] * share;
        }
        put(i, sum);
    }
}

Pixels Halved(const Pixels& in) {
    const uint32_t w = std::max(1u, in.width / 2), h = std::max(1u, in.height / 2);
    Pixels narrow{w, in.height, std::vector<Pixel>(size_t(w) * in.height)}, out{w, h, std::vector<Pixel>(size_t(w) * h)};
    for (uint32_t y = 0; y < in.height; ++y)
        Shrink(in.width, w, [&](uint32_t x) { return in.values[size_t(y) * in.width + x]; }, [&](uint32_t x, const Pixel& p) { narrow.values[size_t(y) * w + x] = p; });
    for (uint32_t x = 0; x < w; ++x)
        Shrink(in.height, h, [&](uint32_t y) { return narrow.values[size_t(y) * w + x]; }, [&](uint32_t y, const Pixel& p) { out.values[size_t(y) * w + x] = p; });
    return out;
}

uint32_t Sixteen(float x) { return static_cast<uint32_t>(std::floor(std::clamp(x, 0.0f, 1.0f) * 65535.0f + 0.5f)); }

void Append(std::vector<uint32_t>& words, const Pixels& pixels) {
    for (const Pixel& p : pixels.values)
        words.push_back(Sixteen(p[0]) | Sixteen(p[1]) << 16), words.push_back(Sixteen(p[2]) | Sixteen(p[3]) << 16);
}

} // namespace

std::vector<uint32_t> ImageWords(const Material::Impl& m, const Look& look) {
    std::vector<uint32_t> words(4 * m.images.size(), 0);
    for (size_t i = 0; i < m.images.size(); ++i) {
        const auto given = look.images.find(m.images[i].name);
        if (given == look.images.end())
            continue;
        const Image& image = given->second;
        words[4 * i] = image.width, words[4 * i + 1] = image.height;
        words[4 * i + 2] = static_cast<uint32_t>(words.size()), words[4 * i + 3] = m.images[i].repeats;
        Pixels level = Decoded(image, m.images[i].linear);
        Append(words, level);
        while (level.width > 1 || level.height > 1) {
            level = Halved(level);
            Append(words, level);
        }
    }
    return words;
}

} // namespace patina::detail
