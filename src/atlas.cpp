#include <patina/atlas.hpp>

#include "detail.hpp"

#include <bit>
#include <cstdio>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>

namespace patina {

using namespace detail;

namespace {

using Point = std::array<float, 2>;
constexpr float kQuarter = 1.57079632679f;   // a quarter turn

// The convex hull of points (Andrew's monotone chain), anticlockwise.
std::vector<Point> Hull(std::vector<Point> p) {
    std::sort(p.begin(), p.end());
    p.erase(std::unique(p.begin(), p.end()), p.end());
    if (p.size() < 3)
        return p;
    auto cross = [](const Point& o, const Point& a, const Point& b) {
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
    };
    std::vector<Point> h(2 * p.size());
    size_t k = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0)
            --k;
        h[k++] = p[i];
    }
    for (size_t i = p.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross(h[k - 2], h[k - 1], p[i - 1]) <= 0)
            --k;
        h[k++] = p[i - 1];
    }
    h.resize(k - 1);
    return h;
}

// The turn (radians, within +-45 degrees) that puts the points in their
// smallest box: one of the hull's edges lies along a side of it. 0 unless a
// turn makes the box clearly smaller (an upright rectangle stays as it is).
float SmallestBoxTurn(const std::vector<Point>& points) {
    const std::vector<Point> hull = Hull(points);
    auto area = [&](float a) {
        const float c = shared::Cos(a), s = shared::Sin(a);
        float u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
        for (const Point& q : hull) {
            const float u = c * q[0] - s * q[1], v = s * q[0] + c * q[1];
            u0 = std::min(u0, u), u1 = std::max(u1, u), v0 = std::min(v0, v), v1 = std::max(v1, v);
        }
        return (u1 - u0) * (v1 - v0);
    };
    float best = 0, bestArea = area(0);
    for (size_t i = 0; i < hull.size(); ++i) {
        const Point& a = hull[i];
        const Point& b = hull[(i + 1) % hull.size()];
        float turn = -shared::Atan2(b[1] - a[1], b[0] - a[0]); // that edge along u
        turn -= kQuarter * std::round(turn / kQuarter);           // within +-45 degrees: a box turned 90 is the same box
        const float ar = area(turn);
        if (ar < bestArea * 0.97f)
            best = turn, bestArea = ar;
    }
    return best;
}

// A chart's texels, padding included: per row, the runs [from, to) it covers;
// and its rows in the order a fit is tested (by halves: the middle, the
// quarters, ...: a collision shows within a few rows).
struct Mask {
    uint32_t w = 0, h = 0;
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> rows;
    std::vector<uint32_t> testOrder;
    std::vector<uint32_t> widest;                 // of each row, its longest run
    uint32_t at = 0;                              // the row of the longest
    uint32_t coreFrom = 0, coreTo = 0, core = 0;  // the rows round its widest that are at least half as wide, and the least of those
    size_t area = 0;
    uint64_t shape = 0;   // a hash of w, h, rows: masks alike (a grating's bars) share a search start
    // All that is worked out from w, h and rows.
    void summarise() {
        shape = 1469598103934665603ull;
        auto mix = [&](uint64_t v) { shape = (shape ^ v) * 1099511628211ull; };
        mix(w), mix(h);
        for (const auto& row : rows) {
            mix(row.size());
            for (const auto& [from, to] : row)
                mix(from), mix(to);
        }
        testOrder.clear();
        std::vector<uint8_t> seen(h, 0);
        for (uint32_t step = std::bit_floor(std::max<uint32_t>(h, 1)); step > 0; step /= 2)
            for (uint32_t r = step / 2; r < h; r += std::max<uint32_t>(step, 1))
                if (!seen[r] && !rows[r].empty())
                    seen[r] = 1, testOrder.push_back(r);
        for (uint32_t r = 0; r < h; ++r)
            if (!seen[r] && !rows[r].empty())
                testOrder.push_back(r);
        widest.assign(h, 0);
        for (uint32_t r = 0; r < h; ++r)
            for (const auto& [from, to] : rows[r])
                widest[r] = std::max(widest[r], to - from);
        at = coreFrom = static_cast<uint32_t>(std::max_element(widest.begin(), widest.end()) - widest.begin());
        coreTo = coreFrom + 1;
        core = widest[coreFrom];
        const uint32_t half = (core + 1) / 2;
        while (coreFrom > 0 && widest[coreFrom - 1] >= half)
            core = std::min(core, widest[--coreFrom]);
        while (coreTo < h && widest[coreTo] >= half)
            core = std::min(core, widest[coreTo++]);
    }
};

