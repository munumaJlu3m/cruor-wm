project('cruor-wm', 'c',
  version: '0.7.7',
  license: 'MIT',
  default_options: [
    'c_std=c99',
    'warning_level=2',
    'werror=false',
  ],
)

add_project_arguments([
  '-DWLR_USE_UNSTABLE',
  '-D_POSIX_C_SOURCE=200809L',
  '-DCRUOR_VERSION="@0@"'.format(meson.project_version()),
], language: 'c')

wlroots = dependency('wlroots-0.20')
wayland_server = dependency('wayland-server')
wayland_client = dependency('wayland-client')
wayland_protos = dependency('wayland-protocols')
xkbcommon = dependency('xkbcommon')
cairo = dependency('cairo')
pangocairo = dependency('pangocairo')
pixman = dependency('pixman-1')
libdrm = dependency('libdrm')
libinput = dependency('libinput', required: false)
dbus = dependency('dbus-1', required: false)

wayland_scanner = find_program('wayland-scanner')

xdg_shell_xml = files('protocols/xdg-shell.xml')
layer_shell_xml = files('protocols/wlr-layer-shell-unstable-v1.xml')
output_power_xml = files('protocols/wlr-output-power-management-unstable-v1.xml')

xdg_shell_header = custom_target('xdg-shell-client-protocol.h',
  input: xdg_shell_xml,
  output: 'xdg-shell-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_shell_code = custom_target('xdg-shell-protocol.c',
  input: xdg_shell_xml,
  output: 'xdg-shell-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
xdg_shell_server_header = custom_target('xdg-shell-protocol.h',
  input: xdg_shell_xml,
  output: 'xdg-shell-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
layer_shell_server_header = custom_target('wlr-layer-shell-unstable-v1-protocol.h',
  input: layer_shell_xml,
  output: 'wlr-layer-shell-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
layer_shell_client_header = custom_target('wlr-layer-shell-unstable-v1-client-protocol.h',
  input: layer_shell_xml,
  output: 'wlr-layer-shell-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
layer_shell_code = custom_target('wlr-layer-shell-unstable-v1-protocol.c',
  input: layer_shell_xml,
  output: 'wlr-layer-shell-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
output_power_server_header = custom_target('wlr-output-power-management-unstable-v1-protocol.h',
  input: output_power_xml,
  output: 'wlr-output-power-management-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
viewporter_xml = join_paths(wayland_protos.get_variable('pkgdatadir'), 'stable', 'viewporter', 'viewporter.xml')
viewporter_client_header = custom_target('viewporter-client-protocol.h',
  input: viewporter_xml,
  output: 'viewporter-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
viewporter_code = custom_target('viewporter-protocol.c',
  input: viewporter_xml,
  output: 'viewporter-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xwayland_opt = get_option('xwayland')
cc = meson.get_compiler('c')
have_xwayland = false
if xwayland_opt.allowed()
  have_xwayland = cc.has_header('wlr/xwayland/xwayland.h', dependencies: wlroots)
endif

math_dep = cc.find_library('m', required: false)
wm_c_args = []
wm_deps = [wlroots, wayland_server, xkbcommon, pixman, cairo, pangocairo, libdrm, math_dep]
if have_xwayland
  wm_c_args += ['-DHAVE_XWAYLAND=1']
endif
if libinput.found()
  wm_c_args += ['-DHAVE_LIBINPUT=1']
  wm_deps += [libinput]
endif

executable('cruorwm',
  ['src/cruorwm.c', 'src/theme.c', 'src/config.c', xdg_shell_server_header, layer_shell_server_header, output_power_server_header],
  dependencies: wm_deps,
  c_args: wm_c_args,
  install: true,
)

bar_srcs = ['src/cruorbar.c', 'src/theme.c', layer_shell_client_header, layer_shell_code, xdg_shell_header, xdg_shell_code, viewporter_client_header, viewporter_code]
bar_deps = [wayland_client, cairo, pangocairo]
bar_c_args = []
if dbus.found()
  bar_srcs += ['src/cruorbar_sni.c']
  bar_deps += [dbus]
  bar_c_args += ['-DHAVE_DBUS_SNI=1']
endif

executable('cruorbar',
  bar_srcs,
  dependencies: bar_deps,
  c_args: bar_c_args,
  install: true,
)

executable('cruorctl',
  ['src/cruorctl.c'],
  install: true,
)

install_data([
  'themes/dark-wine.conf',
  'themes/dust-rose.conf',
  'themes/iron-rust.conf',
  'themes/burnt-amber.conf',
  'themes/old-brass.conf',
  'themes/dry-moss.conf',
  'themes/dark-pine.conf',
  'themes/sea-glass.conf',
  'themes/cold-mist.conf',
  'themes/storm-slate.conf',
  'themes/deep-cobalt.conf',
  'themes/dark-plum.conf',
  'themes/smoke-mauve.conf',
  'themes/ash-mono.conf',
  'themes/pure-bw.conf',
], install_dir: join_paths(get_option('datadir'), 'cruor-wm', 'themes'))

install_data('fastfetch/logo.txt',
  install_dir: join_paths(get_option('datadir'), 'cruor-wm', 'fastfetch'))

install_data(['bin/cruor-theme', 'bin/cruor-wm-session', 'bin/cruor-browser', 'bin/cruor-wallpaper', 'bin/cruor-settings'],
  install_dir: get_option('bindir'),
  install_mode: 'rwxr-xr-x')

install_symlink('wallpaper',
  pointing_to: 'cruor-wallpaper',
  install_dir: get_option('bindir'))

install_data('data/cruorwm.desktop',
  install_dir: join_paths(get_option('datadir'), 'wayland-sessions'))

install_data([
  'data/cruor-settings.desktop',
  'data/cruor-theme.desktop',
  'data/cruor-wallpaper.desktop',
  'data/cruor-shortcuts.desktop',
], install_dir: join_paths(get_option('datadir'), 'applications'))

install_data([
  'data/icons/cruor-settings.png',
  'data/icons/cruor-theme.png',
  'data/icons/cruor-wallpaper.png',
  'data/icons/cruor-shortcuts.png',
], install_dir: join_paths(get_option('datadir'), 'icons', 'hicolor', '48x48', 'apps'))

install_data('data/cruorwm.conf',
  install_dir: join_paths(get_option('datadir'), 'cruor-wm'))
