project(
  'metrics-exporter',
  'c',
  meson_version : '>= 0.61.0',
  default_options : [
                  'prefix=/usr',
                  'sysconfdir=/etc',
                  'localstatedir=/var',
                  'buildtype=debugoptimized',
  		  'default_library=static',
		  'b_pie=true',
                  'b_lto=true',
                  'c_std=gnu17',
		  'warning_level=2',],
  license : ['GPL-2.0-or-later', 'LGPL-2.1-or-later'],
  version : '0.8',
)

prefixdir = get_option('prefix')
if not prefixdir.startswith('/')
        error('Prefix is not absolute: "@0@"'.format(prefixdir))
endif
bindir = get_option('bindir')
libexecdir = join_paths(prefixdir, get_option('libexecdir'))
sysconfdir = join_paths('/', get_option('sysconfdir'))
datadir = join_paths(prefixdir, get_option('datadir'))
configdir = join_paths(prefixdir, get_option('datadir'), meson.project_name())

cc = meson.get_compiler('c')
pkg = import('pkgconfig')
inc = include_directories(['include', 'lib', 'libsndu'])

add_project_arguments(['-D_GNU_SOURCE=1',
		       '-DXTSTRINGDEFINES',
		       '-D_FORTIFY_SOURCE=2',
                       '-D_FILE_OFFSET_BITS=64',
                       '-D_TIME_BITS=64'], language : 'c')

possible_cc_flags = [
		  '-fstack-protector-strong',
		  '-funwind-tables',
		  '-fasynchronous-unwind-tables',
		  '-fstack-clash-protection',
		  '-Werror=return-type',
		  '-Wbad-function-cast',
                  '-Wformat-security',
		  '-Wmissing-declarations',
		  '-Wmissing-prototypes',
		  '-Wnested-externs',
		  '-Wshadow',
		  '-Wstrict-prototypes',
		  '-Wundef',
		  ]
add_project_arguments(cc.get_supported_arguments(possible_cc_flags), language : 'c')

conf = configuration_data()

libeconf = dependency('libeconf', version : '>=0.7.5')
libsystemd = dependency('libsystemd', version : '>=260')
libsmartcols = dependency('smartcols')
libselinux = dependency('libselinux', required: get_option('selinux'))
if libselinux.found()
  conf.set('WITH_SELINUX', 1)
endif
libnm = dependency('libnm', required: get_option('libnm'))
if libnm.found()
  conf.set('WITH_NETWORK_MANAGER', 1)
endif
librpm = dependency('rpm', required: get_option('librpm'))
if librpm.found()
  conf.set('WITH_LIBRPM', 1)
endif
upower_glib = dependency('upower-glib', required: get_option('upower-glib'))
if upower_glib.found()
  conf.set('WITH_UPOWER_GLIB', 1)
endif
libxml2 = dependency('libxml-2.0', required: get_option('snapper'))
if libxml2.found()
  conf.set('WITH_SNAPPER', 1)
  conf.set('WITH_LIBXML', 1)
endif

libsndu_c = files('libsndu/btrfs-du.c', 'libsndu/btrfs-misc.c',
                  'libsndu/btrfs-quota.c', 'libsndu/snapshot_data.c',
                  'libsndu/snapshot-xml.c', 'libsndu/join_path.c')
libsndu = static_library(
  'sndu',
  libsndu_c,
  include_directories : inc,
  install : false
)

libcommon_c = files('lib/log_msg.c', 'lib/exec_cmd.c', 'lib/read_config.c',
                    'lib/import_file.c')
libcommon = static_library(
  'common',
  libcommon_c,
  include_directories : inc,
  install : false
)

metrics_exporter_c = ['src/metrics-exporter.c',
                      'src/varlink-io.systemd.Metrics.c',
                      'src/metrics-varlink.c', 'src/selinux-metrics.c',
                      'src/network-metrics.c', 'src/packages-metrics.c',
                      'src/upower-metrics.c', 'src/snapper-metrics.c',
                      'src/btrfs-metrics.c']

executable('metrics-exporter',
           metrics_exporter_c,
           include_directories : inc,
	   link_with : [libcommon, libsndu],
           dependencies : [libeconf, libsystemd, libselinux, libnm,
                           librpm, upower_glib, libxml2],
           install : true,
	   install_dir: libexecdir)

executable('sndu',
           sources : ['src/sndu.c'],
           link_with : [libsndu],
           include_directories : inc,
           dependencies : [libeconf, libxml2, libsmartcols],
           install : true,
           install_dir : bindir)

# Generate config.h
conf.set_quoted('VERSION', meson.project_version())
conf.set_quoted('PACKAGE', meson.project_name())
conf.set_quoted('SYSCONFDIR', sysconfdir)
conf.set_quoted('DATADIR', datadir)
conf.set_quoted('CONFIGDIR', configdir)

config_h = configure_file(
  output : 'config.h',
  configuration : conf)

subdir('etc')
subdir('systemd')
subdir('man')

# Unit tests
subdir('tests')
