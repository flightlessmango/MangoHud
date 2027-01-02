#include <EGL/egl.h>
#define EGL_EGLEXT_PROTOTYPES
#include <EGL/eglext.h>
#include <wayland-egl-backend.h>
#include <wayland-egl.h>
#include <dlfcn.h>
#include <pthread.h>
#include <array>
#include <cstdarg>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <optional>
#include <utility>
#include "elfhacks.h"
#include "real_dlsym.h"
#include "gl.h"
#include "hooks_helper.h"
#include "mesa/os_time.h"
#include <GL/glx.h>
#include <GL/glxext.h>
#include "wayland.h"
#include "x11.h"
#include "frame_limiter.h"
#include "wayland_color.h"
#include "../server/common/helpers.hpp"

std::unique_ptr<OverlayGL> overlay;
std::shared_ptr<IPCClient> ipc;
static std::unique_ptr<Wayland> wayland;
static std::unique_ptr<X11> x11;

struct GLXWindowInfo {
    std::pair<Display*, GLXWindow> key;
    Window window;
};

static Collection<GLXWindowInfo> glx_windows;

struct EGLWindowInfo {
    wl_egl_window* window;
    wl_surface* surface;
};

static Collection<EGLWindowInfo> wl_egl_windows;

struct EGLDisplayInfo {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    std::mutex m;
    std::pair<void*, EGLenum> native;
    Collection<CtxRes> contexts;
    std::optional<int64_t> render_minor;
    std::optional<bool> zink;

    bool is_zink() {
        std::lock_guard lock(m);
        if (!zink) {
            static const auto driver_name = reinterpret_cast<PFNEGLGETDISPLAYDRIVERNAMEPROC>(
                eglGetProcAddress("eglGetDisplayDriverName"));
            const char* extensions = eglQueryString(dpy, EGL_EXTENSIONS);
            const char* driver = driver_name && extensions && std::strstr(extensions, "EGL_MESA_query_driver")
                ? driver_name(dpy) : nullptr;
            zink = driver && std::strcmp(driver, "zink") == 0;
        }
        return *zink;
    }

    int64_t renderer() {
        std::lock_guard lock(m);
        if (!render_minor)
            render_minor = EGL::renderer(dpy);
        return *render_minor;
    }
};

static Collection<EGLDisplayInfo> egl_displays;

static void observe_color_request(const wl_interface* iface, uint32_t opcode,
                                  wl_proxy* proxy, wl_proxy* result, const wl_argument* args) {
    if (!iface || opcode >= static_cast<uint32_t>(iface->method_count))
        return;
    if (iface == &wl_surface_interface || std::strcmp(iface->name, "wl_surface") == 0) {
        if (opcode == WL_SURFACE_COMMIT)
            wayland_color_tracker.commit(proxy);
        else if (opcode == WL_SURFACE_DESTROY)
            wayland_color_tracker.forget(proxy);
        return;
    }

    const std::string_view name = iface->name;
    if (name.starts_with("wp_color_") || name.starts_with("wp_image_description"))
        wayland_color_tracker.observe(name, iface->methods[opcode].name, proxy, result, args);
}

