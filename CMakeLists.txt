cmake_minimum_required(VERSION 3.24)
project(vellum VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(VELLUM_BUILD_BRIDGE "Build libvellum-gjs native GI bridge" ON)
option(VELLUM_BUILD_TESTS "Build unit tests" ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale)
pkg_check_modules(LIBSYSTEMD IMPORTED_TARGET libsystemd)

add_library(vellum_core STATIC
    src/daemon/config/config.cpp
    src/daemon/io/local_file.cpp
    src/daemon/codec/decoder.cpp
    src/daemon/pool/ring_pool.cpp
    src/daemon/pool/buffer_pool.cpp
    src/daemon/pool/output_manager.cpp
    src/daemon/ipc/server.cpp
    src/daemon/policy/policy.cpp
    src/daemon/policy/power_monitor.cpp
)
target_include_directories(vellum_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(vellum_core PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(vellum_core PUBLIC PkgConfig::FFMPEG)
if(LIBSYSTEMD_FOUND)
    target_link_libraries(vellum_core PUBLIC PkgConfig::LIBSYSTEMD)
    target_compile_definitions(vellum_core PUBLIC VELLUM_HAVE_SYSTEMD=1)
endif()

add_executable(vellumd src/daemon/main.cpp)
target_link_libraries(vellumd PRIVATE vellum_core)
target_compile_options(vellumd PRIVATE -Wall -Wextra -Wpedantic)

add_executable(vellumctl src/cli/main.cpp)
target_include_directories(vellumctl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(vellumctl PRIVATE -Wall -Wextra -Wpedantic)

if(VELLUM_BUILD_BRIDGE)
    add_subdirectory(libvellum-gjs)
endif()

include(GNUInstallDirs)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/systemd/vellumd.service.in
    ${CMAKE_CURRENT_BINARY_DIR}/vellumd.service
    @ONLY
)

if(VELLUM_BUILD_TESTS)
    enable_testing()
    add_executable(test_ring_pool tests/test_ring_pool.cpp src/daemon/pool/ring_pool.cpp)
    target_include_directories(test_ring_pool PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_options(test_ring_pool PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME ring_pool COMMAND test_ring_pool)

    add_executable(test_ipc_sync
        tests/test_ipc_sync.cpp
        src/daemon/pool/ring_pool.cpp
        src/daemon/pool/buffer_pool.cpp
        src/daemon/ipc/server.cpp
        src/daemon/policy/policy.cpp
    )
    target_include_directories(test_ipc_sync PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_options(test_ipc_sync PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME ipc_sync COMMAND test_ipc_sync)

    add_executable(test_decoder tests/test_decoder.cpp)
    target_link_libraries(test_decoder PRIVATE vellum_core)
    target_compile_options(test_decoder PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME decoder COMMAND test_decoder)

    add_executable(test_output_manager tests/test_output_manager.cpp)
    target_link_libraries(test_output_manager PRIVATE vellum_core)
    target_compile_options(test_output_manager PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME output_manager COMMAND test_output_manager)
endif()

install(TARGETS vellumd vellumctl RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vellumd.service
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/systemd/user
)
install(DIRECTORY extension/vellum@local
    DESTINATION ${CMAKE_INSTALL_DATADIR}/gnome-shell/extensions
)
