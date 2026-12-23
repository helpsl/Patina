// patina_atlas_stats: how well the atlas layout uses its texture.
//
//   patina_atlas_stats LIST [--charts] [--worst N] [--hash]
//
// --worst N: the N charts with the most empty texels in their boxes, over all parts.
// --hash: a line per part with a hash of its laid-out UVs and chart places (to show a
// change to the packer lays every part out the same).
//
// LIST: a first line "FOCUS x y z on" (scene metres; on 0: none), then a line
// per part: "<name> <mesh.source> <texel> <uvScale> <focus 0|1> <texture>
// <r00 .. r22> <scale> <tx ty tz>": a source mesh (MESHSRC1, as the host's
// plugin host keeps it in data/meshes), the texel asked for (metres), its UVs'
// scale (the ProceduralGeometry's uvScale: the UVs are divided by it, as the
// plugin does), whether its charts follow the focus, its baked texture's name
// (echoed, to compare sizes) and its pose in the scene. Each part is laid out
// as the bake lays it out and its atlas split into what the triangles cover,
// the empty corners of the charts' boxes, the gutters and what the packing
// leaves over, part by part and in total. A measuring tool: it bakes nothing.

#include <patina/atlas.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool ReadSource(const std::string& path, float uvScale, patina::Mesh& mesh) {
    std::ifstream in(path, std::ios::binary);
    char magic[8];
    uint32_t header[4];
    float lo[3], hi[3];
    if (!in.read(magic, 8) || std::memcmp(magic, "MESHSRC1", 8) != 0 || !in.read(reinterpret_cast<char*>(header), sizeof header) ||
        !in.read(reinterpret_cast<char*>(lo), sizeof lo) || !in.read(reinterpret_cast<char*>(hi), sizeof hi))
        return false;
    const size_t n = header[0];
    std::vector<float> positions(3 * n), normals((header[3] & 1) ? 3 * n : 0), tangents((header[3] & 2) ? 4 * n : 0),
        uvs((header[3] & 4) ? 2 * n : 0);
    std::vector<uint32_t> indices(header[1]), faces(2 * size_t(header[2]));
    auto get = [&](auto& v) { return v.empty() || bool(in.read(reinterpret_cast<char*>(v.data()), std::streamsize(v.size() * sizeof v[0]))); };
    if (!get(positions) || !get(normals) || !get(tangents) || !get(uvs) || !get(indices) || !get(faces) || uvs.empty())
        return false;
    mesh = {};
    mesh.vertices.resize(n);
    for (size_t i = 0; i < n; ++i) {
        std::memcpy(mesh.vertices[i].position, &positions[3 * i], 12);
        if (!normals.empty())
            std::memcpy(mesh.vertices[i].normal, &normals[3 * i], 12);
        mesh.vertices[i].uv[0] = uvs[2 * i] / uvScale;
        mesh.vertices[i].uv[1] = uvs[2 * i + 1] / uvScale;
    }
    mesh.indices = std::move(indices);
    // The host's face ranges are vertex ranges: each run of triangles on one face's
    // vertices a face, as the host's plugin's IndexFaces makes them
    if (faces.empty()) {
        mesh.faces.push_back({0, static_cast<uint32_t>(mesh.indices.size())});
        return true;
    }
    std::vector<uint32_t> faceOf(n, UINT32_MAX);
    for (size_t f = 0; f < faces.size() / 2; ++f)
        for (uint32_t v = faces[2 * f]; v < faces[2 * f] + faces[2 * f + 1] && v < n; ++v)
            faceOf[v] = static_cast<uint32_t>(f);
    uint32_t current = UINT32_MAX - 1;
    for (uint32_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t f = faceOf[mesh.indices[i]];
        if (f != current || mesh.faces.empty()) {
            mesh.faces.push_back({i, 0});
            current = f;
        }
        mesh.faces.back().indexCount += 3;
    }
    return true;
}

struct Stats {
    double atlas = 0, covered = 0, boxes = 0, gutters = 0;
    size_t charts = 0, tiny = 0, turned = 0;
    void add(const Stats& o) {
        atlas += o.atlas, covered += o.covered, boxes += o.boxes, gutters += o.gutters;
        charts += o.charts, tiny += o.tiny, turned += o.turned;
    }
};