static void limit_fps() {
    if (!ipc)
        return;

    thread_local frameLimiter limiter;
    const float fps = ipc->fps_limit.load(std::memory_order_relaxed);
    const int64_t interval = fps > 0 ? static_cast<int64_t>(1'000'000'000.0 / fps) : 0;
    limiter.limit(interval);
}

static wl_surface* get_wl_egl_surface(wl_egl_window* window, bool known_wayland) {
    if (!window)
        return nullptr;

    if (auto tracked = wl_egl_windows.fetch(&EGLWindowInfo::window, window))
        return tracked->surface;

    if (!known_wayland)
        return nullptr;

    if (window->version == WL_EGL_WINDOW_VERSION)
        return window->surface;

    return reinterpret_cast<wl_surface*>(window->version);
}

static std::shared_ptr<EGLDisplayInfo> get_egl_display(EGLDisplay dpy) {
    return egl_displays.fetch_or_add(&EGLDisplayInfo::dpy, dpy);
}

std::shared_ptr<CtxRes> EGL::ctx() {
    const auto context = eglGetCurrentContext();
    if (context == EGL_NO_CONTEXT)
        return {};

    auto display = get_egl_display(eglGetCurrentDisplay());
    return display->contexts.fetch_or_add(&CtxRes::egl_context, context);
}

static void add_egl_display(EGLDisplay dpy, void* native_display, EGLenum platform = 0) {
    if (dpy == EGL_NO_DISPLAY)
        return;

    auto display = get_egl_display(dpy);
    std::lock_guard lock(display->m);
    display->native = {native_display, platform};
}

static void reset_wayland() {
    if (!wayland)
        return;

    wayland.reset();
}

static void update_egl_renderer(const std::shared_ptr<EGLDisplayInfo>& display) {
    if (!ipc)
        ipc = std::make_shared<IPCClient>(Backend::EGL);
    ipc->render_minor.store(display->renderer(), std::memory_order_relaxed);
}

static void register_egl_surface(EGLDisplay dpy, EGLSurface surf, void* native_window, bool platform_window = false) {
    if (surf == EGL_NO_SURFACE || !native_window)
        return;

    const auto display = get_egl_display(dpy);
    if (display->is_zink())
        return;
    auto [native_display, platform] = snapshot(display->native, display->m);
    if (platform == EGL_PLATFORM_X11_KHR) {
        auto window = platform_window ? *static_cast<Window*>(native_window)
                                     : static_cast<Window>(reinterpret_cast<uintptr_t>(native_window));
        if (!ipc) ipc = std::make_shared<IPCClient>(Backend::EGL);
        if (!x11) x11 = std::make_unique<X11>(ipc);
        auto* xdpy = static_cast<Display*>(native_display);
        x11->set_window(window, xdpy ? DisplayString(xdpy) : nullptr);
        return;
    }
    // Legacy eglGetDisplay does not identify its platform. Only trust tracked windows there.
    auto* wl_surface = get_wl_egl_surface(static_cast<wl_egl_window*>(native_window), platform == EGL_PLATFORM_WAYLAND_KHR);
    auto* wl_dpy = static_cast<wl_display*>(native_display);
    if (!wl_surface || !wl_dpy)
        return;

    update_egl_renderer(display);
    if (!wayland) {
        auto info = ipc->get_client_info();
        info.engineName = "OpenGL";
        ipc->set_client_info(std::move(info));
        wayland = std::make_unique<Wayland>(ipc);
    }
    wayland->add_surface(surf, wl_surface, wl_dpy);
    ipc->start(4);
}

static void mangohud(Display *dpy = nullptr, GLXDrawable drawable = 0) {
    std::shared_ptr<CtxRes> ctx;
    if (dpy && glXGetCurrentDisplay() == dpy && glXGetCurrentDrawable() == drawable) {
        ctx = GLX::ctx();
        if (ctx && ctx->zink)
            return;
    }
    auto api = dpy ? Backend::GLX : Backend::EGL;
    if (!ipc)
        ipc = std::make_shared<IPCClient>(api);
    if (dpy) {
        if (ctx)
            ipc->render_minor.store(*ctx->render_minor, std::memory_order_relaxed);
        ipc->hdr_status.store(HDR::State::Unknown, std::memory_order_relaxed);
    }
    if (dpy && drawable) {
        if (!x11) x11 = std::make_unique<X11>(ipc);
        auto wrapped = glx_windows.fetch(&GLXWindowInfo::key, std::pair{dpy, drawable});
        x11->set_window(wrapped ? wrapped->window : drawable, DisplayString(dpy));
    }
    if (ipc->layer_output()) {
        auto info = ipc->get_client_info();
        info.engineName = "OpenGL";
        ipc->set_client_info(std::move(info));
        ipc->start(4);
        ipc->add_to_queue(os_time_get_nano());
        return;
    }
    if (!overlay) overlay = std::make_unique<OverlayGL>(ipc);
    overlay->ipc->add_to_queue(os_time_get_nano());
    if (!dpy)
        ctx = EGL::ctx();
    overlay->draw(ctx.get());
}

static void present_egl(EGLDisplay dpy, EGLSurface surf) {
    auto display = get_egl_display(dpy);
    if (display->is_zink())
        return;
    update_egl_renderer(display);
    if (wayland && !ipc->inject_output()) {
        ipc->hdr_status.store(wayland_color_tracker.status(wayland->native_surface(surf)), std::memory_order_relaxed);
        ipc->add_to_queue(os_time_get_nano());
        if (wayland->ensure_overlay(surf))
            return;
    }
    mangohud();
}

EXPORT_C_(EGLBoolean)eglSwapBuffers(EGLDisplay dpy, EGLSurface surf) {
    static EGLBoolean (*real_eglSwapBuffers)(EGLDisplay, EGLSurface) = nullptr;
    if (!real_eglSwapBuffers)
        real_eglSwapBuffers = (decltype(real_eglSwapBuffers)) real_dlsym(RTLD_NEXT, "eglSwapBuffers");

    if (IPCClient::should_disable())
        return real_eglSwapBuffers(dpy, surf);

    if (dpy != EGL_NO_DISPLAY && surf != EGL_NO_SURFACE)
        present_egl(dpy, surf);

    if (dpy != EGL_NO_DISPLAY && surf != EGL_NO_SURFACE)
        limit_fps();
    return real_eglSwapBuffers(dpy, surf);
}

EXPORT_C_(EGLDisplay) eglGetPlatformDisplay(EGLenum platform, void* native_display, const EGLAttrib* attrib_list) {
    static EGLDisplay (*real_eglGetPlatformDisplay)(EGLenum, void*, const EGLAttrib*) = nullptr;
    if (!real_eglGetPlatformDisplay)
        real_eglGetPlatformDisplay = (decltype(real_eglGetPlatformDisplay)) real_dlsym(RTLD_NEXT, "eglGetPlatformDisplay");

    if (IPCClient::should_disable())
        return real_eglGetPlatformDisplay(platform, native_display, attrib_list);

    EGLDisplay dpy = real_eglGetPlatformDisplay(platform, native_display, attrib_list);
    add_egl_display(dpy, native_display, platform);

    return dpy;
}

EXPORT_C_(EGLDisplay) eglGetPlatformDisplayEXT(EGLenum platform, void* native_display, const EGLint* attrib_list) {
    static EGLDisplay (*real_eglGetPlatformDisplayEXT)(EGLenum, void*, const EGLint*) = nullptr;
    if (!real_eglGetPlatformDisplayEXT) {
        real_eglGetPlatformDisplayEXT = (decltype(real_eglGetPlatformDisplayEXT)) real_dlsym(RTLD_NEXT, "eglGetPlatformDisplayEXT");
        // EGL extensions need not be exported symbols (notably with GLVND).
        // XWayland obtains this entry point through eglGetProcAddress.
        if (!real_eglGetPlatformDisplayEXT) {
            auto get_proc = reinterpret_cast<decltype(&eglGetProcAddress)>(
                real_dlsym(RTLD_NEXT, "eglGetProcAddress"));
            if (get_proc)
                real_eglGetPlatformDisplayEXT = reinterpret_cast<decltype(real_eglGetPlatformDisplayEXT)>(
                    get_proc("eglGetPlatformDisplayEXT"));
        }
    }
    if (!real_eglGetPlatformDisplayEXT)
        return EGL_NO_DISPLAY;

    if (IPCClient::should_disable())
        return real_eglGetPlatformDisplayEXT(platform, native_display, attrib_list);

    EGLDisplay dpy = real_eglGetPlatformDisplayEXT(platform, native_display, attrib_list);
    add_egl_display(dpy, native_display, platform);

    return dpy;
}

EXPORT_C_(EGLDisplay) eglGetDisplay(EGLNativeDisplayType native_display) {
    static EGLDisplay (*real_eglGetDisplay)(EGLNativeDisplayType) = nullptr;
    if (!real_eglGetDisplay)
        real_eglGetDisplay = (decltype(real_eglGetDisplay)) real_dlsym(RTLD_NEXT, "eglGetDisplay");

    if (IPCClient::should_disable())
        return real_eglGetDisplay(native_display);

    EGLDisplay dpy = real_eglGetDisplay(native_display);
    EGLenum platform = 0;
    if (const char* name = std::getenv("EGL_PLATFORM")) {
        if (std::strcmp(name, "wayland") == 0) platform = EGL_PLATFORM_WAYLAND_KHR;
        if (std::strcmp(name, "x11") == 0) platform = EGL_PLATFORM_X11_KHR;
    }
    add_egl_display(dpy, reinterpret_cast<void*>(native_display), platform);

    return dpy;
}

EXPORT_C_(EGLSurface) eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config,
                                             EGLNativeWindowType native_window,
                                             const EGLint* attrib_list) {
    static EGLSurface (*real_eglCreateWindowSurface)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint*) = nullptr;
    if (!real_eglCreateWindowSurface)
        real_eglCreateWindowSurface = (decltype(real_eglCreateWindowSurface)) real_dlsym(RTLD_NEXT, "eglCreateWindowSurface");

    if (IPCClient::should_disable())
        return real_eglCreateWindowSurface(dpy, config, native_window, attrib_list);

    EGLSurface surf = real_eglCreateWindowSurface(dpy, config, native_window, attrib_list);
    register_egl_surface(dpy, surf, reinterpret_cast<void*>(native_window));

    return surf;
}

