// OHOS backend for the neutral PlatformHost API.
// Window/surface/input/NAPI live in EngineNapi; this file provides the same
// host_* / run_engine contract as the SDL3 backend on top of the OHOS engine
// thread, so engine adapters stay platform-agnostic.
#include "platform/PlatformHost.h"
#include "platform/GLSurface.h"
#include "platform/PlatformInfo.h"
#include "platform/ohos/EngineNapi.h"

#include <GLES3/gl3.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nimbus::platform {

namespace {

struct GlTexture {
    GLuint id = 0;
    GLuint fbo = 0;
    int w = 0;
    int h = 0;
    HostTextureAccess access = HostTextureAccess::Static;
    HostTextureFormat format = HostTextureFormat::Rgba8;
    HostBlendMode blend = HostBlendMode::Blend;
    uint8_t alpha = 255;
    uint8_t cr = 255, cg = 255, cb = 255;
    std::vector<uint8_t> staging;
};

struct RenderState {
    GLuint program = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLint loc_out = -1;
    GLint loc_color = -1;
    GLint loc_swizzle = -1;
    GLint loc_use_tex = -1;
    GLint loc_tex = -1;
    int out_w = 0;
    int out_h = 0;
    int logical_w = 0;
    int logical_h = 0;
    int logical_mode = 0; // 0 = disabled, 2 = letterbox
    GlTexture* target = nullptr;
    bool clip_enabled = false;
    int clip_x = 0, clip_y = 0, clip_w = 0, clip_h = 0;
    HostBlendMode draw_blend = HostBlendMode::Blend;
    uint8_t draw_r = 0, draw_g = 0, draw_b = 0, draw_a = 255;
    std::vector<GlTexture*> textures;
};

struct HostState {
    const EngineAdapter* adapter = nullptr;
    bool active = false;
    bool engine_inited = false;
    bool stop_quit_sent = false;
    HostOptions host_opts;
    WindowOptions window_opts;
    HostResult result = HostResult::Continue;
    std::unique_ptr<GLSurface> gl_surface;
    std::string title = "NimbusVN";
    std::string error;
    bool mouse_valid = false;
    float mouse_x = 0.0f;
    float mouse_y = 0.0f;
    RenderState r;
};

HostState g;

// ---------------------------------------------------------------------------
// GL / renderer helpers
// ---------------------------------------------------------------------------

void clear_renderer_gpu() {
    if (g.r.program) glDeleteProgram(g.r.program);
    if (g.r.vbo) glDeleteBuffers(1, &g.r.vbo);
    if (g.r.vao) glDeleteVertexArrays(1, &g.r.vao);
    g.r.program = 0;
    g.r.vbo = 0;
    g.r.vao = 0;
    g.r.loc_out = g.r.loc_color = g.r.loc_swizzle = -1;
    g.r.loc_use_tex = g.r.loc_tex = -1;
    g.r.target = nullptr;
    for (GlTexture* t : g.r.textures) {
        t->id = 0;
        t->fbo = 0;
    }
}

bool ensure_gl_context() {
    if (g.gl_surface) return true;
    OhosEngineHost& host = OhosEngineHost::instance();
    void* surface = host.surface_handle();
    if (!surface) {
        g.error = "no OHOS native window surface";
        return false;
    }
    int w = 0, h = 0;
    host.get_window_size(&w, &h);
    if (w <= 0 || h <= 0) {
        w = g.window_opts.width > 0 ? g.window_opts.width : 1280;
        h = g.window_opts.height > 0 ? g.window_opts.height : 720;
    }
    std::string err;
    std::unique_ptr<GLSurface> s = GLSurface::create(surface, w, h, &err);
    if (!s) {
        g.error = err.empty() ? "EGL surface creation failed" : err;
        return false;
    }
    g.gl_surface = std::move(s);
    g.gl_surface->make_current();
    g.r.out_w = w;
    g.r.out_h = h;
    return true;
}

void destroy_gl_context() {
    if (!g.gl_surface) return;
    g.gl_surface->make_current();
    clear_renderer_gpu();
    g.gl_surface.reset();
}

GLuint compile_shader(GLenum type, const char* src) {
    const GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetShaderInfoLog(sh, sizeof(log), nullptr, log);
        g.error = std::string("shader compile failed: ") + log;
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

bool ensure_renderer_assets() {
    if (g.r.program && g.r.vao && g.r.vbo) return true;
    if (!g.gl_surface) return false;
    static const char* kVS =
        "#version 300 es\n"
        "layout(location=0) in vec2 aPos;\n"
        "layout(location=1) in vec2 aUV;\n"
        "layout(location=2) in vec4 aColor;\n"
        "uniform vec2 uOut;\n"
        "out vec2 vUV;\n"
        "out vec4 vColor;\n"
        "void main() {\n"
        "  vec2 ndc = vec2(aPos.x / uOut.x * 2.0 - 1.0,\n"
        "                  1.0 - aPos.y / uOut.y * 2.0);\n"
        "  gl_Position = vec4(ndc, 0.0, 1.0);\n"
        "  vUV = aUV;\n"
        "  vColor = aColor;\n"
        "}\n";
    static const char* kFS =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec2 vUV;\n"
        "in vec4 vColor;\n"
        "uniform sampler2D uTex;\n"
        "uniform vec4 uColor;\n"
        "uniform int uSwizzle;\n"
        "uniform int uUseTex;\n"
        "out vec4 fragColor;\n"
        "void main() {\n"
        "  vec4 c = vec4(1.0);\n"
        "  if (uUseTex != 0) c = texture(uTex, vUV);\n"
        "  if (uSwizzle == 1) c = vec4(c.b, c.g, c.r, 1.0);\n"
        "  fragColor = c * vColor * uColor;\n"
        "}\n";
    const GLuint vs = compile_shader(GL_VERTEX_SHADER, kVS);
    if (!vs) return false;
    const GLuint fs = compile_shader(GL_FRAGMENT_SHADER, kFS);
    if (!fs) {
        glDeleteShader(vs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512] = {0};
        glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
        g.error = std::string("shader link failed: ") + log;
        glDeleteProgram(prog);
        return false;
    }
    g.r.program = prog;
    g.r.loc_out = glGetUniformLocation(prog, "uOut");
    g.r.loc_color = glGetUniformLocation(prog, "uColor");
    g.r.loc_swizzle = glGetUniformLocation(prog, "uSwizzle");
    g.r.loc_use_tex = glGetUniformLocation(prog, "uUseTex");
    g.r.loc_tex = glGetUniformLocation(prog, "uTex");
    glUseProgram(prog);
    if (g.r.loc_tex >= 0) glUniform1i(g.r.loc_tex, 0);
    glGenVertexArrays(1, &g.r.vao);
    glGenBuffers(1, &g.r.vbo);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    return true;
}

bool prepare_renderer() {
    if (!ensure_gl_context()) return false;
    g.gl_surface->make_current();
    return ensure_renderer_assets();
}

void sync_window_size() {
    if (!g.gl_surface) return;
    int ww = 0, wh = 0;
    OhosEngineHost::instance().get_window_size(&ww, &wh);
    if (ww > 0 && wh > 0) {
        int cw = 0, ch = 0;
        g.gl_surface->get_size(&cw, &ch);
        if (cw != ww || ch != wh) g.gl_surface->resize(ww, wh);
    }
    int ow = 0, oh = 0;
    g.gl_surface->get_size(&ow, &oh);
    if (ow <= 0) ow = g.window_opts.width > 0 ? g.window_opts.width : 1280;
    if (oh <= 0) oh = g.window_opts.height > 0 ? g.window_opts.height : 720;
    g.r.out_w = ow;
    g.r.out_h = oh;
}

void map_output_point(float x, float y, float* ox, float* oy) {
    if (!g.r.target && g.r.logical_w > 0 && g.r.logical_h > 0 && g.r.logical_mode != 0) {
        const float ow = g.r.out_w > 0 ? float(g.r.out_w) : 1.0f;
        const float oh = g.r.out_h > 0 ? float(g.r.out_h) : 1.0f;
        const float sx = ow / float(g.r.logical_w);
        const float sy = oh / float(g.r.logical_h);
        if (g.r.logical_mode == 2) {
            const float s = std::min(sx, sy);
            const float dx = (ow - float(g.r.logical_w) * s) * 0.5f;
            const float dy = (oh - float(g.r.logical_h) * s) * 0.5f;
            *ox = dx + x * s;
            *oy = dy + y * s;
        } else {
            *ox = x * sx;
            *oy = y * sy;
        }
    } else {
        *ox = x;
        *oy = y;
    }
}

void apply_scissor(int target_h) {
    if (!g.r.clip_enabled) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }
    int x = g.r.clip_x, y = g.r.clip_y, w = g.r.clip_w, h = g.r.clip_h;
    if (!g.r.target && g.r.logical_w > 0 && g.r.logical_h > 0 && g.r.logical_mode != 0) {
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        map_output_point(float(x), float(y), &x0, &y0);
        map_output_point(float(x + w), float(y + h), &x1, &y1);
        x = int(std::floor(x0));
        y = int(std::floor(y0));
        w = int(std::ceil(x1 - x0));
        h = int(std::ceil(y1 - y0));
    }
    const int gl_y = target_h - (y + h);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, gl_y, std::max(0, w), std::max(0, h));
}