// Which texels are taken: a bit each, rows of 64-bit words.
struct Occupancy {
    uint32_t width = 0, height = 0, words = 0;
    std::vector<uint64_t> bits;
    // of each row, its longest free run, or that some time ago (rows only fill up: never less than it is); and whether it may be less now
    mutable std::vector<uint32_t> room;
    mutable std::vector<uint8_t> stale;
    Occupancy(uint32_t w, uint32_t h) : width(w), height(h), words((w + 63) / 64), bits(size_t(words) * h, 0), room(h, w), stale(h, 0) {}
    // the first taken texel of row y in [from, to), or `to` if none
    uint32_t firstTaken(uint32_t y, uint32_t from, uint32_t to) const {
        const uint64_t* row = &bits[size_t(y) * words];
        for (uint32_t x = from; x < to;) {
            const uint32_t word = x / 64, bit = x % 64;
            const uint64_t taken = row[word] >> bit;
            if (taken)
                return std::min(to, x + static_cast<uint32_t>(std::countr_zero(taken)));
            x = (word + 1) * 64;
        }
        return to;
    }
    // the first free texel of row y at or past x (width if none)
    uint32_t firstFree(uint32_t y, uint32_t x) const {
        const uint64_t* row = &bits[size_t(y) * words];
        while (x < width) {
            const uint32_t word = x / 64, bit = x % 64;
            const uint64_t freeBits = ~row[word] >> bit;
            if (freeBits)
                return std::min(width, x + static_cast<uint32_t>(std::countr_zero(freeBits)));
            x = (word + 1) * 64;
        }
        return width;
    }
    void take(uint32_t y, uint32_t from, uint32_t to) {
        uint64_t* row = &bits[size_t(y) * words];
        for (uint32_t x = from; x < to; ++x)
            row[x / 64] |= uint64_t(1) << (x % 64);
    }
    // whether the mask fits with its corner at (x, y); if not, the next x worth trying in this row
    bool fits(const Mask& m, uint32_t x, uint32_t y, uint32_t& next) const {
        for (uint32_t r : m.testOrder)
            for (const auto& [from, to] : m.rows[r]) {
                const uint32_t t = firstTaken(y + r, x + from, x + to);
                if (t < x + to) {
                    next = std::max(x + from + 1, firstFree(y + r, t)) - from;
                    return false;
                }
            }
        return true;
    }
    // The first x at or past `from` the mask fits at in row y; width if none. Some of its rows are held against every x at
    // once, 64 a word: a bit stays set where a run of so many from there on is free. What is left is tried one by one.
    uint32_t firstFit(const Mask& m, uint32_t from, uint32_t y) const {
        if (from + m.w > width)
            return width;
        const uint32_t last = width - m.w, end = last / 64 + 1;   // (words of x)
        fit.assign(end, ~uint64_t(0));
        runs.assign(words + 1, 0);
        fit[from / 64] &= ~uint64_t(0) << from % 64;
        std::fill(fit.begin(), fit.begin() + from / 64, 0);
        fit[end - 1] &= ~uint64_t(0) >> (63 - last % 64);
        const uint32_t many = std::min<uint32_t>(4, static_cast<uint32_t>(m.testOrder.size()) + 1);
        for (uint32_t q = 0; q < many; ++q) {
            const uint32_t r = q ? m.testOrder[q - 1] : m.at;
            const uint64_t* row = &bits[size_t(y + r) * words];
            for (const auto& [start, to] : m.rows[r]) {
                for (uint32_t k = 0; k < words; ++k)
                    runs[k] = ~row[k];
                for (uint32_t has = 1, by; has < to - start; has += by) {
                    by = std::min(has, to - start - has);
                    down(runs.data(), runs.data(), words, by);
                }
                down(fit.data(), runs.data(), end, start);
            }
            uint64_t any = 0;
            for (uint64_t word : fit)
                any |= word;
            if (!any)
                return width;
        }
        uint32_t none = 0;
        for (uint32_t k = from / 64; k < end; ++k)
            for (uint64_t left = fit[k]; left; left &= left - 1)
                if (const uint32_t x = k * 64 + static_cast<uint32_t>(std::countr_zero(left)); fits(m, x, y, none))
                    return x;
        return width;
    }
    // Of `into`'s bits, those whose bit `by` further on in `of` (0 past its end) is set too.
    void down(uint64_t* into, const uint64_t* of, uint32_t count, uint32_t by) const {
        const uint32_t skip = by / 64, bit = by % 64;
        const uint32_t whole = std::min(count, skip < words ? words - skip : 0);
        for (uint32_t k = 0; k < whole; ++k)   // (one word is kept past the end, 0; shifted twice, as 64 at once is no shift)
            into[k] &= of[k + skip] >> bit | of[k + skip + 1] << 1 << (63 - bit);
        std::fill(into + whole, into + count, 0);
    }
    mutable std::vector<uint64_t> fit, runs;
    uint32_t longestFree(uint32_t y) const {
        uint32_t most = 0;
        for (uint32_t x = firstFree(y, 0); width - x > most;) {
            const uint32_t to = firstTaken(y, x, width);
            most = std::max(most, to - x);
            x = firstFree(y, to);
        }
        return most;
    }
    // The first row at or past y with room, in each row the mask covers, for the longest run it has there. (Most of an atlas
    // is rows too full for a chart: they are passed over by this, without a look at what is taken in them.)
    uint32_t firstWithRoom(const Mask& m, uint32_t y) const {
        for (uint32_t clear = y + m.coreFrom; y + m.h <= height; ++y) {
            // the core's rows from the far end: a row too full for any of them is too full for all that reach it
            for (uint32_t r = y + m.coreTo; r > std::max(clear, y + m.coreFrom); --r)
                if (room[r - 1] < m.core) {
                    clear = y + m.coreTo;
                    y = r - m.coreFrom;
                    r = y + m.coreTo + 1;
                    if (y + m.h > height)
                        return y;
                }
            clear = y + m.coreTo;
            uint32_t r = 0;
            while (r < m.h && room[y + r] >= m.widest[r])
                ++r;
            if (r == m.h)
                return y;
        }
        return y;
    }
    // the lowest (then leftmost) place the mask fits, at most maxY up.
    // Texels are only ever taken, so where a mask like this one was searched before, every place
    // before where that search ended is still no fit: the search starts there (the same answer,
    // without rescanning a grating's thousand bars' worth of rows for each bar).
    bool place(const Mask& m, uint32_t maxY, uint32_t& px, uint32_t& py) const {
        if (m.w > width)
            return false;
        Start& start = startFor(m);
        const uint32_t steps = words * std::bit_width(m.widest[m.at]) / 16;   // (what firstFit costs, in tries of fits)
        for (uint32_t y = firstWithRoom(m, start.y); y + m.h <= height && y <= maxY; y = firstWithRoom(m, y + 1)) {
            // step by step at first (most often enough), then all at once
            uint32_t x = y == start.y ? start.x : 0, next = 0;
            bool found = false;
            for (uint32_t tries = 0; tries <= steps && x + m.w <= width && !(found = fits(m, x, y, next)); ++tries)
                x = next;
            const bool hard = !found && x + m.w <= width;
            if (hard)
                found = (x = firstFit(m, x, y)) < width;
            if (found) {
                px = x, py = y;
                start.y = y, start.x = x;
                return true;
            }
            if (const uint32_t row = y + m.at; hard && stale[row])
                room[row] = longestFree(row), stale[row] = 0;
        }
        // none up to maxY (or the top)
        const uint32_t searched = std::min<uint64_t>(uint64_t(maxY) + 1, height);
        if (searched > start.y)
            start.y = searched, start.x = 0;
        return false;
    }
    struct Start {
        const Mask* like = nullptr;
        uint32_t y = 0, x = 0;
    };
    mutable std::unordered_map<uint64_t, std::vector<Start>> starts;
    Start& startFor(const Mask& m) const {
        auto& list = starts[m.shape];
        for (Start& s : list)
            if (s.like->w == m.w && s.like->h == m.h && s.like->rows == m.rows)
                return s;
        list.push_back(Start{&m});
        return list.back();
    }
    void mark(const Mask& m, uint32_t x, uint32_t y) {
        for (uint32_t r = 0; r < m.h; ++r) {
            for (const auto& [from, to] : m.rows[r])
                take(y + r, x + from, x + to);
            stale[y + r] = 1;
        }
    }
};

