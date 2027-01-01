#pragma once

// A WebGL2 context of the host's (GLSL ES 3.00), and the little of it a bake uses: programs put together of the shared
// texts, textures, drawing over all of an image. Nothing links to GL: the host says where its functions are.

#include "../threads.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace patina::gl {

// The shaders' texts, by the name of their file (CMakeLists.txt): src/gpu/shaders's by it alone, src/gl's as gl/...
struct Text {
    const char *name, *text;
};
extern const Text kTexts[];
extern const size_t kTextCount;

enum : unsigned {
    TEXTURE_2D = 0x0DE1, UNSIGNED_BYTE = 0x1401, UNSIGNED_INT = 0x1405, FLOAT = 0x1406, DEPTH = 0x1801, COLOR = 0x1800,
    DEPTH_COMPONENT = 0x1902, RED = 0x1903, RGBA = 0x1908, RG = 0x8227, RED_INTEGER = 0x8D94, NEAREST = 0x2600,
    TEXTURE_MAG_FILTER = 0x2800, TEXTURE_MIN_FILTER = 0x2801, TEXTURE_WRAP_S = 0x2802, TEXTURE_WRAP_T = 0x2803, CLAMP_TO_EDGE = 0x812F,
    TEXTURE0 = 0x84C0, TEXTURE_2D_ARRAY = 0x8C1A, RGBA32F = 0x8814, RGBA32UI = 0x8D70, RGB32UI = 0x8D71, RG32UI = 0x823C, RG_INTEGER = 0x8228, RGB_INTEGER = 0x8D98, RGBA_INTEGER = 0x8D99, RGBA16F = 0x881A, RGBA8 = 0x8058, RG32F = 0x8230, R32F = 0x822E, R16F = 0x822D, RGB = 0x1907, RGB32F = 0x8815, R8 = 0x8229, R8UI = 0x8232,
    R32UI = 0x8236, HALF_FLOAT = 0x140B, DEPTH_COMPONENT32F = 0x8CAC, FRAMEBUFFER = 0x8D40, COLOR_ATTACHMENT0 = 0x8CE0,
    DEPTH_ATTACHMENT = 0x8D00, FRAMEBUFFER_COMPLETE = 0x8CD5, VERTEX_SHADER = 0x8B31, FRAGMENT_SHADER = 0x8B30, COMPILE_STATUS = 0x8B81,
    LINK_STATUS = 0x8B82, POINTS = 0, TRIANGLES = 4, MAX_TEXTURE_SIZE = 0x0D33, MAX_ARRAY_TEXTURE_LAYERS = 0x88FF, MAX_DRAW_BUFFERS = 0x8824, MAX_COLOR_ATTACHMENTS = 0x8CDF, BLEND = 0x0BE2, ONE = 1,
    DEPTH_TEST = 0x0B71, SCISSOR_TEST = 0x0C11, CULL_FACE = 0x0B44, LESS = 0x0201, GREATER = 0x0204, NUM_EXTENSIONS = 0x821D, EXTENSIONS = 0x1F03,
    UNPACK_ALIGNMENT = 0x0CF5, PACK_ALIGNMENT = 0x0D05,
};