void bind_current_target() {
    if (g.r.target) {
        glBindFramebuffer(GL_FRAMEBUFFER, g.r.target->fbo);
        glViewport(0, 0, g.r.target->w, g.r.target->h);
        apply_scissor(g.r.target->h);
    } else {
        sync_window_size();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, g.r.out_w, g.r.out_h);
        apply_scissor(g.r.out_h);
    }
}

void apply_blend(HostBlendMode mode) {
    if (mode == HostBlendMode::None) {
        glDisable(GL_BLEND);
        return;
    }
    glEnable(GL_BLEND);
    switch (mode) {
        case HostBlendMode::Add:
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ONE);
            break;
        case HostBlendMode::Mod:
            glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_DST_ALPHA, GL_ZERO);
            break;
        case HostBlendMode::AlphaMultiply:
            glBlendFuncSeparate(GL_ZERO, GL_SRC_ALPHA, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case HostBlendMode::BlendPremult:
            glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                                GL_ONE_MINUS_SRC_ALPHA);
            break;
        case HostBlendMode::SwWrite:
            glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA);
            break;
        case HostBlendMode::Blend:
        case HostBlendMode::None:
        default:
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                                GL_ONE_MINUS_SRC_ALPHA);
            break;
    }
}

struct Vertex {
    float x, y, u, v, r, g, b, a;
};