EXPORT_C_(EGLSurface) eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig config,
                                                     void* native_window,
                                                     const EGLAttrib* attrib_list) {
    static EGLSurface (*real_eglCreatePlatformWindowSurface)(EGLDisplay, EGLConfig, void*, const EGLAttrib*) = nullptr;
    if (!real_eglCreatePlatformWindowSurface)
        real_eglCreatePlatformWindowSurface =
            (decltype(real_eglCreatePlatformWindowSurface)) real_dlsym(RTLD_NEXT, "eglCreatePlatformWindowSurface");

    if (IPCClient::should_disable())
        return real_eglCreatePlatformWindowSurface
            ? real_eglCreatePlatformWindowSurface(dpy, config, native_window, attrib_list)
            : EGL_NO_SURFACE;

    EGLSurface surf = real_eglCreatePlatformWindowSurface
        ? real_eglCreatePlatformWindowSurface(dpy, config, native_window, attrib_list)
        : EGL_NO_SURFACE;
    register_egl_surface(dpy, surf, native_window, true);

    return surf;
}

EXPORT_C_(EGLSurface) eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig config,
                                                        void* native_window,
                                                        const EGLint* attrib_list) {
    static EGLSurface (*real_eglCreatePlatformWindowSurfaceEXT)(EGLDisplay, EGLConfig, void*, const EGLint*) = nullptr;
    if (!real_eglCreatePlatformWindowSurfaceEXT)
        real_eglCreatePlatformWindowSurfaceEXT =
            (decltype(real_eglCreatePlatformWindowSurfaceEXT)) real_dlsym(RTLD_NEXT, "eglCreatePlatformWindowSurfaceEXT");

    if (IPCClient::should_disable())
        return real_eglCreatePlatformWindowSurfaceEXT
            ? real_eglCreatePlatformWindowSurfaceEXT(dpy, config, native_window, attrib_list)
            : EGL_NO_SURFACE;

    EGLSurface surf = real_eglCreatePlatformWindowSurfaceEXT
        ? real_eglCreatePlatformWindowSurfaceEXT(dpy, config, native_window, attrib_list)
        : EGL_NO_SURFACE;
    register_egl_surface(dpy, surf, native_window, true);

    return surf;
}

