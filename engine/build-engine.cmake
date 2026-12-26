# Fetches (or takes from the cache), builds and strips Echo's engine.
# Run by engine/CMakeLists.txt with:
#   -DVERSION= -DCOMMIT= -DCACHE_DIR= -DWORK_DIR= [-DCXX_COMPILER=] [-DJOBS=]
# or, to build a checkout that fetch-source.py has already written,
#   -DVERSION= -DSOURCE_DIR= -DWORK_DIR= [...]
# The source is the official git repository at one commit (fetch-source.py).
# C is compiled with $CC, else the system's; Echo itself is C++ only.
# Leaves WORK_DIR/echo-torrent-engine and WORK_DIR/third-party-licenses/.
cmake_minimum_required(VERSION 3.21)

if(SOURCE_DIR)
  set(source "${SOURCE_DIR}")
else()
  set(source "${WORK_DIR}/src")
  file(REMOVE_RECURSE "${source}")
  file(MAKE_DIRECTORY "${WORK_DIR}")
  find_program(PYTHON3 python3 REQUIRED)
  execute_process(COMMAND "${PYTHON3}" -I "${CMAKE_CURRENT_LIST_DIR}/fetch-source.py" --commit "${COMMIT}"
                          --cache "${CACHE_DIR}" --dest "${source}"
                  RESULT_VARIABLE result ERROR_VARIABLE problem)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "Couldn't get the engine's source (Transmission ${VERSION}, commit ${COMMIT}):\n${problem}"
                        "Once fetched it stays in ${CACHE_DIR} and builds offline.")
  endif()
endif()
if(NOT EXISTS "${source}/CMakeLists.txt" OR NOT EXISTS "${source}/REVISION")
  message(FATAL_ERROR "${source} isn't a checkout made by fetch-source.py")
endif()