void Print(const char* name, const Stats& s, double mm, uint32_t w, uint32_t h) {
    const double a = s.atlas > 0 ? 100.0 / s.atlas : 0;
    std::printf("%-34s %5ux%-5u %5.2f mm  covered %3.0f%%  box corners %3.0f%%  gutters %3.0f%%  packing %3.0f%%  charts %zu (%zu under 8x8, %zu turned)\n",
                name, w, h, mm, s.covered * a, (s.boxes - s.covered) * a, s.gutters * a, (s.atlas - s.boxes - s.gutters) * a,
                s.charts, s.tiny, s.turned);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: patina_atlas_stats LIST [--charts]\n");
        return 2;
    }
    bool logCharts = false, hash = false;
    size_t worstN = 0;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--charts") == 0)
            logCharts = true;
        else if (std::strcmp(argv[i], "--hash") == 0)
            hash = true;
        else if (std::strcmp(argv[i], "--worst") == 0 && i + 1 < argc)
            worstN = std::strtoul(argv[++i], nullptr, 10);
    }
    struct Waste {
        double empty;
        std::string part;
        int face, w, h;
        double fill;
        size_t tris;
    };
    std::vector<Waste> worst;
    std::ifstream list(argv[1]);
    std::string line;
    Stats total;
    patina::Vec3 focus;
    bool hasFocus = false;
    while (std::getline(list, line)) {
        std::istringstream ls(line);
        std::string name, path, texture;
        if (line.rfind("FOCUS ", 0) == 0) {
            int on = 0;
            ls >> name >> focus.x >> focus.y >> focus.z >> on;
            hasFocus = on != 0;
            continue;
        }
        double texel = 0, uvScale = 1;
        int follows = 0;
        patina::Pose pose;
        if (!(ls >> name >> path >> texel >> uvScale >> follows >> texture))
            continue;
        for (auto& row : pose.r)
            for (double& v : row)
                ls >> v;
        ls >> pose.scale >> pose.t.x >> pose.t.y >> pose.t.z;
        patina::Mesh mesh;
        if (!ReadSource(path, static_cast<float>(uvScale), mesh)) {
            std::printf("%-34s unreadable: %s\n", name.c_str(), path.c_str());
            continue;
        }
        const patina::Atlas atlas =
            patina::LayOut(mesh, pose, pose.scale / texel, {.focus = follows && hasFocus ? &focus : nullptr, .logCharts = logCharts});
        if (hash) {
            uint64_t h = 1469598103934665603ull;
            auto mix = [&](const void* p, size_t n) {
                for (size_t i = 0; i < n; ++i)
                    h = (h ^ static_cast<const unsigned char*>(p)[i]) * 1099511628211ull;
            };
            mix(&atlas.width, sizeof atlas.width), mix(&atlas.height, sizeof atlas.height);
            for (const patina::Vertex& v : mesh.vertices)
                mix(v.uv, sizeof v.uv);
            for (const patina::Atlas::Chart& c : atlas.charts)
                mix(&c.x0, sizeof c.x0), mix(&c.y0, sizeof c.y0), mix(&c.x1, sizeof c.x1), mix(&c.y1, sizeof c.y1);
            std::printf("hash %s %016llx\n", name.c_str(), static_cast<unsigned long long>(h));
            continue;
        }
        Stats s;
        s.atlas = double(atlas.width) * atlas.height;
        for (const patina::Atlas::Chart& c : atlas.charts) {
            const double w = c.x1 - c.x0, h = c.y1 - c.y0;
            const double iw = w - 2 * patina::kPadding, ih = h - 2 * patina::kPadding;
            const double off = std::remainder(c.angle, 1.5707963267948966);
            if (std::fabs(off) > 0.01)
                ++s.turned;
            s.boxes += iw * ih;
            s.gutters += w * h - iw * ih;
            ++s.charts;
            if (iw * ih < 64)
                ++s.tiny;
            double covered = 0;
            for (uint32_t t : c.triangles) {
                const float* a = mesh.vertices[mesh.indices[t]].uv;
                const float* b = mesh.vertices[mesh.indices[t + 1]].uv;
                const float* d = mesh.vertices[mesh.indices[t + 2]].uv;
                covered += std::fabs((b[0] - a[0]) * (d[1] - a[1]) - (b[1] - a[1]) * (d[0] - a[0])) / 2 * s.atlas;
            }
            s.covered += covered;
            if (worstN) {
                int face = 0;
                for (size_t f = 0; f < mesh.faces.size(); ++f)
                    if (!c.triangles.empty() && c.triangles[0] >= mesh.faces[f].firstIndex &&
                        c.triangles[0] < mesh.faces[f].firstIndex + mesh.faces[f].indexCount)
                        face = static_cast<int>(f);
                worst.push_back({iw * ih - covered, name, face, int(iw), int(ih), covered / (iw * ih), c.triangles.size()});
            }
        }
        Print(name.c_str(), s, 1000.0 / atlas.texelsPerUnit * pose.scale, atlas.width, atlas.height);
        std::printf("  texture %s\n", texture.c_str());
        total.add(s);
    }
    std::printf("\n");
    Print("TOTAL", total, 0, 0, 0);
    std::printf("total texels %.1f M\n", total.atlas / 1e6);
    if (worstN) {
        std::sort(worst.begin(), worst.end(), [](const Waste& a, const Waste& b) { return a.empty > b.empty; });
        std::printf("\nthe charts with the most empty texels:\n");
        for (size_t i = 0; i < worst.size() && i < worstN; ++i)
            std::printf("  %-30s face %4d  %5dx%-5d  fill %3.0f%%  empty %6.0f k  %zu tris\n", worst[i].part.c_str(), worst[i].face,
                        worst[i].w, worst[i].h, 100 * worst[i].fill, worst[i].empty / 1e3, worst[i].tris);
    }
    return 0;
}
