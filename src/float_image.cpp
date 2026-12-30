#include "float_image.hpp"

#include "detail.hpp"
#include "material_impl.hpp"

namespace patina::detail {

void FillUncovered(FloatImage& img, const std::vector<uint8_t>& covered, uint32_t w, uint32_t h, bool halves) {
    if (w <= 1 && h <= 1)
        return;
    const uint32_t coarseW = std::max(1u, (w + 1) / 2), coarseH = std::max(1u, (h + 1) / 2);
    FloatImage coarse(size_t(coarseW) * coarseH, {0, 0, 0, 0});
    std::vector<uint8_t> coarseCovered(size_t(coarseW) * coarseH, 0);
    const size_t rowsAtOnce = 65536 / w + 1;   // (small ones: on this thread)
    ParallelBlocks(coarseH, rowsAtOnce, [&](size_t from, size_t to) {
        for (uint32_t y = static_cast<uint32_t>(from); y < to; ++y)
            for (uint32_t x = 0; x < coarseW; ++x) {
                std::array<float, 4> sum{0, 0, 0, 0};
                int n = 0;
                for (uint32_t dy = 0; dy < 2; ++dy)
                    for (uint32_t dx = 0; dx < 2; ++dx) {
                        const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                        if (sx >= w || sy >= h || !covered[size_t(sy) * w + sx])
                            continue;
                        for (int k = 0; k < 4; ++k)
                            sum[k] += halves ? shared::ToHalf(img[size_t(sy) * w + sx][k]) : img[size_t(sy) * w + sx][k];
                        ++n;
                    }
                if (n) {
                    for (int k = 0; k < 4; ++k)
                        coarse[size_t(y) * coarseW + x][k] = sum[k] / n;
                    coarseCovered[size_t(y) * coarseW + x] = 1;
                }
            }
    });
    if (std::find(coarseCovered.begin(), coarseCovered.end(), 0) != coarseCovered.end())
        FillUncovered(coarse, coarseCovered, coarseW, coarseH, false);
    ParallelBlocks(h, rowsAtOnce, [&](size_t from, size_t to) {
        for (uint32_t y = static_cast<uint32_t>(from); y < to; ++y)
            for (uint32_t x = 0; x < w; ++x)
                if (!covered[size_t(y) * w + x])
                    img[size_t(y) * w + x] = coarse[size_t(y / 2) * coarseW + x / 2];
    });
}

Image ToBytes(const FloatImage& image, uint32_t width, uint32_t height) {
    Image out{width, height, std::vector<uint8_t>(image.size() * 4)};
    ParallelBlocks(image.size(), 65536, [&](size_t from, size_t to) {
        for (size_t i = from; i < to; ++i)
            for (int k = 0; k < 4; ++k)
                out.rgba[i * 4 + k] = static_cast<uint8_t>(shared::Byte(image[i][k]));
    });
    return out;
}

Image ToSrgbBytes(const FloatImage& image, uint32_t width, uint32_t height) {
    Image out{width, height, std::vector<uint8_t>(image.size() * 4)};
    ParallelBlocks(image.size(), 16384, [&](size_t from, size_t to) {
        for (size_t i = from; i < to; ++i)
            for (int k = 0; k < 4; ++k)
                out.rgba[i * 4 + k] = static_cast<uint8_t>(shared::Byte(k < 3 ? shared::ToSrgb(image[i][k]) : image[i][k]));
    });
    return out;
}

Image HalfMask(const SurfaceMaps& surface, const std::vector<float>& placement) {
    if (std::none_of(placement.begin(), placement.end(), [](float v) { return v * 255 >= 0.5f; }))
        return {};
    const uint32_t W = surface.width, H = surface.height;
    const uint32_t W2 = std::max(1u, W / 2), H2 = std::max(1u, H / 2);
    const size_t N2 = size_t(W2) * H2;
    std::vector<float> half(N2, 0.0f);
    std::vector<int32_t> halfChart(N2, -1);
    std::vector<uint8_t> have(N2, 0);
    ParallelRows(H2, [&](uint32_t y) {
        for (uint32_t x = 0; x < W2; ++x) {
            int32_t ids[4];
            int n = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                    if (sx < W && sy < H && surface.chart[size_t(sy) * W + sx] >= 0)
                        ids[n++] = surface.chart[size_t(sy) * W + sx];
                }
            if (!n)
                continue;
            int32_t best = ids[0];
            int bestCount = 0;
            for (int i = 0; i < n; ++i) {
                const int count = static_cast<int>(std::count(ids, ids + n, ids[i]));
                if (count > bestCount)
                    best = ids[i], bestCount = count;
            }
            const size_t h = size_t(y) * W2 + x;
            halfChart[h] = best;
            float sum = 0;
            int inside = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = x * 2 + dx, sy = y * 2 + dy;
                    const size_t j = size_t(sy) * W + sx;
                    if (sx < W && sy < H && surface.chart[j] == best && surface.dist[j] < shared::kInside)
                        sum += placement[j], ++inside;
                }
            if (inside) {
                half[h] = sum / float(inside);
                have[h] = 1;
            }
        }
    });
    for (int round = 0; round < 8; ++round) {
        std::vector<uint8_t> next = have;
        std::atomic<bool> grew{false};
        ParallelRows(H2, [&](uint32_t y) {
            for (uint32_t x = 0; x < W2; ++x) {
                const size_t h = size_t(y) * W2 + x;
                if (have[h] || halfChart[h] < 0)
                    continue;
                float sum = 0;
                int n = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = int(x) + dx, ny = int(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= int(W2) || ny >= int(H2))
                            continue;
                        const size_t q = size_t(ny) * W2 + nx;
                        if (have[q] && halfChart[q] == halfChart[h])
                            sum += half[q], ++n;
                    }
                if (n) {
                    half[h] = sum / float(n);
                    next[h] = 1;
                    grew = true;
                }
            }
        });
        have = std::move(next);
        if (!grew)
            break;
    }
    FloatImage grey(N2);
    for (size_t i = 0; i < N2; ++i)
        grey[i] = {half[i], half[i], half[i], 1};
    FillUncovered(grey, have, W2, H2);
    Image out{W2, H2, std::vector<uint8_t>(N2 * 4)};
    bool any = false;
    for (size_t i = 0; i < N2; ++i)
        for (int k = 0; k < 4; ++k) {
            out.rgba[i * 4 + k] = static_cast<uint8_t>(shared::Byte(grey[i][k]));
            any = any || (k == 0 && out.rgba[i * 4] != 0);
        }
    return any ? out : Image{};   // (the mean of a few faint texels: none at half size)
}