EXPORT_C_(EGLBoolean) eglDestroyContext(EGLDisplay dpy, EGLContext context) {
    static auto real = reinterpret_cast<decltype(&eglDestroyContext)>(real_dlsym(RTLD_NEXT, "eglDestroyContext"));
    const auto result = real(dpy, context);
    if (result && !IPCClient::should_disable()) {
        if (auto display = egl_displays.fetch(&EGLDisplayInfo::dpy, dpy))
            display->contexts.remove(&CtxRes::egl_context, context);
    }
    return result;
}

EXPORT_C_(EGLBoolean) eglDestroySurface(EGLDisplay dpy, EGLSurface surf) {
    static EGLBoolean (*real_eglDestroySurface)(EGLDisplay, EGLSurface) = nullptr;
    if (!real_eglDestroySurface)
        real_eglDestroySurface = (decltype(real_eglDestroySurface)) real_dlsym(RTLD_NEXT, "eglDestroySurface");

    if (IPCClient::should_disable())
        return real_eglDestroySurface(dpy, surf);

    if (wayland)
        wayland->destroy_surface(surf);

    return real_eglDestroySurface(dpy, surf);
}

EXPORT_C_(EGLBoolean) eglTerminate(EGLDisplay dpy) {
    static EGLBoolean (*real_eglTerminate)(EGLDisplay) = nullptr;
    if (!real_eglTerminate)
        real_eglTerminate = (decltype(real_eglTerminate)) real_dlsym(RTLD_NEXT, "eglTerminate");

    if (IPCClient::should_disable())
        return real_eglTerminate(dpy);

    if (auto display = egl_displays.fetch(&EGLDisplayInfo::dpy, dpy)) {
        display->contexts.clear();
        std::lock_guard lock(display->m);
        display->render_minor.reset();
        display->zink.reset();
    }
    reset_wayland();

    return real_eglTerminate(dpy);
}

