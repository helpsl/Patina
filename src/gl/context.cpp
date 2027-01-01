#include "context.hpp"
#include "gl_bake.hpp"

#include <algorithm>
#include <cstring>

namespace patina::gl {

namespace {

detail::Mutex s_mutex;
std::unique_ptr<Context> s_context;

void Append(std::string& out, const char* name) {
    for (size_t i = 0; i < kTextCount; ++i) {
        if (std::strcmp(kTexts[i].name, name))
            continue;
        const std::string text = kTexts[i].text;
        for (size_t at = 0; at < text.size();) {
            const size_t end = std::min(text.find('\n', at), text.size() - 1) + 1;
            if (text.compare(at, 4, "//@ ") == 0)
                Append(out, text.substr(at + 4, end - at - 5).c_str());
            else
                out.append(text, at, end - at);
            at = end;
        }
        return;
    }
    throw Failed(std::string("no shader text ") + name);
}

} // namespace

unsigned Context::compile(unsigned kind, const std::string& text) {
    const unsigned s = CreateShader(kind);
    const char* all = text.c_str();
    ShaderSource(s, 1, &all, nullptr);
    CompileShader(s);
    int ok = 0;
    GetShaderiv(s, COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2000] = "";
        GetShaderInfoLog(s, sizeof log, nullptr, log);
        DeleteShader(s);
        throw Failed(std::string("a shader won't compile: ") + log);
    }
    return s;
}

Context::Program& Context::program(const std::string& defines, const std::vector<Part>& vertex, const std::vector<Part>& fragment) {
    std::string key = defines;
    for (const auto* parts : {&vertex, &fragment}) {
        key += '\1';
        for (const Part& p : *parts)
            key += p.text, key += '\2', key += p.body, key += '\3';
    }
    if (const auto it = m_programs.find(key); it != m_programs.end())
        return it->second;
    const auto whole = [&](const std::vector<Part>& parts) {
        std::string text = "#version 300 es\nprecision highp float;\nprecision highp int;\n" + defines;
        for (const Part& p : parts) {
            Append(text, p.text);
            text += p.body;
        }
        return text;
    };
    const std::pair<std::string, std::string> texts = {
        vertex.empty() ? "#version 300 es\nvoid main() { gl_Position = vec4(float(gl_VertexID & 1) * 4.0 - 1.0, float(gl_VertexID >> 1) * 4.0 - 1.0, 0.0, 1.0); }\n"
                       : whole(vertex),
        whole(fragment)};
    if (m_programs.size() >= 256) {   // (a material being edited: each of its forms has its own)
        for (const auto& [what, made] : m_programs)
            DeleteProgram(made.id);
        m_programs.clear();
    }
    const unsigned v = compile(VERTEX_SHADER, texts.first);
    unsigned f = 0;
    try {
        f = compile(FRAGMENT_SHADER, texts.second);
    } catch (...) {
        DeleteShader(v);
        throw;
    }
    const unsigned p = CreateProgram();
    AttachShader(p, v), AttachShader(p, f), LinkProgram(p);
    DeleteShader(v), DeleteShader(f);
    int ok = 0;
    GetProgramiv(p, LINK_STATUS, &ok);
    if (!ok) {
        char log[2000] = "";
        GetProgramInfoLog(p, sizeof log, nullptr, log);
        DeleteProgram(p);
        throw Failed(std::string("a program won't link: ") + log);
    }
    return m_programs[key] = {p};
}

unsigned Context::takeImage(unsigned internal, int w, int h, int layers) {
    for (size_t i = m_images.size(); i-- > 0;)
        if (const Image t = m_images[i]; t.internal == internal && t.w == w && t.h == h && t.layers == layers) {
            m_images.erase(m_images.begin() + static_cast<std::ptrdiff_t>(i));
            return t.id;
        }
    return 0;
}

void Context::keepImage(const Image& image) { m_images.push_back(image); }

