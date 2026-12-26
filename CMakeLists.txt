cmake_minimum_required(VERSION 3.21)
project(echo-torrent LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Echo reads torrent files strangers made: checked libc calls (which need the
# optimiser, so not in a debug build) and the whole GOT read-only from the
# start. -U first, so a distribution's own setting isn't redefined. The engine
# has its flags in engine/build-engine.cmake.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  add_compile_options(-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3)
  add_link_options(LINKER:-z,relro,-z,now)
endif()

find_package(Qt6 6.10 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Test)
qt_standard_project_setup(REQUIRES 6.10)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here. It is also the QML
# module "EchoTorrent", so qmllint knows the singletons' types.
file(GLOB echo_torrent_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM echo_torrent_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
qt_add_library(echo_torrent_core STATIC)
target_sources(echo_torrent_core PRIVATE ${echo_torrent_sources})
target_include_directories(echo_torrent_core PUBLIC src)
target_link_libraries(echo_torrent_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus)
target_compile_options(echo_torrent_core PRIVATE -Wall -Wextra)
qt_add_qml_module(echo_torrent_core URI EchoTorrent VERSION 1.0 OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/EchoTorrent)

# Every file under qml/ is compiled in beside Main.qml, at qrc:/.
file(GLOB_RECURSE echo_torrent_qml CONFIGURE_DEPENDS qml/*)
function(echo_torrent_executable name)
  add_executable(${name} ${ARGN} src/resources.qrc)
  target_link_libraries(${name} PRIVATE echo_torrent_coreplugin echo_torrent_core)
  target_compile_options(${name} PRIVATE -Wall -Wextra)
  qt_add_resources(${name} ${name}_qml PREFIX / BASE qml FILES ${echo_torrent_qml})
endfunction()

echo_torrent_executable(echo-torrent src/main.cpp)

# Each tests/*_tests.cpp is a test binary of its own.
enable_testing()
file(GLOB echo_torrent_tests CONFIGURE_DEPENDS tests/*_tests.cpp)
foreach(source ${echo_torrent_tests})
  get_filename_component(test ${source} NAME_WE)
  echo_torrent_executable(${test} ${source})
  target_link_libraries(${test} PRIVATE Qt6::Test)
  target_compile_definitions(${test} PRIVATE ECHO_APP_BINARY="$<TARGET_FILE:echo-torrent>"
                             ECHO_APP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  add_dependencies(${test} echo-torrent)
  add_test(NAME ${test} COMMAND ${test})
  set_tests_properties(${test} PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endforeach()

file(GLOB_RECURSE echo_torrent_qml_sources CONFIGURE_DEPENDS qml/*.qml)
add_test(NAME no-personal-names COMMAND ${CMAKE_SOURCE_DIR}/tests/no-personal-names.sh)
set_tests_properties(no-personal-names PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME qmllint COMMAND Qt6::qmllint --max-warnings 0 -I ${CMAKE_BINARY_DIR} ${echo_torrent_qml_sources})

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS echo-torrent RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/echo-torrent.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/echo-torrent.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/echo-torrent)
# The helper's user unit, put where systemd looks under ~/.local as under /usr.
# Installing never enables it. Written at install time, when the prefix that
# holds the binary it runs is known. The engine's system unit and what goes with
# it are installed by bin/install-system, never by this.
install(CODE "
  set(ECHO_APP_BINDIR \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
  configure_file(\"${CMAKE_SOURCE_DIR}/share/echo-torrent-prepare.service.in\"
                 \"${CMAKE_BINARY_DIR}/echo-torrent-prepare.service\" @ONLY)
  file(INSTALL \"${CMAKE_BINARY_DIR}/echo-torrent-prepare.service\"
       DESTINATION \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/systemd/user\")
")

# ffprobe is only ever run shut in by bubblewrap (src/movienames.h).
find_program(ECHO_BWRAP bwrap REQUIRED)

# Echo's own torrent engine, and the app's check that it can run.
add_subdirectory(engine)