// Triangles of one face laid out together: at one density, and near each other.
struct Patch {
    uint32_t face;
    int band;                          // 0 the finest; each one more halves the density
    std::vector<uint32_t> triangles;   // the first index of each
    std::vector<uint32_t> vertices;
    float turn = 0;                    // that puts it in its smallest box, about `origin`
    Point origin{};
    // Its density is 2^-band of the finest charts'.
    float scale() const { return std::ldexp(1.0f, -band); }
};
constexpr int kCoarsestBand = 5;

// The band of a triangle (its first index `i`), by its distance from the focus.
int BandOf(const Mesh& mesh, uint32_t i, const Pose& pose, const LayOutOptions& options) {
    const Vertex* tv[3] = {&mesh.vertices[mesh.indices[i]], &mesh.vertices[mesh.indices[i + 1]], &mesh.vertices[mesh.indices[i + 2]]};
    const Vec3 c = (pose.point(mesh.vertices[mesh.indices[i]].position) +
                    pose.point(mesh.vertices[mesh.indices[i + 1]].position) +
                    pose.point(mesh.vertices[mesh.indices[i + 2]].position)) *
                   (1.0f / 3);
    const float d = Length(c - *options.focus);
    int band = 0;
    for (float r = options.focusRadius; d > r && band < kCoarsestBand; r *= 2)
        ++band;
    // (turned away from the focus: seen from elsewhere, if at all)
    const Vec3 n = pose.direction(tv[0]->normal) + pose.direction(tv[1]->normal) + pose.direction(tv[2]->normal);
    if (Dot(n, *options.focus - c) < 0)
        band += 2;
    return std::min(band, kCoarsestBand);
}

