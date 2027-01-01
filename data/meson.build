man1dir = join_paths(get_option('mandir'), 'man1')
datadir = get_option('datadir')
metainfo_file = files('io.github.flightlessmango.mangohud.metainfo.xml')
icon_file = files('io.github.flightlessmango.mangohud.svg')
fs=import('fs')
desktop_conf_data = configuration_data()
desktop_conf_data.set('icon_name', fs.replace_suffix(fs.name(icon_file[0]),''))

# Install icon for metainfo and/or desktop entry
install_data(
  icon_file,
  install_dir: join_paths(datadir, 'icons', 'hicolor', 'scalable', 'apps'),
  install_tag : 'doc',
)

if get_option('mangohudctl')
  configure_file(input : 'mangohudctl.desktop.in',
    output : 'mangohudctl.desktop',
    configuration : desktop_conf_data,
    install : true,
    install_dir : join_paths(get_option('datadir'), 'applications'),
    install_tag : 'mangoapp',
  )
endif

if not get_option('include_doc')
  subdir_done()
endif

# Validate metainfo file
ascli_exe = find_program('appstreamcli', required: get_option('tests'))
if ascli_exe.found()
  test('validate metainfo file',
       ascli_exe,
       args: ['validate',
              '--no-net',
              '--pedantic',
              metainfo_file]
  )
endif

# Install metainfo file
install_data(
  metainfo_file,
  install_dir: join_paths(datadir, 'metainfo'),
  install_tag : 'doc',
)

# Install man pages
install_man(
  files('mangohud.1'),
  install_dir: man1dir,
)

if get_option('mangoapp')
  install_man(
    files('mangoapp.1'),
    install_dir: man1dir,
  )
endif

install_data(
  files('MangoHud.conf'),
  install_dir : join_paths(get_option('datadir'), 'doc', 'mangohud'),
  rename : ['MangoHud.conf.example'],
  install_tag : 'doc',
)

install_data(
  files('presets.conf'),
  install_dir : join_paths(get_option('datadir'), 'doc', 'mangohud'),
  rename : ['presets.conf.example'],
  install_tag : 'doc',
)
