#pragma once

// Textures, uniforms and draws over a context's bare calls: what every stage of a WebGL2 bake is made of.

#include "context.hpp"
#include "../shared_shaders.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace patina::gl {

constexpr int kListWidth = 2048;   // read.glsl's
constexpr size_t WholeRows(size_t n) { return std::max<size_t>(1, (n + kListWidth - 1) / kListWidth) * kListWidth; }

struct Texture {
    unsigned id = 0, target = TEXTURE_2D;
    int w = 0, h = 0;
};

class Drawing {
protected:
    using Part = Context::Part;

    explicit Drawing(Context& context);
    ~Drawing();   // all it made goes with it, however the bake ends
    Drawing(const Drawing&) = delete;

    // As many channels as there are numbers, and as many bits as what is done with them asks: 32 where they are added or
    // compared as the processor's are, 16 for the colours that are only averaged, 8 for flags, rings and what is read back.
    // (Four where three would do only for what is drawn to: WebGL2 draws to no three of 16 or 32 bits.)
    // Without `data` it is to be drawn all over, or cleared: it may be one from before, with what was in it.
    unsigned newTexture(unsigned target);
    Texture newImage(unsigned internal, int w, int h, const void* data = nullptr);
    Texture newLayers(unsigned internal, int w, int h, int layers);   // each to be drawn or filled all over
    template <class T>
    Texture newList(unsigned internal, std::vector<T> values) {
        values.resize(WholeRows(values.size()));
        return newRows(internal, values);
    }
    template <class T>
    Texture newRows(unsigned internal, const std::vector<T>& values) {   // (WholeRows of them)
        if (values.size() / kListWidth > size_t(g.maxSize))
            throw Failed(std::format("a list of {}", values.size()));
        return newImage(internal, kListWidth, static_cast<int>(values.size() / kListWidth), values.data());
    }
    void drop(Texture& t);
    bool exists(const Texture& t) const { return t.id && m_textures.contains(t.id); }

    // The texts every stage starts with, then its own.
    static std::vector<Part> withCommonTexts(std::vector<Part> own);
    void start(Context::Program& program);

    int uniform(std::string_view name);   // -1: the program reads none such
    // (what it doesn't read isn't set)
    void set(const char* name, float v) { if (const int at = uniform(name); at >= 0) g.Uniform1fv(at, 1, &v); }
    void set(const char* name, int v) { if (const int at = uniform(name); at >= 0) g.Uniform1i(at, v); }
    void set(const char* name, bool v) { set(name, int(v)); }
    void set(const char* name, uint32_t v) { if (const int at = uniform(name); at >= 0) g.Uniform1ui(at, v); }
    void set(const char* name, uint64_t v);
    void set(const char* name, int x, int y);
    void set(const char* name, const Vec3& v);
    void set(const char* name, const Texture& t);

    // What the next drawing goes into.
    void drawInto(const std::vector<Texture>& targets, const Texture* depth = nullptr);
    // Over a rectangle of it, so many rows at a time: no draw so long that a browser gives the context up.
    void drawInRows(int x, int y, int w, int h, int rows);
    void drawOver(const Texture& t, int rows = 1 << 20) { drawInRows(0, 0, t.w, t.h, rows); }
    // All of `map`, and of its depth, to 0; they are drawn into from then on.
    void clear(const Texture& map, const Texture* depth = nullptr);

    static constexpr int kSpareUnit = 15;   // the texture unit nothing is drawn from

    Context& g;

private:
    void release(unsigned id, const Context::Image& image);
    Context::Program* m_program = nullptr;
    int m_nextUnit = 0;
    std::map<unsigned, Context::Image> m_textures;   // (an image to keep for later, or none)
};

} // namespace patina::gl