// Each face's triangles by band and by tiles of its UVs: a band round a whole cylinder would be a ring as long as its
// circumference.
std::vector<Patch> PatchesOf(const Mesh& mesh, const Pose& pose, const LayOutOptions& options) {
    const float tile = 0.6f / pose.scale;   // of the face UVs' units
    std::vector<Patch> patches;
    for (uint32_t f = 0; f < mesh.faces.size(); ++f) {
        const Face& face = mesh.faces[f];
        std::map<std::tuple<int, int64_t, int64_t>, size_t> byBandAndTile;
        for (uint32_t i = face.firstIndex; i + 2 < face.firstIndex + face.indexCount; i += 3) {
            const Vertex* tv[3] = {&mesh.vertices[mesh.indices[i]], &mesh.vertices[mesh.indices[i + 1]], &mesh.vertices[mesh.indices[i + 2]]};
            const int64_t tu = static_cast<int64_t>(std::floor((tv[0]->uv[0] + tv[1]->uv[0] + tv[2]->uv[0]) / 3 / tile));
            const int64_t tw = static_cast<int64_t>(std::floor((tv[0]->uv[1] + tv[1]->uv[1] + tv[2]->uv[1]) / 3 / tile));
            const int band = options.focus ? BandOf(mesh, i, pose, options) : 0;
            const auto [it, inserted] = byBandAndTile.try_emplace({band, tu, tw}, patches.size());
            if (inserted)
                patches.push_back({f, band, {}, {}});
            patches[it->second].triangles.push_back(i);
        }
    }
    return patches;
}

// A vertex belongs to the first patch that uses it; the others get copies.
void GiveVertices(Mesh& mesh, std::vector<Patch>& patches, std::vector<uint32_t>& copiedFrom) {
    std::unordered_map<uint32_t, size_t> owner;
    for (size_t g = 0; g < patches.size(); ++g) {
        std::unordered_map<uint32_t, uint32_t> copies;
        std::vector<uint32_t>& verts = patches[g].vertices;
        for (uint32_t t : patches[g].triangles)
            for (uint32_t k = 0; k < 3; ++k) {
                uint32_t& index = mesh.indices[t + k];
                const auto [it, first] = owner.try_emplace(index, g);
                if (first || it->second == g) {
                    verts.push_back(index);
                    continue;
                }
                auto c = copies.find(index);
                if (c == copies.end()) {
                    const Vertex copy = mesh.vertices[index];
                    mesh.vertices.push_back(copy);
                    copiedFrom.push_back(index);
                    c = copies.emplace(index, static_cast<uint32_t>(mesh.vertices.size() - 1)).first;
                    owner[c->second] = g;
                }
                index = c->second;
                verts.push_back(index);
            }
        std::sort(verts.begin(), verts.end());
        verts.erase(std::unique(verts.begin(), verts.end()), verts.end());
    }
}

