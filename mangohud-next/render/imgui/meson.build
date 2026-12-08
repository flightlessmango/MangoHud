subdir('font')

mangohud_imgui = static_library(
    'mangohud_imgui',
    files('imgui_ctx.cpp', 'hud_layout.cpp'),
    dependencies: [dearimgui_dep, spdlog_dep, vkbootstrap_dep, implot_dep],
    include_directories: inc_common
)

hud_layout_test = executable(
    'next-hud-layout-test',
    files('hud_layout_test.cpp'),
    link_with: [mangohud_imgui, font_lib],
    dependencies: [dearimgui_dep, spdlog_dep, vkbootstrap_dep, implot_dep],
    include_directories: inc_common,
    cpp_args: ['-UNDEBUG'],
)
test('next-hud-layout', hud_layout_test)
