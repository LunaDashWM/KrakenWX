project(
    'krakenwx',
    'c',
    'cpp',
    version: '0.1.0',
    license: 'GPL-3.0-only',
    meson_version: '>=1.1.0',
    default_options: [
        'c_std=c11',
        'cpp_std=c++20',
        'warning_level=3',
        # Linked into LunaDash, which gets full LTO from static libraries.
        'default_library=static',
        'b_staticpic=true',
    ],
)

build_wayland = get_option('wayland')
build_x11 = get_option('x11')
if not build_wayland and not build_x11
    error('Enable the wayland option, the x11 option or both.')
endif

fs = import('fs')
python = find_program('python3', native: true)
public_include = include_directories('include')
private_include = include_directories('src')

threads_dep = dependency('threads')
libdrm_dep = dependency('libdrm')
gbm_dep = dependency('gbm')
pixman_dep = dependency('pixman-1')
egl_dep = dependency('egl')
glesv2_dep = dependency('glesv2')
vulkan_dep = dependency('vulkan')
shaderc_dep = dependency('shaderc')
xkbcommon_dep = dependency('xkbcommon')
# The X window-management protocol, shared by XWayland and the X11 session.
xproto_deps = [
    dependency('xcb'),
    dependency('xcb-dri3'),
    dependency('xcb-present'),
    dependency('xcb-xfixes'),
    libdrm_dep,
]

subdir('src/render/shaders')
if build_wayland
    subdir('protocols')
endif
subdir('src')
