cmake_minimum_required(VERSION 3.16)
project(better-selector VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)
find_package(nlohmann_json REQUIRED)
option(BS_BUILD_TESTS "Build the unit tests" ON)

set(BS_WARN -Wall -Wextra)

# The xdph picker protocol, Wayland and Hyprland queries, the bindings and the daemon (no GTK).
# Wayland protocols that are not part of libwayland (the XML is in protocols/).
pkg_get_variable(WAYLAND_SCANNER wayland-scanner wayland_scanner)
set(BS_PROTOCOL_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${BS_PROTOCOL_DIR})
set(BS_PROTOCOL_SOURCES)
foreach(protocol ext-foreign-toplevel-list-v1)
  set(xml ${CMAKE_CURRENT_SOURCE_DIR}/protocols/${protocol}.xml)
  add_custom_command(
    OUTPUT ${BS_PROTOCOL_DIR}/${protocol}-client-protocol.h ${BS_PROTOCOL_DIR}/${protocol}-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${BS_PROTOCOL_DIR}/${protocol}-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${BS_PROTOCOL_DIR}/${protocol}-protocol.c
    DEPENDS ${xml} VERBATIM)
  list(APPEND BS_PROTOCOL_SOURCES ${BS_PROTOCOL_DIR}/${protocol}-client-protocol.h
       ${BS_PROTOCOL_DIR}/${protocol}-protocol.c)
endforeach()

add_library(bscore STATIC
  ${BS_PROTOCOL_SOURCES}
  src/core/picker.cpp
  src/core/outputs.cpp
  src/core/toplevels.cpp
  src/core/model.cpp
  src/core/hypr.cpp
  src/core/client.cpp
  src/daemon/daemon.cpp
)
target_include_directories(bscore PUBLIC src/core src/daemon PRIVATE ${BS_PROTOCOL_DIR})
target_link_libraries(bscore PUBLIC PkgConfig::WAYLAND PkgConfig::GIO nlohmann_json::nlohmann_json)
target_compile_options(bscore PRIVATE ${BS_WARN})

add_executable(better-selector
  src/gui/main.cpp
  src/gui/window.cpp
)
target_link_libraries(better-selector PRIVATE bscore PkgConfig::GTK3)
target_compile_definitions(better-selector PRIVATE BS_VERSION="${PROJECT_VERSION}")
target_compile_options(better-selector PRIVATE ${BS_WARN})

if(BS_BUILD_TESTS)
  enable_testing()
  add_executable(bs-tests tests/test_core.cpp)
  target_link_libraries(bs-tests PRIVATE bscore)
  target_compile_options(bs-tests PRIVATE ${BS_WARN})
  add_test(NAME core COMMAND bs-tests)
  # The real daemon and picker between a fake portal and a fake xdph, on a private session bus.
  find_program(DBUS_RUN_SESSION dbus-run-session)
  find_program(PYTHON3 python3)
  if(DBUS_RUN_SESSION AND PYTHON3)
    add_test(NAME integration
      COMMAND ${DBUS_RUN_SESSION} -- ${PYTHON3} -I ${CMAKE_SOURCE_DIR}/tests/integration.py $<TARGET_FILE:better-selector>)
    set_tests_properties(integration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  endif()
endif()

install(TARGETS better-selector RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

configure_file(data/better-selector.service.in better-selector.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/better-selector.service DESTINATION lib/systemd/user)
install(FILES data/config.ini.example DESTINATION ${CMAKE_INSTALL_DATADIR}/better-selector)

install(FILES data/completions/better-selector.bash
  DESTINATION ${CMAKE_INSTALL_DATADIR}/bash-completion/completions RENAME better-selector)
install(FILES data/completions/_better-selector
  DESTINATION ${CMAKE_INSTALL_DATADIR}/zsh/site-functions)
install(FILES data/completions/better-selector.fish
  DESTINATION ${CMAKE_INSTALL_DATADIR}/fish/vendor_completions.d)