void Log(const Mesh& mesh, const Patch& patch) {
    float u0 = std::numeric_limits<float>::max(), v0 = u0, u1 = -u0, v1 = -u0;
    for (uint32_t i : patch.vertices) {
        u0 = std::min(u0, mesh.vertices[i].uv[0]);
        u1 = std::max(u1, mesh.vertices[i].uv[0]);
        v0 = std::min(v0, mesh.vertices[i].uv[1]);
        v1 = std::max(v1, mesh.vertices[i].uv[1]);
    }
    std::printf("    face %u band %d: %.0f x %.0f units, %zu tris\n", patch.face, patch.band, u1 - u0, v1 - v0, patch.triangles.size());
}

void TurnToSmallestBox(const Mesh& mesh, Patch& patch) {
    std::vector<Point> points;
    for (uint32_t i : patch.vertices)
        points.push_back({mesh.vertices[i].uv[0], mesh.vertices[i].uv[1]});
    patch.turn = SmallestBoxTurn(points);
    if (!points.empty())
        patch.origin = points.front();
}

// A patch as texels, at a density and turn, and where its UVs land in them.
struct Raster {
    Mask mask;
    float u0 = 0, v0 = 0;
};
Raster Rasterise(const Mesh& mesh, const Patch& patch, float k, float turn) {
    Raster out;
    const float cs = shared::Cos(turn), sn = shared::Sin(turn);
    auto local = [&](uint32_t i) {
        const float u = mesh.vertices[i].uv[0] - patch.origin[0], v = mesh.vertices[i].uv[1] - patch.origin[1];
        return Point{(cs * u - sn * v) * k, (sn * u + cs * v) * k};
    };
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (uint32_t i : patch.vertices) {
        const Point p = local(i);
        x0 = std::min(x0, p[0]), x1 = std::max(x1, p[0]), y0 = std::min(y0, p[1]), y1 = std::max(y1, p[1]);
    }
    // texel coordinates: the box's corner kPadding in from the mask's
    out.u0 = kPadding - x0, out.v0 = kPadding - y0;
    Mask& mask = out.mask;
    mask.w = static_cast<uint32_t>(std::floor(x1 - x0 + 2 * kPadding + 0.5f)) + 1;
    mask.h = static_cast<uint32_t>(std::floor(y1 - y0 + 2 * kPadding + 0.5f)) + 1;
    std::vector<uint8_t> cover(size_t(mask.w) * mask.h, 0);
    const float reach = kPadding + 0.5f;
    for (uint32_t t : patch.triangles) {
        const auto corner = [&](int j) {
            const Point p = local(mesh.indices[t + j]);
            return shared::vec2(p[0] + out.u0, p[1] + out.v0);
        };
        const shared::vec2 tp[3] = {corner(0), corner(1), corner(2)};
        const int bx0 = std::max(0, static_cast<int>(std::floor(std::min({tp[0].x, tp[1].x, tp[2].x}) - reach)));
        const int bx1 = std::min<int>(mask.w - 1, static_cast<int>(std::ceil(std::max({tp[0].x, tp[1].x, tp[2].x}) + reach)));
        const int by0 = std::max(0, static_cast<int>(std::floor(std::min({tp[0].y, tp[1].y, tp[2].y}) - reach)));
        const int by1 = std::min<int>(mask.h - 1, static_cast<int>(std::ceil(std::max({tp[0].y, tp[1].y, tp[2].y}) + reach)));
        const RowSpan span(tp[0], tp[1], tp[2], reach);
        for (int y = by0; y <= by1; ++y) {
            uint8_t* row = &cover[size_t(y) * mask.w];
            // Marks the texel if it is in reach; whether it is well inside that (no rounding decides it).
            auto deep = [&](int x) {
                const shared::vec2 c(x + 0.5f, y + 0.5f);
                const float d = shared::NearTriangle(tp[0] - c, tp[1] - c, tp[2] - c).apart;
                if (d <= reach)
                    row[x] = 1;
                return d <= reach - 0.01f;
            };
            // What is in reach of a triangle is convex: between two texels well inside, all are.
            int from = bx0, to = bx1;
            span.clip(y + 0.5f, from, to);
            while (from <= to && row[from])   // (marked by a triangle before)
                ++from;
            while (from <= to && row[to])
                --to;
            while (from <= to && !deep(from))
                ++from;
            while (to > from && !deep(to))
                --to;
            for (int x = from + 1; x < to; ++x)
                row[x] = 1;
        }
    }
    mask.rows.resize(mask.h);
    for (uint32_t y = 0; y < mask.h; ++y)
        for (uint32_t x = 0; x < mask.w;) {
            if (!cover[size_t(y) * mask.w + x]) {
                ++x;
                continue;
            }
            uint32_t e = x;
            while (e < mask.w && cover[size_t(y) * mask.w + e])
                ++e;
            mask.rows[y].push_back({x, e});
            mask.area += e - x;
            x = e;
        }
    mask.summarise();
    return out;
}
// As it is and a quarter turn more: whichever packs better is taken.
using BothTurns = std::array<Raster, 2>;

