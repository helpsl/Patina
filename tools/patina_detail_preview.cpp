// patina_detail_preview: what a runtime detail layer would add to a part's
// baked wear, as flat albedo crops (a prototype's yardstick: it changes nothing).
//
//   patina_detail_preview SOURCE UVSCALE "SMART" "BASE_SMART" MATERIAL_DIR
//                         r00..r22 scale tx ty tz  fx fy fz  OUT  [--crop u v size] [--zoom k] [--truth k]
//
// SOURCE: a source mesh (MESHSRC1). SMART: the part's smart block as the
// scene has it. BASE_SMART: the same look with its chip layers left out and
// three debug lets -- the chip field before its fine noise (encoded
// (cut - 0.1) / 1.2), the primer's and the metal's other chips (specks, hand
// rims) -- e.g. a variant material in MATERIAL_DIR. Writes OUT_{current,
// truth,detail}.ppm: a crop of the part's atlas (size texels from u, v) at
// k pixels a texel:
//   current  the bake as the game shows it, magnified (bilinear)
//   truth    the same look baked --truth times finer (the texture it would take)
//   detail   the base bake magnified, its chips cut at each pixel from the
//            baked field plus the fine noise (the runtime detail layer)

#include <patina/patina.h>
#include <patina/bake.hpp>
#include "../src/detail.hpp"
#include "../src/shared_shaders.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

struct Source {
    std::vector<float> positions, normals, uvs;
    std::vector<uint32_t> indices, faces;
};

bool ReadSource(const std::string& path, float uvScale, Source& s) {
    std::ifstream in(path, std::ios::binary);
    char magic[8];
    uint32_t header[4];
    float lo[3], hi[3];
    if (!in.read(magic, 8) || std::memcmp(magic, "MESHSRC1", 8) != 0 || !in.read(reinterpret_cast<char*>(header), sizeof header) ||
        !in.read(reinterpret_cast<char*>(lo), sizeof lo) || !in.read(reinterpret_cast<char*>(hi), sizeof hi))
        return false;
    const size_t n = header[0];
    std::vector<float> tangents((header[3] & 2) ? 4 * n : 0);
    s.positions.resize(3 * n);
    s.normals.resize((header[3] & 1) ? 3 * n : 0);
    s.uvs.resize((header[3] & 4) ? 2 * n : 0);
    s.indices.resize(header[1]);
    std::vector<uint32_t> ranges(2 * size_t(header[2]));
    auto get = [&](auto& v) { return v.empty() || bool(in.read(reinterpret_cast<char*>(v.data()), std::streamsize(v.size() * sizeof v[0]))); };
    if (!get(s.positions) || !get(s.normals) || !get(tangents) || !get(s.uvs) || !get(s.indices) || !get(ranges) || s.uvs.empty())
        return false;
    for (float& u : s.uvs)
        u /= uvScale;
    std::vector<uint32_t> faceOf(n, UINT32_MAX);
    for (size_t f = 0; f < ranges.size() / 2; ++f)
        for (uint32_t v = ranges[2 * f]; v < ranges[2 * f] + ranges[2 * f + 1] && v < n; ++v)
            faceOf[v] = static_cast<uint32_t>(f);
    uint32_t current = UINT32_MAX - 1;
    for (uint32_t i = 0; i + 2 < s.indices.size(); i += 3) {
        const uint32_t f = faceOf[s.indices[i]];
        if (f != current || s.faces.empty()) {
            s.faces.push_back(i);
            s.faces.push_back(0);
            current = f;
        }
        s.faces.back() += 3;
    }
    return true;
}

struct Baked {
    PatinaBaked* b = nullptr;
    PatinaImage albedo{}, masks{}, pbr{};
    const float* uvs = nullptr;
    const uint32_t* indices = nullptr;
    const uint32_t* copiedFrom = nullptr;
    uint32_t copies = 0, indexCount = 0;
};

Baked Bake(const Source& s, const PatinaPose& pose, const double* focus, const std::string& smart, const char* dir) {
    PatinaPartDesc d{};
    d.name = "MFD_Left";
    d.mesh.positions = s.positions.data();
    d.mesh.normals = s.normals.empty() ? nullptr : s.normals.data();
    d.mesh.uvs = s.uvs.data();
    d.mesh.vertexCount = uint32_t(s.positions.size() / 3);
    d.mesh.indices = s.indices.data();
    d.mesh.indexCount = uint32_t(s.indices.size());
    d.mesh.faces = s.faces.data();
    d.mesh.faceCount = uint32_t(s.faces.size() / 2);
    d.pose = pose;
    d.smart = smart.c_str();
    d.materialDir = dir;
    d.focus = focus;
    char error[512] = "";
    Baked out;
    out.b = patina_bake_part(&d, error, sizeof error);
    if (!out.b) {
        std::fprintf(stderr, "bake failed: %s\n", error);
        std::exit(1);
    }
    out.albedo = patina_baked_image(out.b, PATINA_ALBEDO);
    out.masks = patina_baked_image(out.b, PATINA_MASKS);
    out.pbr = patina_baked_image(out.b, PATINA_PBR);
    out.uvs = patina_baked_uvs(out.b);
    out.indices = patina_baked_indices(out.b, &out.indexCount);
    out.copiedFrom = patina_baked_copied_from(out.b, &out.copies);
    std::fprintf(stderr, "baked %s: %u x %u, %.3f mm/texel\n", smart.c_str(), out.albedo.width, out.albedo.height,
                 patina_baked_mm_per_texel(out.b));
    return out;
}

