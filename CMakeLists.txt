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

# How this copy is updated, decided when it is built. Empty for a build from
# source: Echo updates itself from signed releases (src/updater.h). A package
# sets the package manager's command here, and then Echo never installs an
# update: it only says that there is one, and this command.
set(ECHO_TORRENT_PACKAGE_UPDATE "" CACHE STRING "For packages: the command that updates them")
if(NOT ECHO_TORRENT_PACKAGE_UPDATE MATCHES "^[A-Za-z0-9 ._+-]*$")
  message(FATAL_ERROR "ECHO_TORRENT_PACKAGE_UPDATE must be a plain command: ${ECHO_TORRENT_PACKAGE_UPDATE}")
endif()
option(BUILD_TESTING "Build Echo's tests" ON)

find_package(Qt6 6.10 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Widgets Test)
qt_standard_project_setup(REQUIRES 6.10)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here. It is also the QML
# module "EchoTorrent", so qmllint knows the singletons' types.
file(GLOB echo_torrent_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM echo_torrent_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
qt_add_library(echo_torrent_core STATIC)
target_sources(echo_torrent_core PRIVATE ${echo_torrent_sources})
target_include_directories(echo_torrent_core PUBLIC src)
target_compile_definitions(echo_torrent_core PRIVATE ECHO_PACKAGE_UPDATE="${ECHO_TORRENT_PACKAGE_UPDATE}")
target_link_libraries(echo_torrent_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus Qt6::Widgets)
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
if(BUILD_TESTING)
enable_testing()
file(GLOB echo_torrent_tests CONFIGURE_DEPENDS tests/*_tests.cpp)
foreach(source ${echo_torrent_tests})
  get_filename_component(test ${source} NAME_WE)
  echo_torrent_executable(${test} ${source})
  target_link_libraries(${test} PRIVATE Qt6::Test)
  target_compile_definitions(${test} PRIVATE ECHO_APP_BINARY="$<TARGET_FILE:echo-torrent>"
                             ECHO_APP_SOURCE_DIR="${CMAKE_SOURCE_DIR}" ECHO_APP_BUILD_DIR="${CMAKE_BINARY_DIR}")
  add_dependencies(${test} echo-torrent)
  add_test(NAME ${test} COMMAND ${test})
  set_tests_properties(${test} PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endforeach()

file(GLOB_RECURSE echo_torrent_qml_sources CONFIGURE_DEPENDS qml/*.qml)
add_test(NAME no-personal-names COMMAND ${CMAKE_SOURCE_DIR}/tests/no-personal-names.sh)
set_tests_properties(no-personal-names PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME qmllint COMMAND Qt6::qmllint --max-warnings 0 -I ${CMAKE_BINARY_DIR} ${echo_torrent_qml_sources})
endif()

# `cmake --install build --prefix ~/.local` puts the app in the launcher; a
# package installs the same files under /usr. Installing starts and enables
# nothing. The engine's system unit and what goes with it are written for one
# user by bin/install-system, never by this.
include(GNUInstallDirs)
install(TARGETS echo-torrent RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/echo-torrent.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/echo-torrent.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE THIRD-PARTY.md DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/echo-torrent)
# The bar widgets, for each user to copy into their bar's folder.
install(DIRECTORY widget/ DESTINATION ${CMAKE_INSTALL_DATADIR}/echo-torrent/widget
        USE_SOURCE_PERMISSIONS
        PATTERN bin EXCLUDE PATTERN sync-core.sh EXCLUDE)
# Takes away what was set up as root, for removing Echo (bin/uninstall, and a
# package's pre_remove).
install(PROGRAMS bin/remove-system DESTINATION lib/echo-torrent)
# The root side's own files, where it has them: its helper, units that are the
# same for every user, and its polkit actions.
if(EXISTS ${CMAKE_SOURCE_DIR}/share/system/echo-lock)
  install(PROGRAMS share/system/echo-lock DESTINATION lib/echo-torrent)
endif()
file(GLOB echo_system_units share/system/*.service share/system/*.timer)
if(echo_system_units)
  install(FILES ${echo_system_units} DESTINATION lib/systemd/system)
endif()
file(GLOB echo_policies share/system/*.policy)
if(echo_policies)
  install(FILES ${echo_policies} DESTINATION ${CMAKE_INSTALL_DATADIR}/polkit-1/actions)
endif()

# The users' units, put where systemd looks: lib/systemd/user under /usr and
# /usr/local, share/systemd/user under ~/.local. Written at install time, when
# the prefix that holds the binary they run is known.
set(echo_user_units echo-torrent-prepare)
if(EXISTS ${CMAKE_SOURCE_DIR}/src/tray.cpp)
  list(APPEND echo_user_units echo-torrent-tray)
endif()
install(CODE "
  set(ECHO_APP_BINDIR \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
  set(units \"${CMAKE_INSTALL_DATADIR}/systemd/user\")
  if(CMAKE_INSTALL_PREFIX MATCHES \"^/usr(/local)?/?$\")
    set(units lib/systemd/user)
  endif()
  foreach(unit ${echo_user_units})
    configure_file(\"${CMAKE_SOURCE_DIR}/share/\${unit}.service.in\" \"${CMAKE_BINARY_DIR}/\${unit}.service\" @ONLY)
    file(INSTALL \"${CMAKE_BINARY_DIR}/\${unit}.service\"
         DESTINATION \"\${CMAKE_INSTALL_PREFIX}/\${units}\")
  endforeach()
")

# ffprobe is only ever run shut in by bubblewrap (src/movienames.h).
find_program(ECHO_BWRAP bwrap REQUIRED)

# Echo's own torrent engine, and the app's check that it can run.
add_subdirectory(engine)
