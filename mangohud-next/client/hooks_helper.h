#pragma once

#include <array>
#include <cstdarg>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <dlfcn.h>
#include <wayland-client.h>
#include "real_dlsym.h"

using marshal_array_flags_fn = wl_proxy* (*)(wl_proxy*, uint32_t,
                                             const wl_interface*,
                                             uint32_t, uint32_t,
                                             wl_argument*);
using get_interface_fn = const wl_interface* (*)(wl_proxy*);

inline std::mutex wl_interfaces_m;
inline std::unordered_map<std::string, const wl_interface*> wl_interfaces;

inline void wl_marshal_register_interface(const wl_interface* interface) {
    if (interface && interface->name) {
        std::lock_guard lock(wl_interfaces_m);
        wl_interfaces[interface->name] = interface;
    }
}

inline marshal_array_flags_fn wl_marshal_real_array_flags()
{
    static marshal_array_flags_fn real = nullptr;
    if (!real)
        real = reinterpret_cast<marshal_array_flags_fn>(
            real_dlsym(RTLD_NEXT, "wl_proxy_marshal_array_flags"));

    return real;
}

inline bool wl_marshal_is_surface_commit(wl_proxy* proxy, uint32_t opcode)
{
    if (!proxy || opcode != WL_SURFACE_COMMIT)
        return false;

    auto* proxy_class = wl_proxy_get_class(proxy);
    return proxy_class && std::strcmp(proxy_class, wl_surface_interface.name) == 0;
}

inline const wl_interface* wl_marshal_proxy_interface_for(wl_proxy* proxy)
{
    if (!proxy)
        return nullptr;

    static auto* real = reinterpret_cast<get_interface_fn>(
        real_dlsym(RTLD_NEXT, "wl_proxy_get_interface"));
    if (real)
        return real(proxy);

    auto* proxy_class = wl_proxy_get_class(proxy);
    if (!proxy_class)
        return nullptr;

    {
        std::lock_guard lock(wl_interfaces_m);
        auto it = wl_interfaces.find(proxy_class);
        if (it != wl_interfaces.end())
            return it->second;
    }

    static constexpr std::array core_interfaces{
        &wl_display_interface,
        &wl_registry_interface,
        &wl_callback_interface,
        &wl_compositor_interface,
        &wl_shm_pool_interface,
        &wl_shm_interface,
        &wl_buffer_interface,
        &wl_data_offer_interface,
        &wl_data_source_interface,
        &wl_data_device_interface,
        &wl_data_device_manager_interface,
        &wl_shell_interface,
        &wl_shell_surface_interface,
        &wl_surface_interface,
        &wl_seat_interface,
        &wl_pointer_interface,
        &wl_keyboard_interface,
        &wl_touch_interface,
        &wl_output_interface,
        &wl_region_interface,
        &wl_subcompositor_interface,
        &wl_subsurface_interface,
    };

    for (const auto* iface : core_interfaces)
        if (iface && iface->name && std::strcmp(proxy_class, iface->name) == 0)
            return iface;

    return nullptr;
}

inline size_t wl_marshal_arguments_from_va_list(const wl_message* message,
                                                va_list args_in,
                                                wl_argument* args,
                                                size_t max_args)
{
    if (!message || !message->signature || !args)
        return 0;

    const auto* surface = wl_surface_interface.methods;
    if (message == &surface[WL_SURFACE_COMMIT])
        return 0;

    if (message == &surface[WL_SURFACE_ATTACH] && max_args >= 3) {
        args[0].o = reinterpret_cast<wl_object*>(va_arg(args_in, wl_buffer*));
        args[1].i = va_arg(args_in, int);
        args[2].i = va_arg(args_in, int);
        return 3;
    }

    if ((message == &surface[WL_SURFACE_DAMAGE] || message == &surface[WL_SURFACE_DAMAGE_BUFFER]) && max_args >= 4) {
        args[0].i = va_arg(args_in, int);
        args[1].i = va_arg(args_in, int);
        args[2].i = va_arg(args_in, int);
        args[3].i = va_arg(args_in, int);
        return 4;
    }

    if (max_args >= 3 && std::strcmp(message->signature, "ouu") == 0) {
        args[0].o = reinterpret_cast<wl_object*>(va_arg(args_in, void*));
        args[1].u = va_arg(args_in, unsigned int);
        args[2].u = va_arg(args_in, unsigned int);
        return 3;
    }

    size_t count = 0;
    for (const char* sig = message->signature; *sig; sig++) {
        if ((*sig >= '0' && *sig <= '9') || *sig == '?')
            continue;
        if (count == max_args)
            break;

        wl_argument arg{};
        switch (*sig) {
        case 'i':
            arg.i = va_arg(args_in, int);
            break;
        case 'u':
            arg.u = va_arg(args_in, unsigned int);
            break;
        case 'f':
            arg.f = va_arg(args_in, wl_fixed_t);
            break;
        case 's':
            arg.s = va_arg(args_in, const char*);
            break;
        case 'o':
        case 'n':
            arg.o = reinterpret_cast<wl_object*>(va_arg(args_in, void*));
            break;
        case 'a':
            arg.a = va_arg(args_in, wl_array*);
            break;
        case 'h':
            arg.h = va_arg(args_in, int);
            break;
        default:
            break;
        }
        args[count++] = arg;
    }

    return count;
}

using marshal_observer_fn = void (*)(const wl_interface*, uint32_t, wl_proxy*, wl_proxy*, const wl_argument*);

inline wl_proxy* wl_marshal_forward_flags(marshal_array_flags_fn real,
                                          wl_proxy* proxy, uint32_t opcode,
                                          const wl_interface* interface,
                                          uint32_t version, uint32_t flags,
                                          va_list args_in, marshal_observer_fn observer = nullptr)
{
    const wl_message* message = nullptr;
    auto* proxy_interface = wl_marshal_proxy_interface_for(proxy);
    if (proxy_interface && opcode < static_cast<uint32_t>(proxy_interface->method_count))
        message = &proxy_interface->methods[opcode];

    std::array<wl_argument, 20> args;
    auto argc = wl_marshal_arguments_from_va_list(message, args_in, args.data(), args.size());
    auto* result = real(proxy, opcode, interface, version, flags, argc ? args.data() : nullptr);
    if (result)
        wl_marshal_register_interface(interface);
    if (observer)
        observer(proxy_interface, opcode, proxy, result, argc ? args.data() : nullptr);
    return result;
}
