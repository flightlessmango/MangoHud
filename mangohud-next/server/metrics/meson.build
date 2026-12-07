subdir('cpu')
subdir('gpu')

sensor_catalog_lib = static_library('next-sensor-catalog', 'sensor_catalog.cpp',
    dependencies: dependency('threads'),
)

executable('mangohud-next-sensor-list', 'sensor_catalog_cli.cpp',
    link_with: sensor_catalog_lib,
    dependencies: dependency('threads'),
    install: true,
)

sensor_catalog_test = executable('next-sensor-catalog-test', 'sensor_catalog_test.cpp',
    link_with: sensor_catalog_lib,
    dependencies: dependency('threads'),
    cpp_args: ['-UNDEBUG'],
)
test('next-sensor-catalog', sensor_catalog_test)
test('next-frame-benchmark', executable('next-frame-benchmark-test',
    'frame_benchmark_test.cpp', cpp_args: ['-UNDEBUG']))

metrics_lib = static_library(
    'metrics',
    files('exec.cpp',
          'fdinfo.cpp',
          'hwmon.cpp',
          'memory.cpp',
          'metrics.cpp'),
    dependencies: [spdlog_dep,
                  vkbootstrap_dep,
                  dearimgui_dep,
                  implot_dep,
                  vulkan_dep,
                  ipc_dep],
    link_with: [cpu_lib,
                gpu_lib,
                sensor_catalog_lib],
    include_directories: utils_inc
)