void Context::trimImages(uint64_t most) {
    const auto bytes = [](const Image& t) {
        const uint64_t texel = t.internal == RGBA32F || t.internal == RGBA32UI ? 16 : t.internal == RGBA16F || t.internal == RG32F ? 8 : t.internal == R8 || t.internal == R8UI ? 1 : 4;
        return texel * uint64_t(t.w) * uint64_t(t.h) * uint64_t(std::max(1, t.layers));
    };
    uint64_t kept = 0;
    size_t first = m_images.size();
    while (first > 0 && m_images.size() - first < kMostImages && kept + bytes(m_images[first - 1]) <= most)
        kept += bytes(m_images[--first]);
    for (size_t i = 0; i < first; ++i)
        deleteTexture(m_images[i].id);
    m_images.erase(m_images.begin(), m_images.begin() + static_cast<std::ptrdiff_t>(first));
}

void Context::deleteTexture(unsigned id) {
    for (auto it = m_targets.begin(); it != m_targets.end();)
        if (std::find(it->first.begin(), it->first.end(), id) != it->first.end()) {
            DeleteFramebuffers(1, &it->second);
            it = m_targets.erase(it);
        } else
            ++it;
    DeleteTextures(1, &id);
}

void Context::bindTargets(const std::vector<unsigned>& colours, unsigned depth) {
    std::vector<unsigned> key = {depth};
    key.insert(key.end(), colours.begin(), colours.end());
    if (const auto it = m_targets.find(key); it != m_targets.end())
        return BindFramebuffer(FRAMEBUFFER, it->second);
    unsigned made = 0;
    GenFramebuffers(1, &made);
    m_targets[key] = made;
    BindFramebuffer(FRAMEBUFFER, made);
    std::vector<unsigned> buffers;
    for (const unsigned t : colours) {
        buffers.push_back(COLOR_ATTACHMENT0 + static_cast<unsigned>(buffers.size()));
        FramebufferTexture2D(FRAMEBUFFER, buffers.back(), TEXTURE_2D, t, 0);
    }
    if (depth)
        FramebufferTexture2D(FRAMEBUFFER, DEPTH_ATTACHMENT, TEXTURE_2D, depth, 0);
    DrawBuffers(static_cast<int>(buffers.size()), buffers.data());
    if (CheckFramebufferStatus(FRAMEBUFFER) != FRAMEBUFFER_COMPLETE) {
        BindFramebuffer(FRAMEBUFFER, 0);
        DeleteFramebuffers(1, &made);
        m_targets.erase(key);
        throw Failed("no such images to draw to");
    }
}

Lease::Lease() {
    s_mutex.lock();
    if (s_context && s_context->thread == detail::ThisThread())
        m_context = s_context.get();
}
Lease::~Lease() { s_mutex.unlock(); }

std::string Use(GetProc get) {
    const detail::Locked lock(s_mutex);
    s_context.reset();
    if (!get)
        return {};
    auto g = std::make_unique<Context>();
#define X(R, name, ...)                                              \
    g->name = reinterpret_cast<R (*)(__VA_ARGS__)>(get("gl" #name)); \
    if (!g->name)                                                    \
        return "no gl" #name;
    PATINA_GL(X)
#undef X
    g->Finish = reinterpret_cast<void (*)()>(get("glFinish"));
    int count = 0;
    g->GetIntegerv(NUM_EXTENSIONS, &count);
    bool floats = false;
    for (int i = 0; i < count; ++i) {
        const char* e = g->GetStringi(EXTENSIONS, static_cast<unsigned>(i));
        const std::string name = e ? e : "";
        floats = floats || name == "GL_EXT_color_buffer_float" || name == "EXT_color_buffer_float";
    }
    if (!floats)
        return "no EXT_color_buffer_float";
    g->GetIntegerv(MAX_TEXTURE_SIZE, &g->maxSize);
    g->GetIntegerv(MAX_ARRAY_TEXTURE_LAYERS, &g->maxLayers);
    int attached = 0;
    g->GetIntegerv(MAX_DRAW_BUFFERS, &g->maxDrawn), g->GetIntegerv(MAX_COLOR_ATTACHMENTS, &attached);
    g->maxDrawn = std::min(g->maxDrawn, attached);
    g->GenVertexArrays(1, &g->vertexArray);
    g->thread = detail::ThisThread();
    s_context = std::move(g);
    return {};
}

} // namespace patina::gl
