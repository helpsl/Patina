// Bakes a smart material for one part, outside any scene: an OBJ in (as
// a modeller writes it: a group per face of the solid, UVs as distance
// over the face), the textures out as PAM, and the mesh again with the atlas's
// UVs.
//
// Usage: patina_bake <in.obj> <out-prefix> [--material <name | file.json>] [--scale <metres per unit>]
//                    [--texel <metres>] [--seed n] [--masks] [--up | --rain | --sun x y z]
//                    [--<param> x | r g b]...
// A material's parameters are set by name: --paint 0.5 0.5 0.5 --edge 2.
// --up, --rain and --sun point the weather (toward where each comes from;
// default +Y); the part is all its exposure rays can hit.
// Writes <out-prefix>_albedo.pam, _pbr.pam, _masks.pam (_normal.pam, if the
// material sets a height) and <out-prefix>.obj.

#include <patina/bake.hpp>
#include <patina/pam.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace {

bool ReadObj(const std::string& path, patina::Mesh& mesh) {
    std::ifstream in(path);
    if (!in)
        return false;
    std::vector<std::array<float, 3>> v, vn;
    std::vector<std::array<float, 2>> vt;
    std::map<std::tuple<int, int, int>, uint32_t> corners; // (v, vt, vn) -> vertex
    std::string line;
    auto closeFace = [&] {
        if (!mesh.faces.empty())
            mesh.faces.back().indexCount = static_cast<uint32_t>(mesh.indices.size()) - mesh.faces.back().firstIndex;
    };
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string tag;
        s >> tag;
        if (tag == "v" || tag == "vn") {
            std::array<float, 3> a{};
            s >> a[0] >> a[1] >> a[2];
            (tag == "v" ? v : vn).push_back(a);
        } else if (tag == "vt") {
            std::array<float, 2> a{};
            s >> a[0] >> a[1];
            vt.push_back(a);
        } else if (tag == "g" || tag == "o") {
            closeFace();
            mesh.faces.push_back({static_cast<uint32_t>(mesh.indices.size()), 0});
        } else if (tag == "f") {
            if (mesh.faces.empty())
                mesh.faces.push_back({0, 0});
            std::vector<uint32_t> polygon;
            std::string corner;
            while (s >> corner) {
                int iv = 0, it = 0, in_ = 0;
                std::sscanf(corner.c_str(), "%d/%d/%d", &iv, &it, &in_);
                const auto [entry, added] = corners.try_emplace({iv, it, in_}, static_cast<uint32_t>(mesh.vertices.size()));
                if (added) {
                    patina::Vertex x;
                    std::memcpy(x.position, v.at(iv - 1).data(), sizeof x.position);
                    if (in_ > 0)
                        std::memcpy(x.normal, vn.at(in_ - 1).data(), sizeof x.normal);
                    if (it > 0)
                        std::memcpy(x.uv, vt.at(it - 1).data(), sizeof x.uv);
                    mesh.vertices.push_back(x);
                }
                polygon.push_back(entry->second);
            }
            for (size_t k = 1; k + 1 < polygon.size(); ++k)
                mesh.indices.insert(mesh.indices.end(), {polygon[0], polygon[k], polygon[k + 1]});
        }
    }
    closeFace();
    return !mesh.indices.empty();
}

void WriteObj(const std::string& path, const patina::Mesh& mesh) {
    std::ofstream out(path);
    for (const patina::Vertex& x : mesh.vertices)
        out << "v " << x.position[0] << ' ' << x.position[1] << ' ' << x.position[2] << "\nvn " << x.normal[0] << ' '
            << x.normal[1] << ' ' << x.normal[2] << "\nvt " << x.uv[0] << ' ' << 1 - x.uv[1] << '\n';
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        out << 'f';
        for (int k = 0; k < 3; ++k) {
            const uint32_t n = mesh.indices[i + k] + 1;
            out << ' ' << n << '/' << n << '/' << n;
        }
        out << '\n';
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: patina_bake <in.obj> <out-prefix> [--material <name | file.json>]\n"
                             "                   [--scale <metres per unit>] [--texel <metres>] [--seed n] [--masks]\n"
                             "                   [--up | --rain | --sun x y z] [--<param> x | r g b]...\n");
        for (const std::string& name : patina::Material::Builtins()) {
            std::fprintf(stderr, "%s:", name.c_str());
            for (const patina::Material::Param& p : patina::Material::Builtin(name)->params())
                std::fprintf(stderr, " --%s%s", p.name.c_str(), p.value.size() == 3 ? " r g b" : " x");
            std::fprintf(stderr, "\n");
        }
        return 1;
    }
    patina::Pose pose;
    patina::Look look;
    patina::BakeOptions options;
    double texel = 0.00125;
    patina::Material loaded;
    try {
        for (int i = 3; i < argc; ++i) {
            const std::string a = argv[i];
            auto next = [&] { return i + 1 < argc ? std::atof(argv[++i]) : 0.0; };
            if (a == "--material") {
                const std::string m = i + 1 < argc ? argv[++i] : "";
                look.material = patina::Material::Builtin(m);
                if (!look.material) {
                    loaded = patina::Material::Load(m);
                    look.material = &loaded;
                }
            } else if (a == "--scale") pose.scale = next();
            else if (a == "--texel") texel = next();
            else if (a == "--seed") look.seed = static_cast<uint32_t>(next());
            else if (a == "--masks") options.masksAsAlbedo = true;
            else if (a == "--up" || a == "--rain" || a == "--sun") {
                patina::Vec3& d = a == "--up" ? options.weathering.up : a == "--rain" ? options.weathering.rain : options.weathering.sun;
                d.x = next();
                d.y = next();
                d.z = next();
            }
            else if (a.starts_with("--")) {
                // a parameter: as many numbers as follow
                std::vector<double>& v = look.params[a.substr(2)];
                char* end = nullptr;
                while (i + 1 < argc && (std::strtod(argv[i + 1], &end), end != argv[i + 1] && *end == 0))
                    v.push_back(std::atof(argv[++i]));
            } else { std::fprintf(stderr, "Unknown option %s\n", a.c_str()); return 1; }
        }
    } catch (const std::runtime_error& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }

    patina::Mesh mesh;
    if (!ReadObj(argv[1], mesh)) {
        std::fprintf(stderr, "%s: no triangles read\n", argv[1]);
        return 1;
    }
    const patina::Atlas atlas = patina::LayOut(mesh, pose, pose.scale / texel);
    // The part alone: it encloses itself, nothing else is round it.
    patina::PointCloud scene(0.03);
    scene.add(mesh, pose, 0.004, 0x9000);
    scene.build();
    patina::Occluders occluders;
    occluders.add(mesh, pose);
    occluders.build();
    options.occluders = &occluders;
    patina::Textures tex;
    try {
        tex = patina::Bake(mesh, atlas, pose, look, scene, {}, options);
    } catch (const std::runtime_error& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }

    const std::string prefix = argv[2];
    bool ok = patina::WritePam(tex.albedo, prefix + "_albedo.pam") && patina::WritePam(tex.pbr, prefix + "_pbr.pam") &&
              patina::WritePam(tex.masks, prefix + "_masks.pam") &&
              (tex.normal.rgba.empty() || patina::WritePam(tex.normal, prefix + "_normal.pam"));
    WriteObj(prefix + ".obj", mesh);
    std::printf("%s: %zu faces, %zu charts, %u x %u texels\n", argv[1], mesh.faces.size(), atlas.charts.size(),
                atlas.width, atlas.height);
    return ok ? 0 : 1;
}