void draw_vertices(GlTexture* tex, const Vertex* verts, int nverts,
                   const GLuint* indices, int nindices, HostBlendMode blend,
                   float cr, float cg, float cb, float ca) {
    if (!verts || nverts <= 0) return;
    if (!prepare_renderer()) return;
    bind_current_target();
    apply_blend(blend);
    glUseProgram(g.r.program);
    glUniform2f(g.r.loc_out, float(g.r.target ? g.r.target->w : g.r.out_w),
                float(g.r.target ? g.r.target->h : g.r.out_h));
    glUniform4f(g.r.loc_color, cr, cg, cb, ca);
    glUniform1i(g.r.loc_use_tex, tex ? 1 : 0);
    glUniform1i(g.r.loc_swizzle,
                tex && tex->format == HostTextureFormat::Argb8 ? 1 : 0);
    glUniform1i(g.r.loc_tex, 0);
    if (tex) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex->id);
    }
    glBindVertexArray(g.r.vao);
    glBindBuffer(GL_ARRAY_BUFFER, g.r.vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(Vertex) * nverts, verts, GL_DYNAMIC_DRAW);
    const GLsizei stride = sizeof(Vertex);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, (const void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride,
                          (const void*)offsetof(Vertex, u));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride,
                          (const void*)offsetof(Vertex, r));
    if (indices && nindices > 0)
        glDrawElements(GL_TRIANGLES, nindices, GL_UNSIGNED_INT, indices);
    else
        glDrawArrays(GL_TRIANGLES, 0, nverts);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void build_quad(const float p[4][2], const float uv[4][2], Vertex out[6]) {
    static const int order[6] = {0, 1, 2, 1, 3, 2};
    for (int i = 0; i < 6; i++) {
        const int k = order[i];
        out[i] = Vertex{p[k][0], p[k][1], uv[k][0], uv[k][1], 1, 1, 1, 1};
    }
}

void map_quad_points(const float in_xy[4][2], float out_xy[4][2]) {
    for (int i = 0; i < 4; i++)
        map_output_point(in_xy[i][0], in_xy[i][1], &out_xy[i][0], &out_xy[i][1]);
}

GlTexture* as_texture(void* p) { return static_cast<GlTexture*>(p); }

HostResult dispatch_event(HostEvent ev) {
    if (!g.active || g.adapter == nullptr || g.adapter->event == nullptr) return g.result;
    if (g.result != HostResult::Continue) return g.result;
    g.result = g.adapter->event(ev);
    return g.result;
}

