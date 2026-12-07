utils_inc = include_directories('.')

utils_lib = static_library(
    'utils',
    files('file_utils.cpp',
          'process_filter.cpp',
          'mesa/os_socket.c',
          'mesa/os_time.c'),
    include_directories: inc_common,
    dependencies: spdlog_dep,
    install: false
)

utils_dep = declare_dependency(
    include_directories: utils_inc,
    link_with: utils_lib
)

if get_option('with_server')
    process_filter_test = executable(
        'mangohud-next-process-filter-test',
        files('process_filter_test.cpp'),
        include_directories: inc_common,
        dependencies: [utils_dep, spdlog_dep],
    )
    test('next-process-filter', process_filter_test)
endif
