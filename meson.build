project('lscode', 'cpp',
  version : '0.4.2',
  license : 'MIT',
  meson_version : '>=1.0',
  default_options : ['cpp_std=c++20', 'warning_level=2', 'buildtype=debugoptimized'])

lmdb = dependency('lmdb')
jsoncpp = dependency('jsoncpp')
xxhash = dependency('libxxhash')
threads = dependency('threads')

conf = configuration_data()
conf.set_quoted('LSCODE_VERSION', meson.project_version())
conf.set_quoted('LSCODE_LIBEXECDIR', get_option('prefix') / 'lib' / 'lscode')
configure_file(output : 'lscode_config.h', configuration : conf)

inc = include_directories('src', '.')

# Спільне для сервера й індексатора (SPEC 13.2, DR-57).
common = static_library('lscode-common',
  'src/common/paths.cpp',
  'src/common/fs.cpp',
  'src/common/text.cpp',
  'src/common/tools.cpp',
  'src/common/status.cpp',
  'src/common/project.cpp',
  'src/common/snapshot.cpp',
  'src/common/store.cpp',
  'src/common/symbol.cpp',
  include_directories : inc,
  dependencies : [lmdb, jsoncpp, xxhash])
common_dep = declare_dependency(link_with : common, include_directories : inc,
  dependencies : [lmdb, jsoncpp, xxhash, threads])

# Сервер: /usr/bin/lscode.
executable('lscode',
  'src/server/main.cpp',
  'src/server/jsonrpc.cpp',
  'src/server/server.cpp',
  'src/server/navigation.cpp',
  'src/server/completion.cpp',
  dependencies : [common_dep],
  install : true)

# Індексатор: /usr/lib/lscode/lscode-index — його запускає сервер.
indexer_src = files(
  'src/indexer/indexer.cpp',
  'src/indexer/import.cpp',
  'src/indexer/decoder.cpp',
  'src/indexer/cxx.cpp',
  'src/indexer/rust.cpp',
  'src/indexer/words.cpp',
  'src/indexer/docs.cpp',
  'src/indexer/dump.cpp',
)
executable('lscode-index', 'src/indexer/main.cpp', indexer_src,
  dependencies : [common_dep],
  install : true,
  install_dir : get_option('prefix') / 'lib' / 'lscode')

install_data('data/prompt.md', install_dir : get_option('datadir') / 'lscode')

test_exe = executable('lscode-tests', 'tests/tests.cpp', indexer_src,
  dependencies : [common_dep])
test('unit', test_exe, workdir : meson.current_source_dir())
