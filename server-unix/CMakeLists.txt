cmake_minimum_required(VERSION 3.16)
project(tachyon-server-unix LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TACHYON_ENABLE_X11 "Build Linux X11 screen capture and input backend" ON)
option(TACHYON_ENABLE_TLS "Build OpenSSL VeNCrypt 0.2 TLS support" ON)
option(TACHYON_ENABLE_ATSPI "Build Linux AT-SPI2 UI tree provider" ON)
option(TACHYON_ENABLE_WAYLAND "Build Linux Wayland PipeWire/Portal backend" ON)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBVNCSERVER REQUIRED libvncserver)
pkg_check_modules(SODIUM REQUIRED libsodium)

set(TACHYON_COMMON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common")

add_library(tachyon_proto STATIC
    "${TACHYON_COMMON_DIR}/ExtChannel.cpp"
    "${TACHYON_COMMON_DIR}/AgentProto.cpp"
    "${TACHYON_COMMON_DIR}/FileManProto.cpp"
    "${TACHYON_COMMON_DIR}/MiniJson.cpp"
)
target_include_directories(tachyon_proto PUBLIC "${TACHYON_COMMON_DIR}")
target_compile_options(tachyon_proto PRIVATE -Wall -Wextra -Wpedantic)

set(SERVER_SOURCES
    src/main.cpp
    src/ExtBridge.cpp
    src/PosixShell.cpp
    src/PosixFileMan.cpp
    src/PosixAgentServer.cpp
    src/PosixClipboard.cpp
)

set(SERVER_LIBS
    tachyon_proto
    Threads::Threads
    ${LIBVNCSERVER_LIBRARIES}
    ${SODIUM_LIBRARIES}
)

set(SERVER_INCLUDES
    ${LIBVNCSERVER_INCLUDE_DIRS}
    ${SODIUM_INCLUDE_DIRS}
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TACHYON_COMMON_DIR}"
)

set(SERVER_LINK_DIRS
    ${LIBVNCSERVER_LIBRARY_DIRS}
    ${SODIUM_LIBRARY_DIRS}
)

set(SERVER_CFLAGS
    ${LIBVNCSERVER_CFLAGS_OTHER}
    ${SODIUM_CFLAGS_OTHER}
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TACHYON_ENABLE_X11)
    pkg_check_modules(X11 x11)
    pkg_check_modules(XTST xtst)
    pkg_check_modules(XEXT xext)
    if(X11_FOUND AND XTST_FOUND AND XEXT_FOUND)
        message(STATUS "X11 backend enabled (X11 + XTest + Xext)")
        list(APPEND SERVER_SOURCES src/LinuxX11Backend.cpp)
        list(APPEND SERVER_LIBS ${X11_LIBRARIES} ${XTST_LIBRARIES} ${XEXT_LIBRARIES})
        list(APPEND SERVER_INCLUDES ${X11_INCLUDE_DIRS} ${XTST_INCLUDE_DIRS} ${XEXT_INCLUDE_DIRS})
        list(APPEND SERVER_LINK_DIRS ${X11_LIBRARY_DIRS} ${XTST_LIBRARY_DIRS} ${XEXT_LIBRARY_DIRS})
        list(APPEND SERVER_CFLAGS ${X11_CFLAGS_OTHER} ${XTST_CFLAGS_OTHER} ${XEXT_CFLAGS_OTHER})
        add_compile_definitions(TACHYON_HAS_X11=1)
    else()
        message(WARNING "X11/XTest/Xext not found; building headless-only server")
    endif()
endif()