double ToLinear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

// Bilinear, at atlas uv (0..1), as linear values (sRGB decoded if asked).
std::array<double, 3> Sample(const PatinaImage& im, double u, double v, bool srgb) {
    const double x = u * im.width - 0.5, y = v * im.height - 0.5;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const double fx = x - x0, fy = y - y0;
    std::array<double, 3> out{};
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const int xi = std::clamp(x0 + i, 0, int(im.width) - 1), yi = std::clamp(y0 + j, 0, int(im.height) - 1);
            const double w = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
            const uint8_t* p = im.rgba + (size_t(yi) * im.width + xi) * 4;
            for (int k = 0; k < 3; ++k)
                out[k] += w * (srgb ? ToLinear(p[k] / 255.0) : p[k] / 255.0);
        }
    return out;
}

std::array<double, 4> Sample4(const PatinaImage& im, double u, double v) {
    const double x = u * im.width - 0.5, y = v * im.height - 0.5;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const double fx = x - x0, fy = y - y0;
    std::array<double, 4> out{};
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const int xi = std::clamp(x0 + i, 0, int(im.width) - 1), yi = std::clamp(y0 + j, 0, int(im.height) - 1);
            const double w = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
            const uint8_t* p = im.rgba + (size_t(yi) * im.width + xi) * 4;
            for (int k = 0; k < 4; ++k)
                out[k] += w * p[k] / 255.0;
        }
    return out;
}

// A tiling greyscale image, bilinear, wrapping.
double Tiled(const patina::Image& im, double u, double v) {
    const double x = (u - std::floor(u)) * im.width - 0.5, y = (v - std::floor(v)) * im.height - 0.5;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const double fx = x - x0, fy = y - y0;
    double out = 0;
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const int xi = ((x0 + i) % int(im.width) + int(im.width)) % int(im.width);
            const int yi = ((y0 + j) % int(im.height) + int(im.height)) % int(im.height);
            out += (i ? fx : 1 - fx) * (j ? fy : 1 - fy) * im.rgba[(size_t(yi) * im.width + xi) * 4] / 255.0;
        }
    return out;
}

