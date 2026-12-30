#pragma once

// Textures, uniforms and draws over a context's bare calls: what every stage of a WebGL2 bake is made of.

#include "context.hpp"
#include "../shared_shaders.hpp"

#include <cstdint>
#include <format>
#include <set>
#include <string>
#include <vector>

namespace patina::gl {

constexpr int kListWidth = 2048;   // read.glsl's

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
    unsigned newTexture(unsigned target);
    Texture newImage(unsigned internal, int w, int h, const void* data = nullptr);
    template <class T>
    Texture newList(unsigned internal, std::vector<T> values) {
        const size_t rows = std::max<size_t>(1, (values.size() + kListWidth - 1) / kListWidth);
        if (rows > size_t(g.maxSize))
            throw Failed(std::format("a list of {}", values.size()));
        values.resize(rows * kListWidth);
        return newImage(internal, kListWidth, static_cast<int>(rows), values.data());
    }
    void drop(Texture& t);
    bool exists(const Texture& t) const { return m_textures.contains(t.id); }

    // The texts every stage starts with, then its own.
    static std::vector<Part> withCommonTexts(std::vector<Part> own);
    void start(unsigned program);

    int uniform(const char* name) const { return g.GetUniformLocation(m_program, name); }
    void set(const char* name, float v) { g.Uniform1fv(uniform(name), 1, &v); }
    void set(const char* name, int v) { g.Uniform1i(uniform(name), v); }
    void set(const char* name, bool v) { g.Uniform1i(uniform(name), v); }
    void set(const char* name, uint32_t v) { g.Uniform1ui(uniform(name), v); }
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
    unsigned m_framebuffer = 0, m_attached = 0, m_program = 0;
    int m_nextUnit = 0;
    std::set<unsigned> m_textures;
};

} // namespace patina::gl