EXPORT_C_(wl_egl_window*) wl_egl_window_create(wl_surface* surface, int width, int height) {
    static wl_egl_window* (*real_wl_egl_window_create)(wl_surface*, int, int) = nullptr;
    if (!real_wl_egl_window_create)
        real_wl_egl_window_create = (decltype(real_wl_egl_window_create)) real_dlsym(RTLD_NEXT, "wl_egl_window_create");

    if (IPCClient::should_disable())
        return real_wl_egl_window_create(surface, width, height);

    auto* window = real_wl_egl_window_create(surface, width, height);

    if (window && surface) {
        wl_egl_windows.remove(&EGLWindowInfo::window, window);
        wl_egl_windows.add(EGLWindowInfo{window, surface});
    }

    return window;
}

EXPORT_C_(void) wl_egl_window_destroy(wl_egl_window* window) {
    static void (*real_wl_egl_window_destroy)(wl_egl_window*) = nullptr;
    if (!real_wl_egl_window_destroy)
        real_wl_egl_window_destroy = (decltype(real_wl_egl_window_destroy)) real_dlsym(RTLD_NEXT, "wl_egl_window_destroy");

    if (IPCClient::should_disable())
        return real_wl_egl_window_destroy(window);

    wl_egl_windows.remove(&EGLWindowInfo::window, window);
    reset_wayland();
    real_wl_egl_window_destroy(window);
}

EXPORT_C_(void) wl_display_disconnect(wl_display* display) {
    static void (*real_wl_display_disconnect)(wl_display*) = nullptr;
    if (!real_wl_display_disconnect)
        real_wl_display_disconnect = (decltype(real_wl_display_disconnect)) real_dlsym(RTLD_NEXT, "wl_display_disconnect");

    if (IPCClient::should_disable())
        return real_wl_display_disconnect(display);

    reset_wayland();
    wayland_color_tracker.clear();
    real_wl_display_disconnect(display);
}

