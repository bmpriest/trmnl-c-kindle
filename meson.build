project('trmnl_c_display', 'cpp', version: 'v1.0.0', default_options: ['cpp_std=c++17'], meson_version: '>=1.1')

gtk_dep = dependency('gtk+-2.0')
gio_dep = dependency('gio-2.0')
glib_dep_native = dependency('glib-2.0', native: true)
gio_dep_native = dependency('gio-2.0', native: true)

add_project_arguments('-Wno-deprecated-declarations', language: 'cpp')

app_sources = files(
    './src/main.cpp',
    './src/trmnl_core.cpp'
)

test_sources = files(
    './tests/trmnl_core_test.cpp',
    './src/trmnl_core.cpp'
)

include_dirs = include_directories(
  './src/include/'
)

executable('trmnl_c_kindle', app_sources,
  include_directories: include_dirs,
  dependencies: [gtk_dep, gio_dep],
  cpp_args: '-static-libstdc++',
  link_args: '-static-libstdc++')

trmnl_core_test = executable('trmnl_core_test', test_sources,
  include_directories: include_dirs,
  dependencies: [glib_dep_native, gio_dep_native],
  native: true)

test('trmnl_core', trmnl_core_test)
