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

process_info_test = executable(
    'next-process-info-test',
    files('process_info_test.cpp', 'process_info.cpp'),
    dependencies: [sdbus_dep],
    include_directories: utils_inc,
    cpp_args: ['-UNDEBUG'],
)
test('next-process-info', process_info_test)

metrics_lib = static_library(
    'metrics',
    files('exec.cpp',
          'fdinfo.cpp',
          'hwmon.cpp',
          'memory.cpp',
          'metrics.cpp',
          'process_info.cpp'),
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

missing_values_test = executable(
    'next-missing-values-test',
    files('metrics_missing_values_test.cpp', 'memory.cpp', '../config.cpp', '../common/helpers.cpp', '../icon_lookup.cpp'),
    link_with: [sensor_catalog_lib],
    dependencies: [spdlog_dep, dearimgui_dep, dependency('yaml-cpp'), sdbus_dep, dependency('threads')],
    include_directories: [inc_common, utils_inc],
    cpp_args: ['-UNDEBUG'],
)
test('next-missing-values', missing_values_test)