void dispatch_input(const HostInputEvent& in) {
    HostEvent ev;
    switch (in.type) {
        case HostInputEvent::Type::Key:
            ev.type = in.down ? HostEvent::Type::KeyDown : HostEvent::Type::KeyUp;
            ev.key = static_cast<HostKey>(in.code);
            break;
        case HostInputEvent::Type::Move:
            ev.type = HostEvent::Type::MouseMove;
            ev.x = in.x;
            ev.y = in.y;
            if (g.mouse_valid) {
                ev.xrel = in.x - g.mouse_x;
                ev.yrel = in.y - g.mouse_y;
            }
            g.mouse_x = in.x;
            g.mouse_y = in.y;
            g.mouse_valid = true;
            break;
        case HostInputEvent::Type::Button:
            ev.type = in.down ? HostEvent::Type::MouseButtonDown
                              : HostEvent::Type::MouseButtonUp;
            ev.button = in.code;
            ev.click = in.click;
            ev.x = in.x;
            ev.y = in.y;
            g.mouse_x = in.x;
            g.mouse_y = in.y;
            g.mouse_valid = true;
            break;
        case HostInputEvent::Type::Wheel:
            ev.type = HostEvent::Type::MouseWheel;
            ev.wheel_y = static_cast<float>(in.code);
            ev.x = g.mouse_x;
            ev.y = g.mouse_y;
            break;
        case HostInputEvent::Type::Menu:
            ev.type = HostEvent::Type::Menu;
            ev.x = in.x;
            ev.y = in.y;
            break;
        case HostInputEvent::Type::Text:
            ev.type = HostEvent::Type::TextInput;
            ev.text = in.text;
            break;
        case HostInputEvent::Type::Resume:
            ev.type = HostEvent::Type::Resume;
            break;
    }
    dispatch_event(std::move(ev));
}

} // namespace

// ---------------------------------------------------------------------------
// Host window / display / input helpers
// ---------------------------------------------------------------------------

void* host_window() { return OhosEngineHost::instance().surface_handle(); }

bool host_video_ready() { return OhosEngineHost::instance().surface_handle() != nullptr; }

bool host_create_window(const WindowOptions& options) {
    g.window_opts = options;
    if (!options.title.empty()) {
        g.title = options.title;
        OhosEngineHost::instance().notify_title(g.title.c_str());
    }
    return host_video_ready();
}

bool host_recreate_window(const WindowOptions& options) {
    destroy_gl_context();
    return host_create_window(options);
}

void host_show_window() {}
void host_hide_window() {}

void host_set_title(const char* title) {
    g.title = title ? title : "";
    OhosEngineHost::instance().notify_title(g.title.c_str());
}
const char* host_get_title() { return g.title.c_str(); }

void host_set_fullscreen(bool fullscreen) {
    g.window_opts.fullscreen = fullscreen;
    OhosEngineHost::instance().notify_fullscreen(fullscreen);
}

bool host_set_window_size(int width, int height) {
    if (width > 0) g.window_opts.width = width;
    if (height > 0) g.window_opts.height = height;
    return true;
}

void host_get_window_size(int* w, int* h) {
    int ww = 0, wh = 0;
    OhosEngineHost::instance().get_window_size(&ww, &wh);
    if (ww <= 0) ww = g.window_opts.width > 0 ? g.window_opts.width : 1280;
    if (wh <= 0) wh = g.window_opts.height > 0 ? g.window_opts.height : 720;
    if (w) *w = ww;
    if (h) *h = wh;
}

void host_get_window_size_pixels(int* w, int* h) { host_get_window_size(w, h); }

void host_get_window_position(int* x, int* y) {
    if (x) *x = 0;
    if (y) *y = 0;
}

void host_get_desktop_size(int* w, int* h) { host_get_window_size(w, h); }

bool host_get_desktop_usable_bounds(int* x, int* y, int* w, int* h) {
    int ww = 0, wh = 0;
    host_get_window_size(&ww, &wh);
    if (x) *x = 0;
    if (y) *y = 0;
    if (w) *w = ww;
    if (h) *h = wh;
    return true;
}

void host_set_icon(const void*, int, int, int) {}
void host_minimize_window() {}
void host_show_cursor(bool) {}
void host_warp_mouse(float, float) {}

void host_get_mouse(float* x, float* y) {
    if (x) *x = g.mouse_x;
    if (y) *y = g.mouse_y;
}

void host_show_ime() { OhosEngineHost::instance().notify_ime(true, 0, 0, 0, 0); }
void host_hide_ime() { OhosEngineHost::instance().notify_ime(false, 0, 0, 0, 0); }

bool host_window_visible() { return host_video_ready(); }
bool host_virtual_keyboard() { return true; }
const char* host_last_error() { return g.error.c_str(); }

// ---------------------------------------------------------------------------
// GL context / Vulkan stubs
// ---------------------------------------------------------------------------

bool host_gl_create_context(int, int, bool) {
    destroy_gl_context();
    if (!ensure_gl_context()) return false;
    g.gl_surface->make_current();
    return true;
}

bool host_gl_make_current() {
    if (!g.gl_surface) return false;
    g.gl_surface->make_current();
    return true;
}

