glslang = find_program('glslang', 'glslangValidator')
xcb_dep = dependency('xcb')

overlay_shaders = [
  'overlay.frag',
  'overlay.vert'
]
overlay_spv = []
foreach s : ['overlay.frag', 'overlay.vert']
  overlay_spv += custom_target(
    s + '.spv.h', input : s, output : s + '.spv.h',
    depend_files : files('colors.glsl'),
    command : [glslang, '-V', '-x', '-o', '@OUTPUT@', '@INPUT@'])
endforeach

vulkan_layer = shared_library(
    'MangoHud-next',
    files('layer.cpp',
          'presentation_timing.cpp',
          'vulkan.cpp',
          'wayland.cpp',
          'x11.cpp',
          'gl.cpp',
          'gl_hooks.cpp',
          'dlsym.c',
          'real_dlsym.c',
          'elfhacks.c'),
    wayland_ctx_sources,
    overlay_spv,
    wayland_protocols,
    dependencies: [vulkan_dep,
                   vulkan_wsi_deps,
                   dep_x11,
                   xcb_dep,
                   spdlog_dep,
                   vkroots_dep,
                   ipc_dep,
                   dearimgui_dep,
                   dependency('egl'),
                   dependency('wayland-egl'),
                   dependency('wayland-egl-backend'),
                   dependency('gl'),
                   vkbootstrap_dep,
                   dep_vulkan_utility_libraries],
    gnu_symbol_visibility: 'hidden',
    cpp_args: vulkan_wsi_args + ['-DVK_USE_PLATFORM_XCB_KHR'],
    include_directories: inc_common,
    install: true,
    install_dir: libdir_mangohud,
    link_args: [
      '-static-libstdc++',
      '-Wl,--version-script,@0@'.format(join_paths(meson.current_source_dir(), 'mangohud.version')),
      '-Wl,--undefined-version',
    ],
)

conf_data = configuration_data()

conf_data.set('ld_libdir_mangohud_abs', libdir_mangohud)
conf_data.set('ld_libdir_mangohud', ld_libdir_mangohud)
conf_data.set('mangohud_lib_name', 'libMangoHud-next.so')
conf_data.set('mangohud_env', 'MANGOHUD_NEXT')
conf_data.set('cpu_family', host_machine.cpu_family())
conf_data.set('version', '@VCS_TAG@')

configure_file(input : 'mangohud.json.in',
  output : '@0@-next.@1@.json'.format(meson.project_name(), host_machine.cpu_family()),
  configuration : conf_data,
  install : true,
  install_dir : join_paths(get_option('datadir'), 'vulkan', 'implicit_layer.d'),
  install_tag : 'runtime',
)

configured_mangohud_next = configure_file(input : '../../bin/mangohud.in',
  output : 'mangohud-next.vcs.in',
  configuration : conf_data,
)

vcs_tag(input : configured_mangohud_next,
  output : 'mangohud-next',
  command : vcs_tag_command,
  fallback : vcs_tag_fallback,
  install : true,
  install_dir : get_option('bindir'),
  install_tag : 'scripts',
  install_mode : 'rwxr-xr-x',
)