void KeepHeights(Textures& t, const std::vector<float>& own, const std::vector<float>& variant, const std::vector<uint8_t>& valid,
                         uint32_t w, uint32_t h) {
    // One range for both, so that a renderer can go from one to the other.
    float least = 1e30f, most = -1e30f;
    for (const std::vector<float>* heights : {&own, &variant})
        for (size_t i = 0; i < heights->size(); ++i)
            if (valid[i])
                least = std::min(least, (*heights)[i]), most = std::max(most, (*heights)[i]);
    if (!(least <= most))
        return;
    const auto kept = [&](const std::vector<float>& heights) {
        HeightImage out{w, h, {}, least, most};
        if (heights.empty())
            return HeightImage{};
        FloatImage filled(heights.size());
        for (size_t i = 0; i < heights.size(); ++i)
            filled[i] = {valid[i] ? heights[i] : 0.0f, 0, 0, 0};
        FillUncovered(filled, valid, w, h, false);
        out.values.resize(heights.size());
        ParallelBlocks(heights.size(), 65536, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i)
                out.values[i] = most > least ? static_cast<uint16_t>(shared::Clamp01(shared::Div(filled[i][0] - least, most - least)) * 65535.0f + 0.5f) : 0;
        });
        return out;
    };
    t.height = kept(own), t.variantHeight = kept(variant);
}

} // namespace patina::detail