void host_gl_destroy_context() { destroy_gl_context(); }

bool host_gl_set_swap_interval(int interval) {
    if (!ensure_gl_context()) return false;
    g.gl_surface->make_current();
    return g.gl_surface->set_vsync(interval != 0);
}

void host_gl_swap_buffers() {
    if (g.gl_surface) g.gl_surface->present();
}

void* host_gl_get_proc(const char* name) {
    if (!g.gl_surface) return nullptr;
    return g.gl_surface->get_proc(name);
}

bool host_vulkan_load() { return false; }
const char* const* host_vulkan_instance_extensions(uint32_t* count) {
    if (count) *count = 0;
    return nullptr;
}
bool host_vulkan_create_surface(void*, uint64_t*) { return false; }
void host_vulkan_unload() {}

// ---------------------------------------------------------------------------
// Host 2D renderer (GLES3)
// ---------------------------------------------------------------------------

bool host_renderer_ready() {
    if (!ensure_gl_context()) return false;
    return ensure_renderer_assets();
}

bool host_renderer_attach_window(void*) { return false; }

void host_renderer_detach_window() {}

bool host_renderer_set_logical_presentation(int w, int h, bool letterbox) {
    g.r.logical_w = w;
    g.r.logical_h = h;
    g.r.logical_mode = letterbox ? 2 : 0;
    return true;
}

void host_renderer_get_output_size(int* w, int* h) {
    int ow = 0, oh = 0;
    if (g.r.target) {
        ow = g.r.target->w;
        oh = g.r.target->h;
    } else if (g.gl_surface) {
        sync_window_size();
        ow = g.r.out_w;
        oh = g.r.out_h;
    }
    if (w) *w = ow;
    if (h) *h = oh;
}

void host_renderer_get_logical_presentation(int* w, int* h, int* mode) {
    if (w) *w = g.r.logical_w;
    if (h) *h = g.r.logical_h;
    if (mode) *mode = g.r.logical_mode;
}

bool host_renderer_set_vsync(bool on) {
    if (!ensure_gl_context()) return false;
    return g.gl_surface->set_vsync(on);
}

const char* host_renderer_name() { return "ohos-gles"; }

int host_render_driver_count() { return 1; }
const char* host_render_driver_name(int index) { return index == 0 ? "gles" : nullptr; }