# libevent is the system's, so that its security fixes arrive with a system
# update and nothing here has to be bumped for them. Every other library of the
# engine's is built in, at the commit Transmission's source records. 2.1.13 is
# the first release with the 2026 fixes (CVE-2026-63379 and the rest).
set(libevent_needed 2.1.13)
find_program(PKG_CONFIG NAMES pkg-config pkgconf REQUIRED)
execute_process(COMMAND "${PKG_CONFIG}" --modversion libevent RESULT_VARIABLE result
                OUTPUT_VARIABLE libevent OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" number "${libevent}")
if(NOT result EQUAL 0 OR number STREQUAL "" OR number VERSION_LESS libevent_needed)
  if(NOT libevent)
    set(libevent "none")
  endif()
  message(FATAL_ERROR "Echo's engine needs the system's libevent ${libevent_needed} or newer, and found: "
                      "${libevent}. Update the system (sudo pacman -Syu libevent), then build Echo again.")
endif()
# Said with a failure, when the system's is from a series not yet tried.
set(hint "")
if(NOT number VERSION_LESS 2.2.0)
  set(hint "\nThe system's libevent is ${libevent}, newer than the 2.1 series this engine was made with. If the "
           "errors above are about libevent, this Echo can't use it yet: update Echo, which may bring a newer "
           "engine, and build again.")
  string(CONCAT hint ${hint})
endif()

set(build "${WORK_DIR}/build")
set(log "${WORK_DIR}/build.log")
file(REMOVE_RECURSE "${build}" "${WORK_DIR}/third-party-licenses")
file(REMOVE "${log}")

function(run what)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
  file(APPEND "${log}" "${output}")
  if(NOT result EQUAL 0)
    string(LENGTH "${output}" length)
    if(length GREATER 8000)
      math(EXPR from "${length} - 8000")
      string(SUBSTRING "${output}" ${from} -1 output)
    endif()
    message(FATAL_ERROR "${output}\nThe engine's ${what} failed; the whole log is ${log}${hint}")
  endif()
endfunction()

# Not the jobserver of the make that runs this.
unset(ENV{MAKEFLAGS})
unset(ENV{MFLAGS})
unset(ENV{MAKELEVEL})
unset(ENV{DESTDIR})
# The revision is the checkout's REVISION, not whatever a CI system says.
unset(ENV{GIT_COMMIT})
unset(ENV{BUILD_VCS_NUMBER})

# The distribution's own flags (makepkg's) first, then the hardening that must
# be there whoever builds it. The daemon reads what strangers send.
set(harden "-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong \
-fstack-clash-protection -fPIE -ffunction-sections -fdata-sections -Wformat -Werror=format-security")
execute_process(COMMAND uname -m OUTPUT_VARIABLE machine OUTPUT_STRIP_TRAILING_WHITESPACE)
if(machine STREQUAL "x86_64")
  string(APPEND harden " -fcf-protection")
endif()

set(generator)
find_program(NINJA ninja)
if(NINJA)
  set(generator -G Ninja)
endif()

set(vendored -DUSE_SYSTEM_EVENT2=ON)
foreach(library DEFLATE DHT MINIUPNPC NATPMP UTP B64 PSL)
  list(APPEND vendored -DUSE_SYSTEM_${library}=OFF)
endforeach()

set(compiler)
if(CXX_COMPILER)
  set(compiler "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
endif()

# Nothing but the daemon. The install prefix is only a path compiled in for data
# files, and names one that Transmission's own packages don't use.
run(configuration ${CMAKE_COMMAND} -S "${source}" -B "${build}" ${generator}
  -DCMAKE_BUILD_TYPE=Release
  ${compiler}
  "-DCMAKE_C_FLAGS=$ENV{CFLAGS} ${harden}"
  "-DCMAKE_CXX_FLAGS=$ENV{CXXFLAGS} ${harden}"
  "-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG"
  "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG"
  "-DCMAKE_EXE_LINKER_FLAGS=$ENV{LDFLAGS} -pie -Wl,-z,relro,-z,now,-z,noexecstack,--gc-sections,--as-needed"
  -DCMAKE_INSTALL_PREFIX=/usr/lib/echo-torrent
  -DBUILD_SHARED_LIBS=OFF
  -DENABLE_DAEMON=ON -DENABLE_GTK=OFF -DENABLE_QT=OFF -DENABLE_MAC=OFF -DENABLE_CLI=OFF
  -DENABLE_UTILS=OFF -DENABLE_TESTS=OFF -DENABLE_NLS=OFF -DENABLE_WERROR=OFF -DENABLE_UTP=ON
  -DINSTALL_WEB=OFF -DINSTALL_DOC=OFF -DINSTALL_LIB=OFF -DREBUILD_WEB=OFF -DRUN_CLANG_TIDY=OFF
  -DWITH_CRYPTO=openssl -DWITH_SYSTEMD=OFF -DWITH_APPINDICATOR=OFF
  ${vendored})
if(NOT JOBS) # CMake's own variable for it
  set(JOBS "$ENV{CMAKE_BUILD_PARALLEL_LEVEL}")
endif()
if(NOT JOBS)
  cmake_host_system_information(RESULT JOBS QUERY NUMBER_OF_LOGICAL_CORES)
endif()
run(build ${CMAKE_COMMAND} --build "${build}" --target transmission-daemon --parallel ${JOBS})

# The notices of what is compiled into the binary.
foreach(library dht fast_float fmt libb64 libdeflate libnatpmp libpsl libutp miniupnp/miniupnpc
                madler-crcany rapidjson small utfcpp wide-integer wildmat)
  file(GLOB notices "${source}/third-party/${library}/LICENSE*" "${source}/third-party/${library}/COPYING*"
                    "${source}/third-party/${library}/license*")
  string(REPLACE "/" "-" flat "${library}")
  foreach(notice ${notices})
    get_filename_component(file "${notice}" NAME)
    if(NOT IS_DIRECTORY "${notice}")
      configure_file("${notice}" "${WORK_DIR}/third-party-licenses/${flat}-${file}" COPYONLY)
    endif()
  endforeach()
endforeach()

set(engine "${WORK_DIR}/echo-torrent-engine")
file(COPY_FILE "${build}/daemon/transmission-daemon" "${engine}.new")
find_program(STRIP strip)
if(STRIP)
  run(strip "${STRIP}" "${engine}.new")
endif()
run("first start" "${engine}.new" -g /nonexistent --version)
file(RENAME "${engine}.new" "${engine}")
file(REMOVE_RECURSE "${WORK_DIR}/src" "${build}")  # a SOURCE_DIR of the caller's stays