EXPORT_C_(EGLBoolean) eglSwapBuffersWithDamageKHR(EGLDisplay dpy, EGLSurface surf, const EGLint* rects, EGLint n_rects) {
    static EGLBoolean (*real_eglSwapBuffersWithDamageKHR)(EGLDisplay, EGLSurface, const EGLint*, EGLint) = nullptr;
    if (!real_eglSwapBuffersWithDamageKHR) {
        real_eglSwapBuffersWithDamageKHR =
            (decltype(real_eglSwapBuffersWithDamageKHR))
            real_dlsym(RTLD_NEXT, "eglSwapBuffersWithDamageKHR");
    }

    if (IPCClient::should_disable())
        return real_eglSwapBuffersWithDamageKHR
            ? real_eglSwapBuffersWithDamageKHR(dpy, surf, rects, n_rects)
            : EGL_FALSE;

    if (dpy != EGL_NO_DISPLAY && surf != EGL_NO_SURFACE)
        if (eglGetCurrentContext() != EGL_NO_CONTEXT)
            present_egl(dpy, surf);

    if (dpy != EGL_NO_DISPLAY && surf != EGL_NO_SURFACE && eglGetCurrentContext() != EGL_NO_CONTEXT)
        limit_fps();
    return real_eglSwapBuffersWithDamageKHR
        ? real_eglSwapBuffersWithDamageKHR(dpy, surf, rects, n_rects)
        : EGL_FALSE;
}

EXPORT_C_(EGLBoolean) eglSwapBuffersWithDamageEXT(EGLDisplay dpy, EGLSurface surf, const EGLint* rects, EGLint n_rects) {
    static EGLBoolean (*real_eglSwapBuffersWithDamageEXT)(EGLDisplay, EGLSurface, const EGLint*, EGLint) = nullptr;
    if (!real_eglSwapBuffersWithDamageEXT) {
        real_eglSwapBuffersWithDamageEXT =
            (decltype(real_eglSwapBuffersWithDamageEXT))
            real_dlsym(RTLD_NEXT, "eglSwapBuffersWithDamageEXT");
    }

    if (IPCClient::should_disable())
        return real_eglSwapBuffersWithDamageEXT
            ? real_eglSwapBuffersWithDamageEXT(dpy, surf, rects, n_rects)
            : EGL_FALSE;

    if (dpy != EGL_NO_DISPLAY && surf != EGL_NO_SURFACE)
        if (eglGetCurrentContext() != EGL_NO_CONTEXT)
            present_egl(dpy, surf);

    if (dpy != EGL_NO_DISPLAY && surf != EGL_NO_SURFACE && eglGetCurrentContext() != EGL_NO_CONTEXT)
        limit_fps();
    return real_eglSwapBuffersWithDamageEXT
        ? real_eglSwapBuffersWithDamageEXT(dpy, surf, rects, n_rects)
        : EGL_FALSE;
}

EXPORT_C_(GLXWindow) glXCreateWindow(Display* dpy, GLXFBConfig config, Window window, const int* attribs) {
    static auto real = reinterpret_cast<decltype(&glXCreateWindow)>(real_dlsym(RTLD_NEXT, "glXCreateWindow"));
    if (IPCClient::should_disable())
        return real(dpy, config, window, attribs);
    auto drawable = real(dpy, config, window, attribs);
    if (drawable) {
        auto key = std::pair{dpy, drawable};
        glx_windows.remove(&GLXWindowInfo::key, key);
        glx_windows.add(GLXWindowInfo{key, window});
    }
    return drawable;
}

EXPORT_C_(void) glXDestroyContext(Display* dpy, GLXContext context) {
    static auto real = reinterpret_cast<decltype(&glXDestroyContext)>(real_dlsym(RTLD_NEXT, "glXDestroyContext"));
    if (!IPCClient::should_disable())
        GLX::contexts.remove(&CtxRes::glx_context, context);
    real(dpy, context);
}

EXPORT_C_(void) glXDestroyWindow(Display* dpy, GLXWindow window) {
    static auto real = reinterpret_cast<decltype(&glXDestroyWindow)>(real_dlsym(RTLD_NEXT, "glXDestroyWindow"));
    if (!IPCClient::should_disable())
        glx_windows.remove(&GLXWindowInfo::key, std::pair{dpy, window});
    real(dpy, window);
}