struct Place {
    uint32_t x, y;
    uint32_t turned;   // which of BothTurns
};
struct Packing {
    std::vector<Place> places;   // a patch each
    uint32_t width = 0, height = 0;   // what the patches reach
    bool placedAll = true;
};
Packing Pack(const std::vector<BothTurns>& rasters, const std::vector<size_t>& order, uint32_t width, uint32_t maxHeight) {
    Occupancy occupied(width, maxHeight);
    Packing out;
    out.places.resize(rasters.size());
    uint32_t right = 0, top = 0;
    for (size_t g : order) {
        constexpr uint32_t kNowhere = 2;
        Place best{0, 0, kNowhere};
        for (uint32_t q = 0; q < 2; ++q) {
            uint32_t x = 0, y = 0;
            const uint32_t maxY = best.turned == kNowhere ? maxHeight : best.y;
            if (occupied.place(rasters[g][q].mask, maxY, x, y) && (best.turned == kNowhere || y < best.y || (y == best.y && x < best.x)))
                best = {x, y, q};
        }
        if (best.turned == kNowhere) {
            out.placedAll = false;
            break;
        }
        const Mask& mask = rasters[g][best.turned].mask;
        occupied.mark(mask, best.x, best.y);
        out.places[g] = best;
        right = std::max(right, best.x + mask.w);
        top = std::max(top, best.y + mask.h);
    }
    out.width = (right + 7) / 8 * 8;
    out.height = (top + 7) / 8 * 8;
    return out;
}

// The biggest first, in an order fixed by the part alone.
std::vector<size_t> PackingOrder(const std::vector<BothTurns>& rasters) {
    std::vector<size_t> order(rasters.size());
    for (size_t g = 0; g < order.size(); ++g)
        order[g] = g;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const Mask &ma = rasters[a][0].mask, &mb = rasters[b][0].mask;
        const uint32_t ha = std::max(ma.w, ma.h), hb = std::max(mb.w, mb.h);
        return ha != hb ? ha > hb : ma.area > mb.area;
    });
    return order;
}

// Moves a patch's UVs to its place in the atlas.
Atlas::Chart WriteChart(Mesh& mesh, const Atlas& atlas, const Patch& patch, const Raster& raster, const Place& place) {
    const float k = atlas.texelsPerUnit * patch.scale();
    const float turn = patch.turn + float(place.turned) * kQuarter;
    const float cs = shared::Cos(turn), sn = shared::Sin(turn);
    for (uint32_t v : patch.vertices) {
        Vertex& vx = mesh.vertices[v];
        const float u = vx.uv[0] - patch.origin[0], w = vx.uv[1] - patch.origin[1];
        vx.uv[0] = (place.x + raster.u0 + (cs * u - sn * w) * k) / float(atlas.width);
        vx.uv[1] = (place.y + raster.v0 + (sn * u + cs * w) * k) / float(atlas.height);
    }
    Atlas::Chart chart;
    chart.triangles = patch.triangles;
    chart.x0 = static_cast<int>(place.x);
    chart.y0 = static_cast<int>(place.y);
    chart.x1 = chart.x0 + static_cast<int>(raster.mask.w);
    chart.y1 = chart.y0 + static_cast<int>(raster.mask.h);
    chart.scale = patch.scale();
    chart.angle = turn;
    return chart;
}

} // namespace

