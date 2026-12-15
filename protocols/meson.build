# Server and client headers and the interface code of each protocol the Wayland session
# speaks. All of it is private to krakenwx-wayland.
wayland_scanner = find_program(
    dependency('wayland-scanner', native: true).get_variable(pkgconfig: 'wayland_scanner'),
    native: true,
)
wl_protocol_dir = dependency('wayland-protocols').get_variable(pkgconfig: 'pkgdatadir')

protocol_xmls = [
    wl_protocol_dir / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
    wl_protocol_dir / 'stable/presentation-time/presentation-time.xml',
    wl_protocol_dir / 'stable/tablet/tablet-v2.xml',
    wl_protocol_dir / 'stable/viewporter/viewporter.xml',
    wl_protocol_dir / 'stable/xdg-shell/xdg-shell.xml',
    wl_protocol_dir / 'staging/alpha-modifier/alpha-modifier-v1.xml',
    wl_protocol_dir / 'staging/commit-timing/commit-timing-v1.xml',
    wl_protocol_dir / 'staging/content-type/content-type-v1.xml',
    wl_protocol_dir / 'staging/cursor-shape/cursor-shape-v1.xml',
    wl_protocol_dir / 'staging/drm-lease/drm-lease-v1.xml',
    wl_protocol_dir / 'staging/ext-background-effect/ext-background-effect-v1.xml',
    wl_protocol_dir / 'staging/ext-data-control/ext-data-control-v1.xml',
    wl_protocol_dir / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
    wl_protocol_dir / 'staging/ext-idle-notify/ext-idle-notify-v1.xml',
    wl_protocol_dir / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
    wl_protocol_dir / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
    wl_protocol_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml',
    wl_protocol_dir / 'staging/ext-workspace/ext-workspace-v1.xml',
    wl_protocol_dir / 'staging/fifo/fifo-v1.xml',
    wl_protocol_dir / 'staging/fractional-scale/fractional-scale-v1.xml',
    wl_protocol_dir / 'staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml',
    wl_protocol_dir / 'staging/security-context/security-context-v1.xml',
    wl_protocol_dir / 'staging/single-pixel-buffer/single-pixel-buffer-v1.xml',
    wl_protocol_dir / 'staging/tearing-control/tearing-control-v1.xml',
    wl_protocol_dir / 'staging/xdg-activation/xdg-activation-v1.xml',
    wl_protocol_dir / 'staging/xwayland-shell/xwayland-shell-v1.xml',
    wl_protocol_dir / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
    wl_protocol_dir / 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml',
    wl_protocol_dir / 'unstable/pointer-constraints/pointer-constraints-unstable-v1.xml',
    wl_protocol_dir / 'unstable/pointer-gestures/pointer-gestures-unstable-v1.xml',
    wl_protocol_dir / 'unstable/primary-selection/primary-selection-unstable-v1.xml',
    wl_protocol_dir / 'unstable/relative-pointer/relative-pointer-unstable-v1.xml',
    wl_protocol_dir / 'unstable/text-input/text-input-unstable-v3.xml',
    wl_protocol_dir / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
    wl_protocol_dir / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml',
    wl_protocol_dir / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
    # Not shipped in wayland-protocols.
    'input-method-unstable-v2.xml',
    'virtual-keyboard-unstable-v1.xml',
    'wlr-foreign-toplevel-management-unstable-v1.xml',
    'wlr-layer-shell-unstable-v1.xml',
    'wlr-screencopy-unstable-v1.xml',
]

protocol_sources = []
foreach xml : protocol_xmls
    name = fs.stem(xml)
    protocol_sources += [
        custom_target(
            name + '-protocol.c',
            input: xml,
            output: '@BASENAME@-protocol.c',
            command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
        ),
        custom_target(
            name + '-protocol.h',
            input: xml,
            output: '@BASENAME@-protocol.h',
            command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
        ),
        custom_target(
            name + '-client-protocol.h',
            input: xml,
            output: '@BASENAME@-client-protocol.h',
            command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
        ),
    ]
endforeach