EXPORT_C_(void) glXSwapBuffers(Display* dpy, GLXDrawable drawable) {
    static void (*real_glXSwapBuffers)(Display*, GLXDrawable) = nullptr;
    if (!real_glXSwapBuffers)
        real_glXSwapBuffers = (void (*)(Display*, GLXDrawable))real_dlsym(RTLD_NEXT, "glXSwapBuffers");

    if (IPCClient::should_disable() || !dpy || drawable == 0)
        return real_glXSwapBuffers(dpy, drawable);

    mangohud(dpy, drawable);
    limit_fps();

    return real_glXSwapBuffers(dpy, drawable);
}

extern "C" int64_t glXSwapBuffersMscOML(Display *dpy, GLXDrawable drawable, int64_t target_msc, int64_t divisor, int64_t remainder);
EXPORT_C_(int64_t) glXSwapBuffersMscOML(Display *dpy, GLXDrawable drawable, int64_t target_msc, int64_t divisor, int64_t remainder) {
    static int64_t (*real_glXSwapBuffersMscOML)(Display*, GLXDrawable, int64_t, int64_t, int64_t) = nullptr;
    if (!real_glXSwapBuffersMscOML)
        real_glXSwapBuffersMscOML = (int64_t (*)(Display*, GLXDrawable, int64_t, int64_t, int64_t))real_dlsym(RTLD_NEXT, "glXSwapBuffersMscOML");

    if (IPCClient::should_disable())
        return real_glXSwapBuffersMscOML(dpy, drawable, target_msc, divisor, remainder);

    mangohud(dpy, drawable);
    limit_fps();

    return real_glXSwapBuffersMscOML(dpy, drawable, target_msc, divisor, remainder);
}

struct func_ptr {
    const char* name;
    void* ptr;
};

EXPORT_C_(__eglMustCastToProperFunctionPointerType) eglGetProcAddress(const char* procName);
EXPORT_C_(wl_proxy*) wl_proxy_marshal_flags(wl_proxy* proxy, uint32_t opcode,
                                            const wl_interface* interface,
                                            uint32_t version, uint32_t flags, ...);
EXPORT_C_(wl_proxy*) wl_proxy_marshal_array_flags(wl_proxy* proxy, uint32_t opcode,
                                                  const wl_interface* interface,
                                                  uint32_t version, uint32_t flags,
                                                  wl_argument* args);

static const auto name_to_funcptr_map = std::array{
#define ADD_HOOK(fn) func_ptr{ #fn, (void*)fn }
    ADD_HOOK(eglGetProcAddress),
    ADD_HOOK(eglSwapBuffers),
    ADD_HOOK(glXSwapBuffers),
    ADD_HOOK(glXCreateWindow),
    ADD_HOOK(glXDestroyWindow),
    ADD_HOOK(glXDestroyContext),
    ADD_HOOK(glXGetProcAddress),
    ADD_HOOK(glXGetProcAddressARB),
    ADD_HOOK(glXSwapBuffersMscOML),
    ADD_HOOK(eglSwapBuffersWithDamageKHR),
    ADD_HOOK(eglSwapBuffersWithDamageEXT),
    ADD_HOOK(eglGetPlatformDisplay),
    ADD_HOOK(eglGetPlatformDisplayEXT),
    ADD_HOOK(eglGetDisplay),
    ADD_HOOK(eglCreateWindowSurface),
    ADD_HOOK(eglCreatePlatformWindowSurface),
    ADD_HOOK(eglCreatePlatformWindowSurfaceEXT),
    ADD_HOOK(eglDestroyContext),
    ADD_HOOK(eglDestroySurface),
    ADD_HOOK(eglTerminate),
    ADD_HOOK(wl_egl_window_create),
    ADD_HOOK(wl_egl_window_destroy),
    ADD_HOOK(wl_display_disconnect),
    ADD_HOOK(wl_proxy_marshal_flags),
    ADD_HOOK(wl_proxy_marshal_array_flags),
#undef ADD_HOOK
};