void WritePpm(const std::string& path, const std::vector<std::array<double, 3>>& px, int w, int h) {
    std::ofstream o(path, std::ios::binary);
    o << "P6\n" << w << " " << h << "\n255\n";
    for (const auto& c : px)
        for (int k = 0; k < 3; ++k)
            o.put(static_cast<char>(std::lround(std::clamp(patina::detail::shared::ToSrgb(float(c[k])), 0.0f, 1.0f) * 255)));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 23) {
        std::fprintf(stderr, "usage: see the header\n");
        return 2;
    }
    const std::string source = argv[1];
    const float uvScale = std::strtof(argv[2], nullptr);
    const std::string smart = argv[3], base = argv[4];
    const char* dir = argv[5];
    PatinaPose pose{};
    for (int i = 0; i < 9; ++i)
        pose.rotation[i] = std::strtod(argv[6 + i], nullptr);
    pose.scale = std::strtod(argv[15], nullptr);
    for (int i = 0; i < 3; ++i)
        pose.translation[i] = std::strtod(argv[16 + i], nullptr);
    double focus[3];
    for (int i = 0; i < 3; ++i)
        focus[i] = std::strtod(argv[19 + i], nullptr);
    const std::string out = argv[22];
    double cu = -1, cv = -1, size = 64;
    int zoom = 8;
    double truthK = 4;
    for (int i = 23; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--crop") && i + 3 < argc)
            cu = std::atof(argv[i + 1]), cv = std::atof(argv[i + 2]), size = std::atof(argv[i + 3]), i += 3;
        else if (!std::strcmp(argv[i], "--zoom") && i + 1 < argc)
            zoom = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--truth") && i + 1 < argc)
            truthK = std::atof(argv[++i]);
    }

    Source s;
    if (!ReadSource(source, uvScale, s)) {
        std::fprintf(stderr, "can't read %s\n", source.c_str());
        return 1;
    }
    // The truth: the same block at a finer texel.
    std::string truthSmart = smart;
    {
        const size_t at = truthSmart.find("\"texel\":");
        const size_t end = truthSmart.find_first_of(",}", at);
        const double texel = std::atof(truthSmart.c_str() + at + 8);
        char t[64];
        std::snprintf(t, sizeof t, "\"texel\": %.9g", texel / truthK);
        truthSmart = truthSmart.substr(0, at) + t + truthSmart.substr(end);
    }
    const Baked current = Bake(s, pose, focus, smart, dir);
    const Baked truth = Bake(s, pose, focus, truthSmart, dir);
    const Baked bases = Bake(s, pose, focus, base, dir);
    // As the renderer will: the bake with its detail layer, the noise tiled
    // triplanar in the part's own frame (metres), the layers cut at 0.5.
    std::string detailSmart = smart;
    detailSmart.insert(1, "\"detail\": true, ");
    const Baked detailed = Bake(s, pose, focus, detailSmart, dir);
    PatinaDetailLook look{};
    if (!patina_detail_look(detailSmart.c_str(), dir, &look)) {
        std::fprintf(stderr, "no detail look\n");
        return 1;
    }
    patina::DetailLook dl;
    for (uint32_t g = 0; g < look.noiseCount; ++g)
        dl.noise.push_back({look.noise[g][0], look.noise[g][1], look.noise[g][2]});
    const double tile = 0.1;
    const patina::Image noiseTex = patina::DetailNoise(dl, 1024, tile);
    if (current.indexCount != truth.indexCount || current.indexCount != bases.indexCount) {
        std::fprintf(stderr, "index counts differ\n");
        return 1;
    }
    const uint32_t W = current.albedo.width, H = current.albedo.height;
    if (cu < 0)
        cu = W / 2.0 - size / 2, cv = H / 2.0 - size / 2;
    const int pw = int(size * zoom), ph = pw;
    const uint32_t own = uint32_t(s.positions.size() / 3);
    auto position = [&](uint32_t v) {
        const uint32_t from = v < own ? v : current.copiedFrom[v - own];
        const float* p = &s.positions[3 * from];
        patina::Vec3 q;
        const double* r = pose.rotation;
        q.x = pose.scale * (r[0] * p[0] + r[1] * p[1] + r[2] * p[2]) + pose.translation[0];
        q.y = pose.scale * (r[3] * p[0] + r[4] * p[1] + r[5] * p[2]) + pose.translation[1];
        q.z = pose.scale * (r[6] * p[0] + r[7] * p[1] + r[8] * p[2]) + pose.translation[2];
        return q;
    };

    std::vector<std::array<double, 3>> imCurrent(size_t(pw) * ph), imTruth(imCurrent.size()), imDetail(imCurrent.size()),
        imShader(imCurrent.size());
    std::vector<char> hit(imCurrent.size(), 0);
    const double primer[3] = {0.115, 0.098, 0.080}, metal[3] = {0.86, 0.86, 0.85};
    const uint64_t seed = 0x5eed;
    for (uint32_t t = 0; t + 2 < current.indexCount; t += 3) {
        double px[3], py[3];
        for (int k = 0; k < 3; ++k) {
            const uint32_t v = current.indices[t + k];
            px[k] = (current.uvs[2 * v] * W - cu) * zoom;
            py[k] = (current.uvs[2 * v + 1] * H - cv) * zoom;
        }
        const int x0 = std::max(0, int(std::floor(std::min({px[0], px[1], px[2]})))),
                  x1 = std::min(pw - 1, int(std::ceil(std::max({px[0], px[1], px[2]}))));
        const int y0 = std::max(0, int(std::floor(std::min({py[0], py[1], py[2]})))),
                  y1 = std::min(ph - 1, int(std::ceil(std::max({py[0], py[1], py[2]}))));
        const double area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
        // the triangle in the part's own frame (metres) and its normal there
        double lp[3][3];
        for (int k = 0; k < 3; ++k) {
            const uint32_t v = current.indices[t + k];
            const uint32_t from = v < own ? v : current.copiedFrom[v - own];
            for (int i = 0; i < 3; ++i)
                lp[k][i] = s.positions[3 * from + i] * pose.scale;
        }
        const double e1[3] = {lp[1][0] - lp[0][0], lp[1][1] - lp[0][1], lp[1][2] - lp[0][2]};
        const double e2[3] = {lp[2][0] - lp[0][0], lp[2][1] - lp[0][1], lp[2][2] - lp[0][2]};
        double tn[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        double tw[3], twSum = 0;
        for (int i = 0; i < 3; ++i) {
            const double a = std::abs(tn[i]);
            tw[i] = a * a * a * a;
            twSum += tw[i];
        }
        for (int i = 0; i < 3; ++i)
            tw[i] = twSum > 0 ? tw[i] / twSum : 1.0 / 3;
        if (x0 > x1 || y0 > y1 || std::abs(area) < 1e-12)
            continue;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double qx = x + 0.5, qy = y + 0.5;
                const double b1 = ((qx - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (qy - py[0])) / area;
                const double b2 = ((px[1] - px[0]) * (qy - py[0]) - (qx - px[0]) * (py[1] - py[0])) / area;
                const double b0 = 1 - b1 - b2;
                if (b0 < -1e-9 || b1 < -1e-9 || b2 < -1e-9)
                    continue;
                const size_t i = size_t(y) * pw + x;
                hit[i] = 1;
                const double b[3] = {b0, b1, b2};
                double u = 0, v = 0, tu = 0, tv = 0;
                patina::Vec3 p{0, 0, 0};
                for (int k = 0; k < 3; ++k) {
                    const uint32_t a = current.indices[t + k], c = truth.indices[t + k];
                    u += b[k] * current.uvs[2 * a], v += b[k] * current.uvs[2 * a + 1];
                    tu += b[k] * truth.uvs[2 * c], tv += b[k] * truth.uvs[2 * c + 1];
                    const patina::Vec3 q = position(a);
                    p = p + q * float(b[k]);
                }
                imCurrent[i] = Sample(current.albedo, u, v, true);
                imTruth[i] = Sample(truth.albedo, tu, tv, true);
                // the runtime layer: the baked field plus the fine noise, cut at each pixel
                const std::array<double, 3> base = Sample(bases.albedo, u, v, true);
                const std::array<double, 3> f = Sample(bases.masks, u, v, false);
                const patina::detail::shared::vec3 at = p;
                const double fine = patina::detail::shared::Fbm(at, 380, 3, seed ^ 3, 0), grain = patina::detail::shared::Fbm(at, 1400, 2, seed ^ 4, 0);
                const double cut = 0.1 + 1.2 * f[0] + (fine - 0.5) * 0.9 + (grain - 0.5) * 0.15;
                const double wp = std::max<double>(patina::detail::Smooth(0.62f, 0.66f, float(cut)), f[1]);
                const double wm = std::max<double>(patina::detail::Smooth(0.80f, 0.84f, float(cut)), f[2]);
                for (int k = 0; k < 3; ++k) {
                    const double c = base[k] + (primer[k] - base[k]) * wp;
                    imDetail[i][k] = c + (metal[k] * (0.92 + 0.12 * (grain - 0.5)) - c) * wm;
                }
                {
                    double q[3] = {0, 0, 0};
                    for (int k = 0; k < 3; ++k)
                        for (int j = 0; j < 3; ++j)
                            q[j] += b[k] * lp[k][j];
                    const double n = tw[0] * Tiled(noiseTex, q[1] / tile, q[2] / tile) + tw[1] * Tiled(noiseTex, q[0] / tile, q[2] / tile) +
                                     tw[2] * Tiled(noiseTex, q[0] / tile, q[1] / tile);
                    const std::array<double, 3> a = Sample(detailed.albedo, u, v, true);
                    const std::array<double, 4> f = Sample4(detailed.pbr, u, v);
                    double col[3] = {a[0], a[1], a[2]};
                    const double field[2] = {f[0], f[3]};
                    for (uint32_t l = 0; l < look.layerCount; ++l) {
                        const double sv = 2 * (field[l] - 0.5) + 2 * (n - 0.5);
                        const double w = patina::detail::Smooth(-0.04f, 0.04f, float(sv));
                        for (int k = 0; k < 3; ++k)
                            col[k] += (look.albedo[l][k] - col[k]) * w;
                    }
                    imShader[i] = {col[0], col[1], col[2]};
                }
            }
    }
    for (size_t i = 0; i < hit.size(); ++i)
        if (!hit[i])
            imCurrent[i] = imTruth[i] = imDetail[i] = imShader[i] = {0.02, 0.0, 0.03};
    WritePpm(out + "_current.ppm", imCurrent, pw, ph);
    WritePpm(out + "_truth.ppm", imTruth, pw, ph);
    WritePpm(out + "_detail.ppm", imDetail, pw, ph);
    WritePpm(out + "_shader.ppm", imShader, pw, ph);
    std::fprintf(stderr, "crop %.0f %.0f %.0f texels of %u x %u, %d px a texel\n", cu, cv, size, W, H, zoom);
    patina_baked_free(current.b);
    patina_baked_free(truth.b);
    patina_baked_free(bases.b);
    patina_baked_free(detailed.b);
    patina_shutdown();
    return 0;
}
