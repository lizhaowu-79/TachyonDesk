cmake_minimum_required(VERSION 3.16)
project(tachyon-server-unix LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TACHYON_ENABLE_X11 "Build Linux X11 screen capture and input backend" ON)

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
target_include_directories(tachyon_proto PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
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
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
    ${LIBVNCSERVER_INCLUDE_DIRS}
    ${SODIUM_INCLUDE_DIRS}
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
)
target_include_directories(tachyon-unix-core-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
    ${SODIUM_INCLUDE_DIRS}
)
target_link_directories(tachyon-unix-core-test PRIVATE ${SODIUM_LIBRARY_DIRS})
target_link_libraries(tachyon-unix-core-test PRIVATE
    tachyon_proto
    Threads::Threads
    ${SODIUM_LIBRARIES}
)
add_test(NAME unix_core_test COMMAND tachyon-unix-core-test)
