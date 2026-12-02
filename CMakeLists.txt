cmake_minimum_required(VERSION 3.20)
project(lfg-linux VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(PkgConfig REQUIRED)
find_package(Vulkan 1.3 REQUIRED)

pkg_check_modules(PIPEWIRE  REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(LIBPORTAL REQUIRED IMPORTED_TARGET libportal)
pkg_check_modules(GLIB      REQUIRED IMPORTED_TARGET glib-2.0 gio-2.0 gio-unix-2.0 gobject-2.0)
pkg_check_modules(XCB       REQUIRED IMPORTED_TARGET xcb xcb-shape xcb-randr)
pkg_check_modules(DRM       REQUIRED IMPORTED_TARGET libdrm)
pkg_check_modules(WAYLAND   REQUIRED IMPORTED_TARGET wayland-client)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(WAYLAND_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/wayland-gen")
file(MAKE_DIRECTORY "${WAYLAND_GEN_DIR}")

set(LFG_WAYLAND_PROTOCOLS
    xdg-shell
    viewporter
    xdg-output-unstable-v1
    tearing-control-v1
    wlr-layer-shell-unstable-v1
)

set(LFG_WAYLAND_SRCS "")
set(LFG_WAYLAND_HDRS "")
foreach(proto ${LFG_WAYLAND_PROTOCOLS})
    set(xml_file "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/wayland-protocols/${proto}.xml")
    set(hdr_file "${WAYLAND_GEN_DIR}/${proto}-client-protocol.h")
    set(src_file "${WAYLAND_GEN_DIR}/${proto}-protocol.c")
    add_custom_command(
        OUTPUT "${hdr_file}"
        COMMAND "${WAYLAND_SCANNER}" client-header "${xml_file}" "${hdr_file}"
        DEPENDS "${xml_file}"
        COMMENT "Generating ${proto}-client-protocol.h"
    )
    add_custom_command(
        OUTPUT "${src_file}"
        COMMAND "${WAYLAND_SCANNER}" private-code "${xml_file}" "${src_file}"
        DEPENDS "${xml_file}"
        COMMENT "Generating ${proto}-protocol.c"
    )
    list(APPEND LFG_WAYLAND_HDRS "${hdr_file}")
    list(APPEND LFG_WAYLAND_SRCS "${src_file}")
endforeach()

add_library(lfg_wayland_protocols STATIC ${LFG_WAYLAND_SRCS} ${LFG_WAYLAND_HDRS})
target_include_directories(lfg_wayland_protocols PUBLIC "${WAYLAND_GEN_DIR}")
target_link_libraries(lfg_wayland_protocols PUBLIC PkgConfig::WAYLAND)

add_library(lsfg_vk_backend STATIC
    thirdparty/lsfg-vk/common/src/helpers/errors.cpp
    thirdparty/lsfg-vk/common/src/vulkan/buffer.cpp
    thirdparty/lsfg-vk/common/src/vulkan/command_buffer.cpp
    thirdparty/lsfg-vk/common/src/vulkan/descriptor_pool.cpp
    thirdparty/lsfg-vk/common/src/vulkan/descriptor_set.cpp
    thirdparty/lsfg-vk/common/src/vulkan/fence.cpp
    thirdparty/lsfg-vk/common/src/vulkan/image.cpp
    thirdparty/lsfg-vk/common/src/vulkan/sampler.cpp
    thirdparty/lsfg-vk/common/src/vulkan/semaphore.cpp
    thirdparty/lsfg-vk/common/src/vulkan/shader.cpp
    thirdparty/lsfg-vk/common/src/vulkan/timeline_semaphore.cpp
    thirdparty/lsfg-vk/common/src/vulkan/vulkan.cpp
    thirdparty/lsfg-vk/backend/src/extraction/dll_reader.cpp
    thirdparty/lsfg-vk/backend/src/extraction/shader_registry.cpp
    thirdparty/lsfg-vk/backend/src/helpers/limits.cpp
    thirdparty/lsfg-vk/backend/src/helpers/managed_shader.cpp
    thirdparty/lsfg-vk/backend/src/helpers/utils.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/alpha0.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/alpha1.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/beta0.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/beta1.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/delta0.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/delta1.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/gamma0.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/gamma1.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/generate.cpp
    thirdparty/lsfg-vk/backend/src/shaderchains/mipmaps.cpp
)

target_include_directories(lsfg_vk_backend PUBLIC
    thirdparty/lsfg-vk/common/include
    thirdparty/lsfg-vk/backend/src
)

target_link_libraries(lsfg_vk_backend PUBLIC
    Vulkan::Vulkan
    ${CMAKE_DL_LIBS}
)

target_compile_options(lsfg_vk_backend PRIVATE
    -Wno-unused-parameter
    -Wno-missing-field-initializers
    -Wno-unknown-pragmas
)

set(LFG_SOURCES
    src/main.cpp
    src/vulkan_context.cpp
    src/frame_generator.cpp
    src/capture/portal_session.cpp
    src/capture/pipewire_capture.cpp
    src/capture/dmabuf_image_importer.cpp
    src/compute/lsfg_pipeline.cpp
    src/present/overlay_window.cpp
    src/present/control_panel.cpp
    src/present/bitmap_font.cpp
    src/present/system_tray.cpp
    src/present/global_shortcuts.cpp
    src/present/window_tracker.cpp
)

add_executable(lfg ${LFG_SOURCES})

target_include_directories(lfg PRIVATE include)

target_compile_definitions(lfg PRIVATE
    LFG_VERSION_STRING="${PROJECT_VERSION}"
    LFG_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    LFG_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    LFG_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)

target_link_libraries(lfg PRIVATE
    Vulkan::Vulkan
    lsfg_vk_backend
    lfg_wayland_protocols
    PkgConfig::PIPEWIRE
    PkgConfig::LIBPORTAL
    PkgConfig::GLIB
    PkgConfig::XCB
    PkgConfig::DRM
    PkgConfig::WAYLAND
)

target_compile_options(lfg PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

install(TARGETS lfg RUNTIME DESTINATION bin)
install(CODE "execute_process(COMMAND \"${CMAKE_COMMAND}\" -E create_symlink lfg \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/lwfg\")")
install(FILES assets/lfg-linux.desktop DESTINATION share/applications)
install(FILES assets/lfg-linux.png DESTINATION share/icons/hicolor/128x128/apps RENAME lfg-linux.png)
install(FILES assets/lfg-linux-32.png DESTINATION share/icons/hicolor/32x32/apps RENAME lfg-linux.png)
install(FILES assets/lfg-linux.png DESTINATION share/pixmaps RENAME lfg-linux.png)

set(CPACK_PACKAGE_NAME "lwfg")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "LWFG (Linux Windowed Frame Generation) - Lossless Scaling LSFG 3.1 Overlay for Linux")
set(CPACK_PACKAGE_CONTACT "LWFG")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")

set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
set(CPACK_DEBIAN_PACKAGE_SECTION "games")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "LWFG")

set(CPACK_RPM_PACKAGE_AUTOREQ "ON")
set(CPACK_RPM_PACKAGE_AUTOPROV "ON")
set(CPACK_RPM_PACKAGE_ARCHITECTURE "x86_64")
set(CPACK_RPM_PACKAGE_GROUP "Amusements/Games")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
    /usr/share/applications
    /usr/share/icons
    /usr/share/icons/hicolor
    /usr/share/icons/hicolor/32x32
    /usr/share/icons/hicolor/32x32/apps
    /usr/share/icons/hicolor/128x128
    /usr/share/icons/hicolor/128x128/apps
    /usr/share/pixmaps
)

include(CPack)

