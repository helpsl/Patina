#include "drawing.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <utility>

namespace patina::gl {

namespace {

// The format and the type of what is uploaded to it.
std::array<unsigned, 2> FormatOf(unsigned internal) {
    switch (internal) {
    case RG32F: return {RG, FLOAT};
    case R32F: return {RED, FLOAT};
    case R16F: return {RED, HALF_FLOAT};
    case RGB32F: return {RGB, FLOAT};
    case R8: return {RED, UNSIGNED_BYTE};
    case R8UI: return {RED_INTEGER, UNSIGNED_BYTE};
    case R32UI: return {RED_INTEGER, UNSIGNED_INT};
    case RG32UI: return {RG_INTEGER, UNSIGNED_INT};
    case RGB32UI: return {RGB_INTEGER, UNSIGNED_INT};
    case RGBA32UI: return {RGBA_INTEGER, UNSIGNED_INT};
    case RGBA8: return {RGBA, UNSIGNED_BYTE};
    case RGBA16F: return {RGBA, HALF_FLOAT};
    case DEPTH_COMPONENT32F: return {DEPTH_COMPONENT, FLOAT};
    default: return {RGBA, FLOAT};
    }
}

} // namespace

Drawing::Drawing(Context& context) : g(context) {
    for (const unsigned what : {BLEND, DEPTH_TEST, SCISSOR_TEST, CULL_FACE})
        g.Disable(what);
    g.PixelStorei(UNPACK_ALIGNMENT, 4), g.PixelStorei(PACK_ALIGNMENT, 4);
    g.BindVertexArray(g.vertexArray);
    g.GenFramebuffers(1, &m_framebuffer);
}

Drawing::~Drawing() {
    g.BindFramebuffer(FRAMEBUFFER, 0);
    g.DeleteFramebuffers(1, &m_framebuffer);
    for (const unsigned t : m_textures)
        g.DeleteTextures(1, &t);
    g.Disable(SCISSOR_TEST), g.Disable(DEPTH_TEST), g.Disable(BLEND);
    g.UseProgram(0), g.BindVertexArray(0);
}

unsigned Drawing::newTexture(unsigned target) {
    unsigned t = 0;
    g.GenTextures(1, &t);
    m_textures.insert(t);
    g.ActiveTexture(TEXTURE0 + kSpareUnit);
    g.BindTexture(target, t);
    for (const auto& [what, value] : {std::pair{TEXTURE_MIN_FILTER, NEAREST}, {TEXTURE_MAG_FILTER, NEAREST},
                                      {TEXTURE_WRAP_S, CLAMP_TO_EDGE}, {TEXTURE_WRAP_T, CLAMP_TO_EDGE}})
        g.TexParameteri(target, what, static_cast<int>(value));
    return t;
}

Texture Drawing::newImage(unsigned internal, int w, int h, const void* data) {
    const Texture t{newTexture(TEXTURE_2D), TEXTURE_2D, w, h};
    const auto [format, type] = FormatOf(internal);
    g.TexImage2D(TEXTURE_2D, 0, static_cast<int>(internal), w, h, 0, format, type, data);
    g.BindTexture(TEXTURE_2D, 0);
    return t;
}

void Drawing::drop(Texture& t) {
    if (t.id) {
        g.DeleteTextures(1, &t.id);
        m_textures.erase(t.id);
    }
    t = {};
}

std::vector<Drawing::Part> Drawing::withCommonTexts(std::vector<Part> own) {
    std::vector<Part> all = {{"gl/numbers.glsl"}, {"arithmetic.glsl"}, {"geometry.glsl"}, {"cells.glsl"}, {"gl/read.glsl"}};
    all.insert(all.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
    return all;
}

void Drawing::start(unsigned program) {
    m_program = program;
    g.UseProgram(program);
    m_nextUnit = 0;
}

void Drawing::set(const char* name, uint64_t v) {
    const unsigned w[2] = {static_cast<unsigned>(v), static_cast<unsigned>(v >> 32)};
    g.Uniform2uiv(uniform(name), 1, w);
}

void Drawing::set(const char* name, int x, int y) {
    const int v[2] = {x, y};
    g.Uniform2iv(uniform(name), 1, v);
}

void Drawing::set(const char* name, const Vec3& v) {
    const float xyz[3] = {v.x, v.y, v.z};
    g.Uniform3fv(uniform(name), 1, xyz);
}

void Drawing::set(const char* name, const Texture& t) {
    const int unit = m_nextUnit++;
    g.ActiveTexture(TEXTURE0 + unit);
    g.BindTexture(t.target, t.id);
    g.Uniform1i(uniform(name), unit);
}

void Drawing::drawInto(const std::vector<Texture>& targets, const Texture* depth) {
    g.BindFramebuffer(FRAMEBUFFER, m_framebuffer);
    std::vector<unsigned> buffers;
    for (unsigned k = 0; k < std::max<size_t>(targets.size(), m_attached); ++k) {
        const bool used = k < targets.size();
        if (used || k < m_attached)
            g.FramebufferTexture2D(FRAMEBUFFER, COLOR_ATTACHMENT0 + k, TEXTURE_2D, used ? targets[k].id : 0, 0);
        if (used)
            buffers.push_back(COLOR_ATTACHMENT0 + k);
    }
    m_attached = static_cast<unsigned>(targets.size());
    g.FramebufferTexture2D(FRAMEBUFFER, DEPTH_ATTACHMENT, TEXTURE_2D, depth ? depth->id : 0, 0);
    g.DrawBuffers(static_cast<int>(buffers.size()), buffers.data());
    if (g.CheckFramebufferStatus(FRAMEBUFFER) != FRAMEBUFFER_COMPLETE)
        throw Failed("no such images to draw to");
    g.Viewport(0, 0, targets[0].w, targets[0].h);
}

void Drawing::drawInRows(int x, int y, int w, int h, int rows) {
    g.Enable(SCISSOR_TEST);
    for (int from = y; from < y + h; from += rows) {
        g.Scissor(x, from, w, std::min(rows, y + h - from));
        g.DrawArrays(TRIANGLES, 0, 3);
        if (h > rows)
            g.Flush();
    }
    g.Disable(SCISSOR_TEST);
}

void Drawing::clear(const Texture& map, const Texture* depth) {
    const float none[4] = {0, 0, 0, 0};
    drawInto({map}, depth);
    g.ClearBufferfv(COLOR, 0, none);
    if (depth) {
        g.DepthMask(1);
        g.ClearBufferfv(DEPTH, 0, none);
    }
}

} // namespace patina::gl