void* host_renderer_create_texture(int w, int h, HostTextureAccess access,
                                   HostTextureFormat format) {
    if (w <= 0 || h <= 0) return nullptr;
    if (!prepare_renderer()) return nullptr;
    auto* t = new GlTexture();
    t->w = w;
    t->h = h;
    t->access = access;
    t->format = format;
    glGenTextures(1, &t->id);
    if (!t->id) {
        delete t;
        return nullptr;
    }
    glBindTexture(GL_TEXTURE_2D, t->id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 nullptr);
    if (access == HostTextureAccess::Target) {
        glGenFramebuffers(1, &t->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               t->id, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            g.error = "framebuffer incomplete";
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
            glDeleteTextures(1, &t->id);
            delete t;
            return nullptr;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    g.r.textures.push_back(t);
    return t;
}

void host_renderer_destroy_texture(void* tex) {
    GlTexture* t = as_texture(tex);
    if (!t) return;
    if (g.gl_surface) {
        g.gl_surface->make_current();
        if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
        if (t->id) glDeleteTextures(1, &t->id);
    }
    auto& v = g.r.textures;
    v.erase(std::remove(v.begin(), v.end(), t), v.end());
    if (g.r.target == t) g.r.target = nullptr;
    delete t;
}

void host_renderer_update_texture(void* tex, const void* pixels, int pitch,
                                  const HostRect* src) {
    GlTexture* t = as_texture(tex);
    if (!t || !pixels || t->w <= 0 || t->h <= 0) return;
    if (!prepare_renderer()) return;
    int x = 0, y = 0, w = t->w, h = t->h;
    if (src) {
        x = int(src->x);
        y = int(src->y);
        w = int(src->w);
        h = int(src->h);
    }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > t->w) w = t->w - x;
    if (y + h > t->h) h = t->h - y;
    if (w <= 0 || h <= 0) return;
    glBindTexture(GL_TEXTURE_2D, t->id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const int row_pixels = pitch >= 4 ? pitch / 4 : w;
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row_pixels);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool host_renderer_lock_texture(void* tex, void** pixels, int* pitch) {
    GlTexture* t = as_texture(tex);
    if (!t || !pixels) return false;
    const size_t bytes = size_t(t->w) * size_t(t->h) * 4u;
    if (t->staging.size() != bytes) t->staging.resize(bytes);
    *pixels = t->staging.empty() ? nullptr : t->staging.data();
    if (pitch) *pitch = t->w * 4;
    return !t->staging.empty();
}

void host_renderer_unlock_texture(void* tex) {
    GlTexture* t = as_texture(tex);
    if (!t || t->staging.empty()) return;
    host_renderer_update_texture(tex, t->staging.data(), t->w * 4, nullptr);
}

bool host_renderer_texture_size(void* tex, float* w, float* h) {
    GlTexture* t = as_texture(tex);
    if (!t) return false;
    if (w) *w = float(t->w);
    if (h) *h = float(t->h);
    return true;
}

void host_renderer_set_texture_blend(void* tex, HostBlendMode mode) {
    if (GlTexture* t = as_texture(tex)) t->blend = mode;
}
void host_renderer_set_texture_alpha_mod(void* tex, uint8_t a) {
    if (GlTexture* t = as_texture(tex)) t->alpha = a;
}
void host_renderer_set_texture_color_mod(void* tex, uint8_t r, uint8_t g, uint8_t b) {
    if (GlTexture* t = as_texture(tex)) {
        t->cr = r;
        t->cg = g;
        t->cb = b;
    }
}

void* host_renderer_get_target() { return g.r.target; }

void host_renderer_set_target(void* tex) {
    g.r.target = as_texture(tex);
}

bool host_renderer_clip_enabled() { return g.r.clip_enabled; }

void host_renderer_get_clip_rect(int* x, int* y, int* w, int* h) {
    if (x) *x = g.r.clip_x;
    if (y) *y = g.r.clip_y;
    if (w) *w = g.r.clip_w;
    if (h) *h = g.r.clip_h;
}

void host_renderer_set_clip_rect(int x, int y, int w, int h) {
    g.r.clip_enabled = true;
    g.r.clip_x = x;
    g.r.clip_y = y;
    g.r.clip_w = w;
    g.r.clip_h = h;
}

void host_renderer_clear_clip() { g.r.clip_enabled = false; }

void host_renderer_set_draw_blend(HostBlendMode mode) { g.r.draw_blend = mode; }

void host_renderer_set_draw_color(uint8_t r, uint8_t g_, uint8_t b, uint8_t a) {
    g.r.draw_r = r;
    g.r.draw_g = g_;
    g.r.draw_b = b;
    g.r.draw_a = a;
}

void host_renderer_clear() {
    if (!prepare_renderer()) return;
    bind_current_target();
    glClearColor(g.r.draw_r / 255.0f, g.r.draw_g / 255.0f, g.r.draw_b / 255.0f,
                 g.r.draw_a / 255.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

void host_renderer_fill_rect(const HostRect& dst) {
    if (!prepare_renderer()) return;
    sync_window_size();
    const float in_xy[4][2] = {
        {dst.x, dst.y}, {dst.x + dst.w, dst.y},
        {dst.x, dst.y + dst.h}, {dst.x + dst.w, dst.y + dst.h}};
    float xy[4][2];
    map_quad_points(in_xy, xy);
    const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    Vertex v[6];
    build_quad(xy, uv, v);
    draw_vertices(nullptr, v, 6, nullptr, 0, g.r.draw_blend,
                  g.r.draw_r / 255.0f, g.r.draw_g / 255.0f,
                  g.r.draw_b / 255.0f, g.r.draw_a / 255.0f);
}

void host_renderer_draw_texture(void* tex, const HostRect* src, const HostRect* dst) {
    GlTexture* t = as_texture(tex);
    if (!t || !prepare_renderer()) return;
    sync_window_size();
    const float sx = src ? src->x : 0.0f;
    const float sy = src ? src->y : 0.0f;
    const float sw = src ? src->w : float(t->w);
    const float sh = src ? src->h : float(t->h);
    const float dx = dst ? dst->x : 0.0f;
    const float dy = dst ? dst->y : 0.0f;
    const float dw = dst ? dst->w : float(t->w);
    const float dh = dst ? dst->h : float(t->h);
    const float in_xy[4][2] = {
        {dx, dy}, {dx + dw, dy}, {dx, dy + dh}, {dx + dw, dy + dh}};
    float xy[4][2];
    map_quad_points(in_xy, xy);
    const float u0 = sx / float(t->w), v0 = sy / float(t->h);
    const float u1 = (sx + sw) / float(t->w), v1 = (sy + sh) / float(t->h);
    const float uv[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
    Vertex v[6];
    build_quad(xy, uv, v);
    draw_vertices(t, v, 6, nullptr, 0, t->blend,
                  t->cr / 255.0f, t->cg / 255.0f, t->cb / 255.0f,
                  t->alpha / 255.0f);
}

void host_renderer_draw_texture_affine(void* tex, const HostRect* src,
                                       const HostPoint& origin,
                                       const HostPoint& right,
                                       const HostPoint& down) {
    GlTexture* t = as_texture(tex);
    if (!t || !prepare_renderer()) return;
    sync_window_size();
    const float sx = src ? src->x : 0.0f;
    const float sy = src ? src->y : 0.0f;
    const float sw = src ? src->w : float(t->w);
    const float sh = src ? src->h : float(t->h);
    const float p3x = right.x + down.x - origin.x;
    const float p3y = right.y + down.y - origin.y;
    const float in_xy[4][2] = {
        {origin.x, origin.y}, {right.x, right.y},
        {down.x, down.y}, {p3x, p3y}};
    float xy[4][2];
    map_quad_points(in_xy, xy);
    const float u0 = sx / float(t->w), v0 = sy / float(t->h);
    const float u1 = (sx + sw) / float(t->w), v1 = (sy + sh) / float(t->h);
    const float uv[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
    Vertex v[6];
    build_quad(xy, uv, v);
    draw_vertices(t, v, 6, nullptr, 0, t->blend,
                  t->cr / 255.0f, t->cg / 255.0f, t->cb / 255.0f,
                  t->alpha / 255.0f);
}

void host_renderer_draw_geometry(void* tex, const HostVertex* verts, int nverts,
                                 const int* indices, int nindices) {
    if (!verts || nverts <= 0 || !prepare_renderer()) return;
    sync_window_size();
    GlTexture* t = as_texture(tex);
    std::vector<Vertex> out;
    out.resize(size_t(nverts));
    for (int i = 0; i < nverts; ++i) {
        float x = verts[i].x, y = verts[i].y;
        if (!g.r.target) map_output_point(x, y, &x, &y);
        out[size_t(i)] = Vertex{x, y, verts[i].u, verts[i].v,
                                verts[i].r / 255.0f, verts[i].g / 255.0f,
                                verts[i].b / 255.0f, verts[i].a / 255.0f};
    }
    const float cr = t ? t->cr / 255.0f : 1.0f;
    const float cg = t ? t->cg / 255.0f : 1.0f;
    const float cb = t ? t->cb / 255.0f : 1.0f;
    const float ca = t ? t->alpha / 255.0f : 1.0f;
    std::vector<GLuint> idx;
    const GLuint* idx_ptr = nullptr;
    if (indices && nindices > 0) {
        idx.resize(size_t(nindices));
        for (int i = 0; i < nindices; ++i) idx[size_t(i)] = GLuint(indices[i]);
        idx_ptr = idx.data();
    }
    draw_vertices(t, out.data(), nverts, idx_ptr, nindices,
                  t ? t->blend : g.r.draw_blend, cr, cg, cb, ca);
}

void host_renderer_present() {
    if (g.gl_surface) g.gl_surface->present();
}

bool host_renderer_read_pixels(int* w, int* h, std::vector<uint8_t>* rgba) {
    if (!rgba || !prepare_renderer()) return false;
    bind_current_target();
    const int ow = g.r.target ? g.r.target->w : g.r.out_w;
    const int oh = g.r.target ? g.r.target->h : g.r.out_h;
    if (ow <= 0 || oh <= 0) return false;
    std::vector<uint8_t> raw(size_t(ow) * size_t(oh) * 4u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    rgba->resize(raw.size());
    const size_t row = size_t(ow) * 4u;
    for (int y = 0; y < oh; ++y)
        std::memcpy(rgba->data() + size_t(oh - 1 - y) * row,
                    raw.data() + size_t(y) * row, row);
    if (w) *w = ow;
    if (h) *h = oh;
    return true;
}

bool host_renderer_window_to_render(float wx, float wy, float* rx, float* ry) {
    sync_window_size();
    if (!g.r.logical_w || !g.r.logical_h || g.r.logical_mode == 0) {
        if (rx) *rx = wx;
        if (ry) *ry = wy;
        return true;
    }
    const float ow = float(g.r.out_w), oh = float(g.r.out_h);
    const float sx = ow / float(g.r.logical_w), sy = oh / float(g.r.logical_h);
    float scale_x = sx, scale_y = sy, dx = 0, dy = 0;
    if (g.r.logical_mode == 2) {
        const float s = std::min(sx, sy);
        scale_x = scale_y = s;
        dx = (ow - float(g.r.logical_w) * s) * 0.5f;
        dy = (oh - float(g.r.logical_h) * s) * 0.5f;
    }
    if (rx) *rx = (wx - dx) / (scale_x > 0 ? scale_x : 1.0f);
    if (ry) *ry = (wy - dy) / (scale_y > 0 ? scale_y : 1.0f);
    return true;
}

bool host_renderer_render_to_window(float rx, float ry, float* wx, float* wy) {
    sync_window_size();
    if (!g.r.logical_w || !g.r.logical_h || g.r.logical_mode == 0) {
        if (wx) *wx = rx;
        if (wy) *wy = ry;
        return true;
    }
    const float ow = float(g.r.out_w), oh = float(g.r.out_h);
    const float sx = ow / float(g.r.logical_w), sy = oh / float(g.r.logical_h);
    float scale_x = sx, scale_y = sy, dx = 0, dy = 0;
    if (g.r.logical_mode == 2) {
        const float s = std::min(sx, sy);
        scale_x = scale_y = s;
        dx = (ow - float(g.r.logical_w) * s) * 0.5f;
        dy = (oh - float(g.r.logical_h) * s) * 0.5f;
    }
    if (wx) *wx = dx + rx * scale_x;
    if (wy) *wy = dy + ry * scale_y;
    return true;
}

// ---------------------------------------------------------------------------
// Lifecycle / embedded runner
// ---------------------------------------------------------------------------

bool host_pump() {
    if (!g.active || g.adapter == nullptr) return false;
    if (g.result != HostResult::Continue) return false;
    OhosEngineHost& host = OhosEngineHost::instance();
    if (host.stop_requested() && !g.stop_quit_sent && g.adapter->event) {
        g.stop_quit_sent = true;
        HostEvent ev;
        ev.type = HostEvent::Type::Quit;
        dispatch_event(std::move(ev));
    }
    if (host.consume_resume()) {
        HostEvent ev;
        ev.type = HostEvent::Type::Resume;
        dispatch_event(std::move(ev));
    }
    if (host.paused()) return g.result == HostResult::Continue;
    host.input().tick(rough_tick_count_ms());
    std::vector<HostInputEvent> events = host.input().drain();
    for (const HostInputEvent& in : events) {
        dispatch_input(in);
        if (g.result != HostResult::Continue) break;
    }
    return g.result == HostResult::Continue;
}

void host_request_stop() { OhosEngineHost::instance().request_stop(); }

int run_engine(const EngineAdapter* adapter, const EngineLaunch& launch,
               const std::vector<std::string>& extra_args) {
    if (!adapter) return 1;
    g = HostState{};
    g.adapter = adapter;
    g.active = true;
    g.title = "NimbusVN";

    std::vector<std::string> argv =
        build_engine_argv(adapter->name, launch, adapter->save_dir_flag,
                          adapter->default_args);
    argv.insert(argv.end(), extra_args.begin(), extra_args.end());
    std::vector<char*> cargv;
    cargv.reserve(argv.size());
    for (auto& s : argv) cargv.push_back(s.data());

    HostOptions hopts;
    WindowOptions wopts;
    HostResult rc = HostResult::Continue;
    if (adapter->parse_args)
        rc = adapter->parse_args(static_cast<int>(cargv.size()), cargv.data(), hopts,
                                 wopts);
    if (rc != HostResult::Continue) {
        g.active = false;
        g.adapter = nullptr;
        return rc == HostResult::Failure ? 1 : 0;
    }
    g.host_opts = hopts;
    g.window_opts = wopts;
    if (!wopts.title.empty()) g.title = wopts.title;
    if (wopts.width > 0) g.window_opts.width = wopts.width;
    if (wopts.height > 0) g.window_opts.height = wopts.height;

    g.engine_inited = true;
    rc = adapter->init ? adapter->init() : HostResult::Continue;
    if (rc == HostResult::Continue) {
        if (adapter->run) {
            rc = adapter->run();
        } else {
            OhosEngineHost& host = OhosEngineHost::instance();
            while (rc == HostResult::Continue) {
                if (host.stop_requested()) {
                    rc = HostResult::Success;
                    break;
                }
                if (host.paused()) {
                    usleep(16000);
                    continue;
                }
                host_pump();
                if (g.result != HostResult::Continue) {
                    rc = g.result;
                    break;
                }
                if (host.stop_requested()) {
                    rc = HostResult::Success;
                    break;
                }
                rc = adapter->iterate ? adapter->iterate() : HostResult::Success;
            }
        }
    }
    g.result = rc;
    if (g.engine_inited && adapter->quit) adapter->quit(rc);
    destroy_gl_context();
    g = HostState{};
    return rc == HostResult::Failure ? 1 : 0;
}

} // namespace nimbus::platform