static void* find_hook(const char* name)
{
    for (const auto& f : name_to_funcptr_map)
        if (std::strcmp(name, f.name) == 0)
            return IPCClient::should_disable() ? nullptr : f.ptr;

    return nullptr;
}

EXPORT_C_(__GLXextFuncPtr) glXGetProcAddress(const GLubyte* name) {
    if (std::strncmp(reinterpret_cast<const char*>(name), "glX", 3) == 0)
        if (auto* hook = find_hook(reinterpret_cast<const char*>(name)))
            return reinterpret_cast<__GLXextFuncPtr>(hook);
    static auto real = reinterpret_cast<decltype(&glXGetProcAddress)>(real_dlsym(RTLD_NEXT, "glXGetProcAddress"));
    return real(name);
}

EXPORT_C_(__GLXextFuncPtr) glXGetProcAddressARB(const GLubyte* name) {
    if (std::strncmp(reinterpret_cast<const char*>(name), "glX", 3) == 0)
        if (auto* hook = find_hook(reinterpret_cast<const char*>(name)))
            return reinterpret_cast<__GLXextFuncPtr>(hook);
    static auto real = reinterpret_cast<decltype(&glXGetProcAddressARB)>(real_dlsym(RTLD_NEXT, "glXGetProcAddressARB"));
    return real(name);
}

EXPORT_C_(wl_proxy*) wl_proxy_marshal_flags(wl_proxy* proxy, uint32_t opcode,
                                            const wl_interface* interface,
                                            uint32_t version, uint32_t flags, ...)
{
    auto* real = wl_marshal_real_array_flags();
    if (!real)
        return nullptr;

    if (!IPCClient::should_disable() && wl_marshal_is_surface_commit(proxy, opcode) && wayland)
        wayland->request_commit_presentation_feedback(proxy);

    va_list args_in;
    va_start(args_in, flags);
    auto* result = wl_marshal_forward_flags(real, proxy, opcode, interface,
                                            version, flags, args_in, IPCClient::should_disable() ? nullptr : observe_color_request);
    va_end(args_in);

    return result;
}

EXPORT_C_(wl_proxy*) wl_proxy_marshal_array_flags(wl_proxy* proxy, uint32_t opcode,
                                                  const wl_interface* interface,
                                                  uint32_t version, uint32_t flags,
                                                  wl_argument* args)
{
    auto* real = wl_marshal_real_array_flags();

    if (IPCClient::should_disable())
        return real ? real(proxy, opcode, interface, version, flags, args) : nullptr;

    if (wl_marshal_is_surface_commit(proxy, opcode) && wayland)
        wayland->request_commit_presentation_feedback(proxy);

    const auto* proxy_interface = wl_marshal_proxy_interface_for(proxy);
    auto* result = real ? real(proxy, opcode, interface, version, flags, args) : nullptr;
    if (result)
        wl_marshal_register_interface(interface);
    observe_color_request(proxy_interface, opcode, proxy, result, args);
    return result;
}

EXPORT_C_(__eglMustCastToProperFunctionPointerType) eglGetProcAddress(const char* procName)
{
    static __eglMustCastToProperFunctionPointerType (*real_eglGetProcAddress)(const char*) = nullptr;
    if (!real_eglGetProcAddress)
        real_eglGetProcAddress =
            (decltype(real_eglGetProcAddress)) real_dlsym(RTLD_NEXT, "eglGetProcAddress");

    auto real_func = real_eglGetProcAddress ? real_eglGetProcAddress(procName) : nullptr;
    if (real_func) {
        auto* func = find_hook(procName);
        if (func)
            return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(func);
    }

    return real_func;
}

extern "C" void* mangohud_find_dlsym_ptr(const char* symbol)
{
    return find_hook(symbol);
}
