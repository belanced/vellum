include(GNUInstallDirs)

pkg_check_modules(BRIDGE_DEPS REQUIRED IMPORTED_TARGET
    gobject-2.0
    gio-unix-2.0
    egl
    libdrm
    mutter-cogl-18
    mutter-clutter-18
)

set(MUTTER_LIBDIR "/usr/lib/x86_64-linux-gnu/mutter-18")

add_library(vellum-gjs SHARED
    vellum_bridge.c
)
target_include_directories(vellum-gjs PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(vellum-gjs PUBLIC PkgConfig::BRIDGE_DEPS)
target_compile_definitions(vellum-gjs PRIVATE HAVE_EGL=1)
target_compile_options(vellum-gjs PRIVATE -Wall -Wextra)
set_target_properties(vellum-gjs PROPERTIES
    BUILD_RPATH "${MUTTER_LIBDIR}"
    INSTALL_RPATH "${MUTTER_LIBDIR}"
)

install(TARGETS vellum-gjs LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})

find_program(G_IR_SCANNER g-ir-scanner)
find_program(G_IR_COMPILER g-ir-compiler)

if(G_IR_SCANNER AND G_IR_COMPILER)
    set(GIR_FILE ${CMAKE_CURRENT_BINARY_DIR}/VellumBridge-0.1.gir)
    set(TYPELIB_FILE ${CMAKE_CURRENT_BINARY_DIR}/VellumBridge-0.1.typelib)

    add_custom_command(
        OUTPUT ${GIR_FILE}
        COMMAND ${G_IR_SCANNER}
            --namespace=VellumBridge
            --nsversion=0.1
            --identifier-prefix=Vellum
            --symbol-prefix=vellum
            --library=vellum-gjs
            --library-path=${CMAKE_CURRENT_BINARY_DIR}
            --library-path=${MUTTER_LIBDIR}
            --add-include-path=${MUTTER_LIBDIR}
            --include=GObject-2.0
            --include=Gio-2.0
            --include=Cogl-18
            --include=Clutter-18
            --pkg=gobject-2.0
            --pkg=gio-unix-2.0
            --pkg=mutter-cogl-18
            --pkg=mutter-clutter-18
            -DHAVE_EGL=1
            -I${CMAKE_CURRENT_SOURCE_DIR}
            -I${CMAKE_SOURCE_DIR}/include
            --output=${GIR_FILE}
            ${CMAKE_CURRENT_SOURCE_DIR}/vellum_bridge.h
            ${CMAKE_CURRENT_SOURCE_DIR}/vellum_bridge.c
        DEPENDS vellum-gjs vellum_bridge.h vellum_bridge.c
        COMMENT "Generating VellumBridge-0.1.gir"
    )

    add_custom_command(
        OUTPUT ${TYPELIB_FILE}
        COMMAND ${G_IR_COMPILER}
            --includedir=${MUTTER_LIBDIR}
            --output=${TYPELIB_FILE}
            ${GIR_FILE}
        DEPENDS ${GIR_FILE}
        COMMENT "Compiling VellumBridge-0.1.typelib"
    )

    add_custom_target(vellum_bridge_typelib ALL DEPENDS ${TYPELIB_FILE})

    install(FILES ${TYPELIB_FILE} DESTINATION ${CMAKE_INSTALL_LIBDIR}/girepository-1.0)
    install(FILES ${GIR_FILE} DESTINATION ${CMAKE_INSTALL_DATADIR}/gir-1.0)
endif()
