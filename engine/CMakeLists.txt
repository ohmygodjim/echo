# Echo's own copy of the torrent engine: Transmission's daemon, built from the
# pinned release (version.cmake) and installed as echo-torrent-engine in Echo's
# private library folder, never on PATH. It is built once and kept: it is built
# again only when the pin or the recipe changes, or when it no longer starts
# (a system library it uses was upgraded away).
option(ECHO_TORRENT_ENGINE "Build Echo's torrent engine" ON)

# What the app needs to say why the engine can't run.
target_sources(echo_torrent_core PRIVATE health.cpp health.h)
target_include_directories(echo_torrent_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Where the updater (src/updater.h) finds Echo's releases. Compiled in: the
# installed app never looks in the folder it was built from, which may be gone.
set(ECHO_TORRENT_REMOTE "" CACHE STRING "Another git remote for Echo's updates to come from")
set(remote "${ECHO_TORRENT_REMOTE}")
if(NOT remote)
  set(remote "https://github.com/ohmygodjim/echo.git")
endif()
# A user name or password in the address is never compiled into the app.
string(REGEX REPLACE "^([Hh][Tt][Tt][Pp][Ss]?://)[^/]*@" "\\1" echo_remote "${remote}")
string(REGEX REPLACE "^([A-Za-z][A-Za-z0-9+.-]*://[^/:@]*):[^/]*@" "\\1@" echo_remote "${echo_remote}")
# The public half of the key Echo's releases are signed with, and, in a build
# the updater makes, the key that verified the release it is built from.
set(ECHO_TORRENT_SIGNED_BY "" CACHE STRING "Release key this source was verified with")
set(echo_release_key "")
if(EXISTS ${CMAKE_SOURCE_DIR}/share/echo-release.pub)
  file(STRINGS ${CMAKE_SOURCE_DIR}/share/echo-release.pub echo_release_key LIMIT_COUNT 1)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/share/echo-release.pub)
endif()
target_compile_definitions(echo_torrent_core PRIVATE
  ECHO_UPDATE_REMOTE="${echo_remote}"
  ECHO_RELEASE_KEY="${echo_release_key}" ECHO_SIGNED_BY="${ECHO_TORRENT_SIGNED_BY}")

# The parts that need root, kept with the app so that an update can bring them
# and `echo-torrent update --finish` install them.
install(PROGRAMS ${CMAKE_SOURCE_DIR}/bin/install-system DESTINATION lib/echo-torrent/system/bin)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/share/system/ DESTINATION lib/echo-torrent/system/share/system)

if(NOT ECHO_TORRENT_ENGINE)
  return()
endif()

include(version.cmake)

# Where the fetched git objects are kept. Once the pinned commit is in there,
# the engine builds offline; a package build can point this at its own copy.
if(DEFINED ENV{XDG_CACHE_HOME})
  set(default_cache "$ENV{XDG_CACHE_HOME}/echo-torrent/engine-src")
else()
  set(default_cache "$ENV{HOME}/.cache/echo-torrent/engine-src")
endif()
set(ECHO_TORRENT_ENGINE_CACHE "${default_cache}" CACHE PATH "Folder holding the engine's git objects")

# A package build has no network: it hands over the release's unpacked source
# (checked by the packaging's own sums), and nothing is fetched.
set(ECHO_TORRENT_ENGINE_SOURCE "" CACHE PATH "Unpacked engine source to build instead of fetching it")
set(engine_source)
if(ECHO_TORRENT_ENGINE_SOURCE)
  set(engine_source -DSOURCE_DIR=${ECHO_TORRENT_ENGINE_SOURCE})
endif()

set(engine_binary ${CMAKE_CURRENT_BINARY_DIR}/echo-torrent-engine)

# Runs on every build and costs one process: an engine that can't start is
# removed, so the step below makes it again.
add_custom_target(echo_torrent_engine_usable
  COMMAND ${CMAKE_COMMAND} -DENGINE=${engine_binary} -P ${CMAKE_CURRENT_SOURCE_DIR}/check-engine.cmake
  VERBATIM)

add_custom_command(OUTPUT ${engine_binary}
  COMMAND ${CMAKE_COMMAND}
          -DVERSION=${ENGINE_VERSION} -DCOMMIT=${ENGINE_COMMIT}
          -DCACHE_DIR=${ECHO_TORRENT_ENGINE_CACHE} -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
          -DCXX_COMPILER=${CMAKE_CXX_COMPILER} ${engine_source}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/build-engine.cmake
  DEPENDS version.cmake build-engine.cmake fetch-source.py
  COMMENT "Building Echo's engine (Transmission ${ENGINE_VERSION})"
  USES_TERMINAL
  VERBATIM)
add_custom_target(echo_torrent_engine ALL DEPENDS ${engine_binary})
add_dependencies(echo_torrent_engine echo_torrent_engine_usable)

# "lib" whatever the distribution's LIBDIR: the app looks for it there (health.cpp).
install(PROGRAMS ${engine_binary} DESTINATION lib/echo-torrent)
# Which commit it was built from, for the updater to rebuild it from.
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/echo-torrent-engine.commit "${ENGINE_VERSION} ${ENGINE_COMMIT}\n")
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/echo-torrent-engine.commit DESTINATION lib/echo-torrent)
set(licence_dir ${CMAKE_INSTALL_DATADIR}/licenses/echo-torrent/engine)
install(FILES NOTICE DESTINATION ${licence_dir})
# What the updater builds a newer engine with.
install(FILES build-engine.cmake fetch-source.py version.cmake NOTICE DESTINATION lib/echo-torrent/recipe)
# Whose signature a new release may carry (fetch-source.py).
install(DIRECTORY keys DESTINATION lib/echo-torrent/recipe)
install(DIRECTORY licenses/ DESTINATION ${licence_dir})
install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/third-party-licenses/ DESTINATION ${licence_dir}/third-party)

# The engine itself, over its RPC, on 127.0.0.1 in a scratch folder.
find_program(PYTHON3 python3)
if(PYTHON3 AND BUILD_TESTING)
  add_test(NAME engine_binary_tests
    COMMAND ${PYTHON3} -I ${CMAKE_SOURCE_DIR}/tests/bundle/engine_test.py
            ${engine_binary} ${ENGINE_VERSION} ${CMAKE_SOURCE_DIR}/tests/system)
  set_tests_properties(engine_binary_tests PROPERTIES TIMEOUT 120)
  add_test(NAME engine_recipe_tests COMMAND ${PYTHON3} -I ${CMAKE_SOURCE_DIR}/tests/bundle/recipe_test.py
    ${CMAKE_CURRENT_SOURCE_DIR}/build-engine.cmake)
  set_tests_properties(engine_recipe_tests PROPERTIES TIMEOUT 120)
  add_test(NAME fetch_source_tests COMMAND ${PYTHON3} -I ${CMAKE_SOURCE_DIR}/tests/bundle/fetch_test.py)
  set_tests_properties(fetch_source_tests PROPERTIES TIMEOUT 300)
endif()