if(TACHYON_ENABLE_TLS)
    pkg_check_modules(OPENSSL openssl)
    if(OPENSSL_FOUND)
        message(STATUS "OpenSSL VeNCrypt TLS enabled")
        list(APPEND SERVER_SOURCES src/OpenSslTls.cpp)
        list(APPEND SERVER_LIBS ${OPENSSL_LIBRARIES})
        list(APPEND SERVER_INCLUDES ${OPENSSL_INCLUDE_DIRS})
        list(APPEND SERVER_LINK_DIRS ${OPENSSL_LIBRARY_DIRS})
        list(APPEND SERVER_CFLAGS ${OPENSSL_CFLAGS_OTHER})
        add_compile_definitions(TACHYON_HAS_OPENSSL=1)
    else()
        message(WARNING "OpenSSL not found; building without VeNCrypt TLS support")
    endif()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TACHYON_ENABLE_ATSPI)
    pkg_check_modules(ATSPI atspi-2 gobject-2.0)
    if(ATSPI_FOUND)
        message(STATUS "AT-SPI2 UI tree provider enabled")
        list(APPEND SERVER_SOURCES src/LinuxAtSpiUiTree.cpp)
        list(APPEND SERVER_LIBS ${ATSPI_LIBRARIES})
        list(APPEND SERVER_INCLUDES ${ATSPI_INCLUDE_DIRS})
        list(APPEND SERVER_LINK_DIRS ${ATSPI_LIBRARY_DIRS})
        list(APPEND SERVER_CFLAGS ${ATSPI_CFLAGS_OTHER})
        add_compile_definitions(TACHYON_HAS_ATSPI=1)
    else()
        message(WARNING "atspi-2 not found; building without UI tree provider")
    endif()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TACHYON_ENABLE_WAYLAND)
    pkg_check_modules(WAYLAND_PORTAL libpipewire-0.3 gio-2.0 gio-unix-2.0)
    if(WAYLAND_PORTAL_FOUND)
        message(STATUS "Wayland PipeWire/Portal backend enabled")
        list(APPEND SERVER_SOURCES src/WaylandPortalBackend.cpp)
        list(APPEND SERVER_LIBS ${WAYLAND_PORTAL_LIBRARIES})
        list(APPEND SERVER_INCLUDES ${WAYLAND_PORTAL_INCLUDE_DIRS})
        list(APPEND SERVER_LINK_DIRS ${WAYLAND_PORTAL_LIBRARY_DIRS})
        list(APPEND SERVER_CFLAGS ${WAYLAND_PORTAL_CFLAGS_OTHER})
        add_compile_definitions(TACHYON_HAS_WAYLAND=1)
    else()
        message(WARNING "libpipewire-0.3/gio-2.0 not found; building without Wayland backend")
    endif()
endif()

add_executable(tachyon-server-unix ${SERVER_SOURCES})
target_include_directories(tachyon-server-unix PRIVATE ${SERVER_INCLUDES})
target_link_directories(tachyon-server-unix PRIVATE ${SERVER_LINK_DIRS})
target_link_libraries(tachyon-server-unix PRIVATE ${SERVER_LIBS})
target_compile_options(tachyon-server-unix PRIVATE ${SERVER_CFLAGS} -Wall -Wextra)

install(TARGETS tachyon-server-unix RUNTIME DESTINATION bin)

enable_testing()
add_executable(tachyon-unix-core-test
    tests/unix_core_test.cpp
    src/PosixShell.cpp
    src/PosixFileMan.cpp
    src/PosixAgentServer.cpp
    src/PosixClipboard.cpp
    $<$<BOOL:${OPENSSL_FOUND}>:src/OpenSslTls.cpp>
)
target_include_directories(tachyon-unix-core-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TACHYON_COMMON_DIR}"
    ${SODIUM_INCLUDE_DIRS}
    ${OPENSSL_INCLUDE_DIRS}
)
target_link_directories(tachyon-unix-core-test PRIVATE
    ${SODIUM_LIBRARY_DIRS}
    ${OPENSSL_LIBRARY_DIRS}
)
target_link_libraries(tachyon-unix-core-test PRIVATE
    tachyon_proto
    Threads::Threads
    ${SODIUM_LIBRARIES}
    ${OPENSSL_LIBRARIES}
)
add_test(NAME unix_core_test COMMAND tachyon-unix-core-test)