Atlas LayOut(Mesh& mesh, const Pose& pose, float texelsPerUnit, const LayOutOptions& options) {
    const uint32_t maxSize = options.maxSize;
    Atlas atlas;
    std::vector<Patch> patches = PatchesOf(mesh, pose, options);
    GiveVertices(mesh, patches, atlas.copiedFrom);
    // (the bake reads the face UVs as they were)
    atlas.faceUV.resize(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); ++i)
        atlas.faceUV[i] = {mesh.vertices[i].uv[0], mesh.vertices[i].uv[1]};
    for (Patch& patch : patches) {
        if (options.logCharts)
            Log(mesh, patch);
        TurnToSmallestBox(mesh, patch);
    }

    // Each attempt that doesn't fit is followed by one at a lower density: by the square root of the overflow at first, which
    // suits a part bound by its area; the 24th takes any size that places every chart. A long thin part may place nothing
    // by then: it goes on by the whole overflow, and after 48 a chart left out counts as a quarter over, at least.
    // Up to the 48th they must not change, or parts laid out before would get another layout.
    constexpr int kByAreaUntil = 24, kAnySizeFrom = 23, kLeftOutCountsFrom = 48, kAttempts = 96;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        std::vector<BothTurns> rasters(patches.size());
        ParallelRows(static_cast<uint32_t>(2 * patches.size()), [&](uint32_t gq) {
            const size_t g = gq / 2, q = gq % 2;
            const float k = texelsPerUnit * patches[g].scale();
            rasters[g][q] = Rasterise(mesh, patches[g], k, patches[g].turn + float(q) * kQuarter);
        });
        size_t area = 0;
        uint32_t widest = 0;
        for (const BothTurns& r : rasters) {
            area += r[0].mask.area;
            widest = std::max(widest, std::min(r[0].mask.w, r[1].mask.w));
        }
        const std::vector<size_t> order = PackingOrder(rasters);

        // A width a little over the square root of what they cover; wider while the packing comes out taller than the cap.
        uint32_t width = std::max<uint32_t>(widest, static_cast<uint32_t>(std::sqrt(float(area)) * 1.05f));
        width = (width + 7) / 8 * 8;
        bool placedAll = true;
        float over = 1;   // how much too tall the last packing came out, at the widest
        for (int widen = 0; widen < 8; ++widen) {
            const Packing packing = Pack(rasters, order, width, std::max<uint32_t>(maxSize, 2 * width) + 64);
            placedAll = packing.placedAll;
            if (placedAll && ((packing.height <= maxSize && width <= maxSize) || attempt >= kAnySizeFrom)) {
                atlas.width = packing.width;
                atlas.height = packing.height;
                atlas.texelsPerUnit = texelsPerUnit;
                for (size_t g : order)
                    atlas.charts.push_back(WriteChart(mesh, atlas, patches[g], rasters[g][packing.places[g].turned], packing.places[g]));
                return atlas;
            }
            if (width < maxSize && (!placedAll || packing.height > maxSize)) {
                width = std::min<uint32_t>(maxSize, (static_cast<uint32_t>(width * 1.12f) + 7) / 8 * 8);
            } else {
                over = placedAll ? float(packing.height) / maxSize : 2.0f;
                break;
            }
        }
        if (attempt >= kLeftOutCountsFrom && !placedAll)
            over = std::max(over, 1.25f);
        // At the widest the height goes with the density squared: down by as much as it overflowed, at least 2 %.
        texelsPerUnit *= std::min(0.98f, 0.99f / (attempt < kByAreaUntil ? std::sqrt(std::max(over, 1.0f)) : std::max(over, 1.0f)));
    }
    return atlas;
}

} // namespace patina