#define PATINA_GL(X)                                                                                                  \
    X(void, ActiveTexture, unsigned) X(void, AttachShader, unsigned, unsigned) X(void, BindFramebuffer, unsigned, unsigned) \
    X(void, BindTexture, unsigned, unsigned) X(void, BindVertexArray, unsigned) X(void, BlendFunc, unsigned, unsigned) X(unsigned, CheckFramebufferStatus, unsigned) \
    X(void, ClearBufferfv, unsigned, int, const float*) X(void, CompileShader, unsigned)                                 \
    X(void, CopyTexSubImage3D, unsigned, int, int, int, int, int, int, int, int)                                          \
    X(unsigned, CreateProgram) X(unsigned, CreateShader, unsigned)                                                        \
    X(void, DeleteFramebuffers, int, const unsigned*) X(void, DeleteProgram, unsigned) X(void, DeleteShader, unsigned)    \
    X(void, DeleteTextures, int, const unsigned*) X(void, DepthFunc, unsigned) X(void, DepthMask, unsigned char)          \
    X(void, Disable, unsigned) X(void, DrawArrays, unsigned, int, int) X(void, DrawArraysInstanced, unsigned, int, int, int) \
    X(void, DrawBuffers, int, const unsigned*) X(void, Enable, unsigned) X(void, Flush)                                   \
    X(void, FramebufferTexture2D, unsigned, unsigned, unsigned, unsigned, int)                                            \
    X(void, GenFramebuffers, int, unsigned*) X(void, GenTextures, int, unsigned*) X(void, GenVertexArrays, int, unsigned*) \
    X(unsigned, GetError) X(void, GetIntegerv, unsigned, int*) X(void, GetProgramInfoLog, unsigned, int, int*, char*)     \
    X(void, GetProgramiv, unsigned, unsigned, int*) X(void, GetShaderInfoLog, unsigned, int, int*, char*)                 \
    X(void, GetShaderiv, unsigned, unsigned, int*) X(const char*, GetStringi, unsigned, unsigned)                         \
    X(int, GetUniformLocation, unsigned, const char*) X(void, LinkProgram, unsigned) X(void, PixelStorei, unsigned, int)  \
    X(void, ReadBuffer, unsigned) X(void, ReadPixels, int, int, int, int, unsigned, unsigned, void*)                      \
    X(void, Scissor, int, int, int, int) X(void, ShaderSource, unsigned, int, const char* const*, const int*)             \
    X(void, TexImage2D, unsigned, int, int, int, int, int, unsigned, unsigned, const void*)                               \
    X(void, TexImage3D, unsigned, int, int, int, int, int, int, unsigned, unsigned, const void*)                          \
    X(void, TexParameteri, unsigned, unsigned, int)                                                                       \
    X(void, TexSubImage3D, unsigned, int, int, int, int, int, int, int, unsigned, unsigned, const void*)                  \
    X(void, Uniform1fv, int, int, const float*) X(void, Uniform1i, int, int) X(void, Uniform1ui, int, unsigned)           \
    X(void, Uniform2iv, int, int, const int*) X(void, Uniform2uiv, int, int, const unsigned*)                             \
    X(void, Uniform3fv, int, int, const float*) X(void, Uniform4fv, int, int, const float*)                               \
    X(void, UseProgram, unsigned) X(void, Viewport, int, int, int, int)

struct Failed : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Context {
#define X(R, name, ...) R (*name)(__VA_ARGS__) = nullptr;
    PATINA_GL(X)
#undef X
    void (*Finish)() = nullptr;   // (for timing alone: a host may not have it)
    detail::ThreadId thread;
    int maxSize = 0, maxLayers = 0, maxDrawn = 0;   // (maxDrawn: images at once)
    unsigned vertexArray = 0;

    // A program of the texts named (a line "//@ name" in one: that text there), after `defines`; `body`: a function written
    // at run time, after the text it is given with. Kept, by all of that.
    struct Part {
        const char* text;
        std::string body = {};
    };
    struct Program {
        unsigned id = 0;
        std::map<std::string, int, std::less<>> uniforms = {};   // (a driver may take long to look one up)
    };
    Program& program(const std::string& defines, const std::vector<Part>& vertex, const std::vector<Part>& fragment);

    // Images to draw to that earlier draws are done with, of any bake: a driver takes long to make one. What is in them is
    // what was drawn there last.
    struct Image {
        unsigned id = 0, internal = 0;
        int w = 0, h = 0, layers = 0;   // (0: not an array)
    };
    unsigned takeImage(unsigned internal, int w, int h, int layers = 0);   // 0: none such
    void keepImage(const Image& image);
    void trimImages(uint64_t most = kMostKept);            // those not used for longest go
    void deleteTexture(unsigned id);
    // A framebuffer of these to draw to, bound; kept as long as they are.
    void bindTargets(const std::vector<unsigned>& colours, unsigned depth);

private:
    static constexpr uint64_t kMostKept = 256 << 20;
    static constexpr size_t kMostImages = 1024;
    unsigned compile(unsigned kind, const std::string& text);
    std::map<std::string, Program> m_programs;
    std::vector<Image> m_images;                              // the longest unused first
    std::map<std::vector<unsigned>, unsigned> m_targets;      // by the depth's texture and the colours'
};

// The context given (patina_use_webgl2), if it is this thread's; held while it is used.
class Lease {
public:
    Lease();
    ~Lease();
    explicit operator bool() const { return m_context != nullptr; }
    Context& operator*() const { return *m_context; }

private:
    Context* m_context = nullptr;
};

} // namespace patina::gl
