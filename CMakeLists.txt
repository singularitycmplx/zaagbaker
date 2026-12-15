cmake_minimum_required(VERSION 3.20)
project(zaagbaker_linux LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(WIN32)
  set(ZAAGBAKER_USER_PATHS_SOURCE src/ui/user_paths_windows.cpp)
else()
  set(ZAAGBAKER_USER_PATHS_SOURCE src/ui/user_paths_linux.cpp)
endif()

# The Steinberg VST3 SDK is not vendored. Locate a checkout, first match wins:
#   1. -DVST3SDK_DIR=... on the cmake command line
#   2. the VST3SDK_DIR environment variable
#   3. VST3SDK_DIR=... in .env beside this file (untracked; see .env.example)
set(VST3SDK_DIR "" CACHE PATH "VST3 SDK checkout")

# Reads NAME=value from .env into NAME, unless NAME is already set or defined in the environment.
set(ZAAGBAKER_ENV_FILE "${CMAKE_CURRENT_SOURCE_DIR}/.env")
function(zaagbaker_setting name)
  set(value "${${name}}")
  if(NOT value AND DEFINED ENV{${name}})
    set(value "$ENV{${name}}")
  endif()
  if(NOT value AND EXISTS "${ZAAGBAKER_ENV_FILE}")
    file(STRINGS "${ZAAGBAKER_ENV_FILE}" lines)
    foreach(line IN LISTS lines)
      if(line MATCHES "^[ \t]*${name}[ \t]*=[ \t]*\"?([^\"]*[^\" \t])\"?[ \t]*$")
        set(value "${CMAKE_MATCH_1}")
      endif()
    endforeach()
  endif()
  set(${name} "${value}" PARENT_SCOPE)
endfunction()
zaagbaker_setting(VST3SDK_DIR)

if(NOT VST3SDK_DIR)
  message(FATAL_ERROR "VST3 SDK location not set. Set VST3SDK_DIR in the environment, in ${ZAAGBAKER_ENV_FILE} (see .env.example), or pass -DVST3SDK_DIR=/path/to/vst3sdk")
endif()
if(NOT EXISTS "${VST3SDK_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "VST3 SDK not found at ${VST3SDK_DIR}. Check VST3SDK_DIR.")
endif()

set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VSTGUI_EDITOR_VIEW OFF CACHE BOOL "" FORCE)

if(WIN32)
  option(ZAAGBAKER_STATIC_DEPS "Link Windows Cairo and curl dependencies statically" OFF)
  if(ZAAGBAKER_STATIC_DEPS)
    if(NOT VCPKG_TARGET_TRIPLET MATCHES "-static$")
      message(FATAL_ERROR "ZAAGBAKER_STATIC_DEPS requires a static vcpkg triplet")
    endif()
    set(SMTG_USE_STATIC_CRT ON CACHE BOOL "" FORCE)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
endif()

# Optional preset data (not part of this repository). Without it the instrument builds with an
# empty factory library, and the tests and tools that need preset data are left out.
set(ZAAGBAKER_PRESETS_DIR "" CACHE PATH "Folder holding factory-library/, presets_generated.h and golden/")
zaagbaker_setting(ZAAGBAKER_PRESETS_DIR)
set(ZAAGBAKER_HAVE_PRESETS OFF)
if(ZAAGBAKER_PRESETS_DIR)
  foreach(required factory-library presets_generated.h golden)
    if(NOT EXISTS "${ZAAGBAKER_PRESETS_DIR}/${required}")
      message(FATAL_ERROR "ZAAGBAKER_PRESETS_DIR is set but ${required} is missing from ${ZAAGBAKER_PRESETS_DIR}")
    endif()
  endforeach()
  set(ZAAGBAKER_HAVE_PRESETS ON)
  message(STATUS "Presets: ${ZAAGBAKER_PRESETS_DIR}")
else()
  message(STATUS "Presets: none (Init only)")
endif()

add_subdirectory("${VST3SDK_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/vst3sdk" EXCLUDE_FROM_ALL)

# Wavetable data (not part of this repository): wavetables.bin in the preset data folder, or any
# file named by ZAAGBAKER_WAVETABLES_FILE. Without it the wavetable oscillator plays sines.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(ZAAGBAKER_WAVETABLES_FILE "" CACHE FILEPATH "wavetables.bin to embed")
zaagbaker_setting(ZAAGBAKER_WAVETABLES_FILE)
set(wavetables_file "${ZAAGBAKER_WAVETABLES_FILE}")
if(NOT wavetables_file AND ZAAGBAKER_HAVE_PRESETS)
  set(wavetables_file "${ZAAGBAKER_PRESETS_DIR}/wavetables.bin")
endif()
if(wavetables_file AND NOT EXISTS "${wavetables_file}")
  message(FATAL_ERROR "Wavetable file not found: ${wavetables_file}")
endif()
if(wavetables_file)
  message(STATUS "Wavetables: ${wavetables_file}")
else()
  message(STATUS "Wavetables: none (sine)")
endif()
set(wavetables_cpp "${CMAKE_CURRENT_BINARY_DIR}/wavetables/wavetable_assets_generated.cpp")
add_custom_command(OUTPUT "${wavetables_cpp}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_wavetables.py" "${wavetables_cpp}" ${wavetables_file}
  DEPENDS ${wavetables_file} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_wavetables.py"
  VERBATIM)
add_library(zaagbaker_wavetable_assets STATIC "${wavetables_cpp}")
# Every target defined from here on reads the tables through src/wavetables.h.
link_libraries(zaagbaker_wavetable_assets)

# Generated folder and the build identifier (version.h includes it). Written first, in every configuration.
set(ZAAGBAKER_GENERATED "${CMAKE_CURRENT_BINARY_DIR}/generated")

# Generate the source commit identifier on every build (generated/build_id.h, see version.h).
set(ZAAGBAKER_BUILD_ID_HEADER "${ZAAGBAKER_GENERATED}/build_id.h")
include_directories("${ZAAGBAKER_GENERATED}")
add_custom_target(zaagbaker_build_id ALL
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_id.py" "${ZAAGBAKER_BUILD_ID_HEADER}"
  BYPRODUCTS "${ZAAGBAKER_BUILD_ID_HEADER}"
  VERBATIM)

# The audio preview of a preset file, without a window or a host, as a command or a small HTTP
# service. It is the plugin's synth compiled without its editor, linked statically so the one binary
# runs anywhere (renderer/Dockerfile). With -DZAAGBAKER_RENDER_ONLY=ON nothing else is configured,
# so neither cairo, X11 nor curl is needed. Otherwise it is not part of the default build:
#   cmake --build <build> --target zaagbaker_render
option(ZAAGBAKER_RENDER_ONLY "Configure only the preview renderer" OFF)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  add_executable(zaagbaker_render EXCLUDE_FROM_ALL tools/zaagbaker_render.cpp src/zaagbaker_synth.cpp
    src/ui/sample_bank.cpp src/ui/sample_library.cpp src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp
    "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
    "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
    "${VST3SDK_DIR}/public.sdk/source/vst/hosting/eventlist.cpp")
  target_include_directories(zaagbaker_render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/signalsmith-linear")
  target_compile_definitions(zaagbaker_render PRIVATE ZAAGBAKER_HEADLESS)
  target_link_libraries(zaagbaker_render PRIVATE sdk sdk_common pluginterfaces base Threads::Threads)
  target_link_options(zaagbaker_render PRIVATE -static)
endif()
# Every target of this project compiles against the build identifier, so it is written first.
# Call it after the targets are defined; the render-only configuration returns before the end.
function(zaagbaker_build_id_dependencies)
  get_property(zaagbaker_targets DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY BUILDSYSTEM_TARGETS)
  foreach(zaagbaker_target IN LISTS zaagbaker_targets)
    get_property(zaagbaker_type TARGET ${zaagbaker_target} PROPERTY TYPE)
    if(NOT zaagbaker_target STREQUAL "zaagbaker_build_id" AND NOT zaagbaker_type STREQUAL "INTERFACE_LIBRARY")
      add_dependencies(${zaagbaker_target} zaagbaker_build_id)
    endif()
  endforeach()
endfunction()

if(ZAAGBAKER_RENDER_ONLY)
  zaagbaker_build_id_dependencies()
  return()
endif()

# Platform pieces: the module entry point, the editor window, and the cairo library.
if(WIN32)
  find_package(CURL REQUIRED)
  set(VST3_MAIN_SOURCES "${VST3SDK_DIR}/public.sdk/source/main/dllmain.cpp")
  set(ZAAGBAKER_VIEW_SOURCES src/ui/zaagbaker_view.cpp src/ui/zaagbaker_view_win32.cpp)
  # cairo from vcpkg (or any install): give the include folder that holds cairo.h and the import library.
  find_path(CAIRO_INCLUDE_DIR NAMES cairo.h PATH_SUFFIXES cairo REQUIRED)
  if(ZAAGBAKER_STATIC_DEPS)
    set(ZAAGBAKER_STATIC_LIBDIR "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib")
    find_library(ZAAGBAKER_RELEASE_CAIRO NAMES cairo PATHS "${ZAAGBAKER_STATIC_LIBDIR}" NO_DEFAULT_PATH REQUIRED)
    set(CAIRO_LIBRARY "${ZAAGBAKER_RELEASE_CAIRO}")
  else()
    find_library(CAIRO_LIBRARY NAMES cairo REQUIRED)
  endif()
  add_library(zaagbaker_cairo INTERFACE)
  target_include_directories(zaagbaker_cairo INTERFACE "${CAIRO_INCLUDE_DIR}")
  target_link_libraries(zaagbaker_cairo INTERFACE "${CAIRO_LIBRARY}")
  if(ZAAGBAKER_STATIC_DEPS)
    target_compile_definitions(zaagbaker_cairo INTERFACE CAIRO_WIN32_STATIC_BUILD CURL_STATICLIB)
    foreach(lib pixman-1 fontconfig freetype libexpatMT libpng16 libzs bz2 brotlidec brotlicommon)
      find_library(ZAAGBAKER_RELEASE_${lib}_LIBRARY NAMES ${lib} PATHS "${ZAAGBAKER_STATIC_LIBDIR}" NO_DEFAULT_PATH REQUIRED)
      target_link_libraries(zaagbaker_cairo INTERFACE "${ZAAGBAKER_RELEASE_${lib}_LIBRARY}")
    endforeach()
    target_link_libraries(zaagbaker_cairo INTERFACE gdi32 msimg32 dwrite d2d1 windowscodecs bcrypt ws2_32 secur32 crypt32 iphlpapi)
  endif()
else()
  set(VST3_MAIN_SOURCES "${VST3SDK_DIR}/public.sdk/source/main/linuxmain.cpp")
  set(ZAAGBAKER_VIEW_SOURCES src/ui/zaagbaker_view.cpp src/ui/zaagbaker_view_x11.cpp)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
  pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
  add_library(zaagbaker_cairo INTERFACE)
  target_link_libraries(zaagbaker_cairo INTERFACE PkgConfig::CAIRO)
  find_package(X11 REQUIRED)
  find_library(XTST_LIB NAMES libXtst.so.6 Xtst)
endif()

find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include(cmake/lunasvg.cmake)
include_directories("${CMAKE_CURRENT_SOURCE_DIR}/third_party/signalsmith-linear")

# The SVG templates of the editor, embedded in a generated header.
set(ZAAGBAKER_FACTORY_SOURCE "")
set(ZAAGBAKER_FACTORY_FILES "")
if(ZAAGBAKER_HAVE_PRESETS)
  set(ZAAGBAKER_FACTORY_SOURCE "${ZAAGBAKER_PRESETS_DIR}/factory-library")
  file(GLOB_RECURSE ZAAGBAKER_FACTORY_FILES CONFIGURE_DEPENDS LIST_DIRECTORIES false "${ZAAGBAKER_FACTORY_SOURCE}/*")
endif()
set(ZAAGBAKER_FACTORY_CPP "${ZAAGBAKER_GENERATED}/factory_assets_generated.cpp")
add_custom_command(OUTPUT "${ZAAGBAKER_FACTORY_CPP}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_factory.py"
    "${ZAAGBAKER_FACTORY_CPP}" ${ZAAGBAKER_FACTORY_SOURCE}
  DEPENDS ${ZAAGBAKER_FACTORY_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_factory.py"
  VERBATIM)
add_library(zaagbaker_factory_assets STATIC "${ZAAGBAKER_FACTORY_CPP}")
target_include_directories(zaagbaker_factory_assets PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
file(GLOB ZAAGBAKER_ASSETS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/assets/*.svg")
add_custom_command(
  OUTPUT "${ZAAGBAKER_GENERATED}/svg_assets_generated.h"
  COMMAND ${CMAKE_COMMAND} "-DASSET_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src/ui/assets"
    "-DOUTPUT=${ZAAGBAKER_GENERATED}/svg_assets_generated.h" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_assets.cmake"
  DEPENDS ${ZAAGBAKER_ASSETS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_assets.cmake"
  VERBATIM
)

# The PNG assets (the wordmark) are embedded as bytes and decoded by cairo at runtime.
file(GLOB ZAAGBAKER_PNG_ASSETS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/assets/*.png")
add_custom_command(
  OUTPUT "${ZAAGBAKER_GENERATED}/png_assets_generated.h"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_png.py"
    "${ZAAGBAKER_GENERATED}/png_assets_generated.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/assets"
  DEPENDS ${ZAAGBAKER_PNG_ASSETS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_png.py"
  VERBATIM
)

set(ZAAGBAKER_UI_SOURCES
  src/ui/theme.cpp src/ui/theme_editor.cpp src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/image.cpp src/ui/assets.cpp
  src/ui/renderer_cairo.cpp src/ui/skin_bake.cpp src/ui/skin_cache.cpp
  src/ui/component.cpp src/ui/widgets.cpp src/ui/popup_menu.cpp src/ui/point_editor.cpp src/ui/editors.cpp
  src/ui/panels.cpp src/ui/pages.cpp src/ui/editor.cpp src/ui/link_ui.cpp src/ui/link_inspector.cpp src/ui/scroll.cpp src/ui/rack_view.cpp src/ui/piano.cpp src/ui/special_assignment.cpp
  src/ui/preset_library.cpp src/ui/sample_library.cpp src/ui/sample_bank.cpp
  src/ui/sample_dialog.cpp src/ui/browser_model.cpp src/ui/preset_browser.cpp
  src/ui/preview_audio.cpp src/ui/preview_cache.cpp
  src/community/community.cpp src/community/session_store.cpp)

# The editor without a window: theme, settings, skin baking and drawing. Each plugin has its own
# copy: the effects build compiles it with ZAAGBAKER_EFFECTS (`define`), the instrument without.
function(zaagbaker_editor_library target define)
  add_library(${target} STATIC ${ZAAGBAKER_UI_SOURCES} "${ZAAGBAKER_GENERATED}/svg_assets_generated.h"
    "${ZAAGBAKER_GENERATED}/png_assets_generated.h")
  target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_include_directories(${target} PRIVATE "${ZAAGBAKER_GENERATED}" "${VST3SDK_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minimp3")
  if(WIN32)
    target_link_libraries(${target} PUBLIC crypt32)
  endif()
  target_link_libraries(${target} PUBLIC zaagbaker_cairo Threads::Threads PRIVATE lunasvg)
  if(NOT "${define}" STREQUAL "")
    target_compile_definitions(${target} PUBLIC ${define})
  endif()
endfunction()

zaagbaker_editor_library(zaagbaker_ui "")
zaagbaker_editor_library(zaagbaker_ui_fx ZAAGBAKER_EFFECTS)

set(VST3_PLUGIN_SOURCES
  ${VST3_MAIN_SOURCES}
  "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
  "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
)

# One VST3 plugin: the module, its editor and its bundle. `define` selects the build ("" for the
# instrument, ZAAGBAKER_EFFECTS for the effects plugin), `name` is the plugin's name.
#   Linux:   <build>/bundles/<name>.vst3/Contents/x86_64-linux/<name>.so
#   Windows: <build>/bundles/<name>.vst3/Contents/x86_64-win/<name>.vst3
function(zaagbaker_plugin target editor define name)
  add_library(${target} MODULE src/zaagbaker_synth.cpp src/ui/local_preview.cpp src/ui/update_check.cpp src/community/curl_transport.cpp
    "${VST3SDK_DIR}/public.sdk/source/vst/hosting/eventlist.cpp"
    ${ZAAGBAKER_VIEW_SOURCES} ${VST3_PLUGIN_SOURCES})
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  if(NOT "${define}" STREQUAL "")
    target_compile_definitions(${target} PRIVATE ${define})
  endif()
  # The bundle and module names carry no OS: the host shows the same title everywhere, and a
  # single name keeps release archives and install folders identical across platforms.
  set(out "${name}")
  if(WIN32)
    set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".vst3" OUTPUT_NAME "${out}")
    target_link_libraries(${target} PRIVATE ${editor} sdk sdk_common pluginterfaces base zaagbaker_cairo CURL::libcurl shell32 ole32 uuid)
    set(bundle "${CMAKE_BINARY_DIR}/bundles/${out}.vst3")
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/x86_64-win"
      COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${target}>" "${bundle}/Contents/x86_64-win/${out}.vst3"
    )
  else()
    set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".so" OUTPUT_NAME "${out}")
    target_link_libraries(${target} PRIVATE ${editor} sdk sdk_common pluginterfaces base zaagbaker_cairo PkgConfig::CURL X11::X11 ${CMAKE_DL_LIBS})
    # Do not export the vendored libraries' symbols into the host process.
    target_link_options(${target} PRIVATE "LINKER:--exclude-libs,liblunasvg.a:libplutovg.a")
    set(bundle "${CMAKE_BINARY_DIR}/bundles/${out}.vst3")
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/x86_64-linux"
      COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${target}>" "${bundle}/Contents/x86_64-linux/${out}.so"
    )
  endif()
endfunction()

# The instrument (ZAAGBAKER) and the effects plugin (ZAAGBAKER FX).
zaagbaker_plugin(zaagbaker-plugin zaagbaker_ui "" "ZAAGBAKER")
target_sources(zaagbaker-plugin PRIVATE src/ui/factory_install.cpp)
target_link_libraries(zaagbaker-plugin PRIVATE zaagbaker_factory_assets)
zaagbaker_plugin(zaagbaker-effects zaagbaker_ui_fx ZAAGBAKER_EFFECTS "ZAAGBAKER FX")

# Unit tests and tools that do not need a window: they build on every platform.
enable_testing()
add_test(NAME build_id_test COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_id_test.py")
add_executable(local_preview_test tests/local_preview_test.cpp src/ui/local_preview.cpp src/zaagbaker_synth.cpp
  src/ui/preview_audio.cpp src/ui/sample_bank.cpp src/ui/sample_library.cpp src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp
  "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
  "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
  "${VST3SDK_DIR}/public.sdk/source/vst/hosting/eventlist.cpp")
target_include_directories(local_preview_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minimp3")
target_compile_definitions(local_preview_test PRIVATE ZAAGBAKER_HEADLESS)
target_link_libraries(local_preview_test PRIVATE sdk sdk_common pluginterfaces base Threads::Threads)
add_test(NAME local_preview_test COMMAND local_preview_test)
add_executable(update_check_test tests/update_check_test.cpp src/ui/update_check.cpp)
target_include_directories(update_check_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VST3SDK_DIR}")
if(WIN32)
  target_link_libraries(update_check_test PRIVATE zaagbaker_ui CURL::libcurl shell32)
else()
  target_link_libraries(update_check_test PRIVATE zaagbaker_ui PkgConfig::CURL)
endif()
add_test(NAME update_check_test COMMAND update_check_test)
if(ZAAGBAKER_HAVE_PRESETS)
  add_executable(state_test tests/state_test.cpp)
  target_include_directories(state_test PRIVATE "${ZAAGBAKER_PRESETS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
  add_test(NAME state_test COMMAND state_test)
endif()

# The factory presets as .zgbkr files in the user's preset library. A separate step, not part of the
# default build: run it with `cmake --build <build> --target factory_presets`.
# The folder is ZAAGBAKER_FACTORY_PRESET_DIR (default: the library's "Factory Presets" folder).
set(ZAAGBAKER_FACTORY_PRESET_DIR "" CACHE PATH "Factory preset folder override (empty uses the platform user location)")
if(ZAAGBAKER_HAVE_PRESETS)
  add_executable(zaagbaker_write_presets tools/zaagbaker_write_presets.cpp)
  target_include_directories(zaagbaker_write_presets PRIVATE "${ZAAGBAKER_PRESETS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(zaagbaker_write_presets PRIVATE zaagbaker_ui)
  add_custom_target(factory_presets
    COMMAND zaagbaker_write_presets "${ZAAGBAKER_FACTORY_PRESET_DIR}"
    DEPENDS zaagbaker_write_presets
    COMMENT "Writing the factory presets to ${ZAAGBAKER_FACTORY_PRESET_DIR}"
    VERBATIM)

endif()

# The preset library: the .zgbkr container and the folder scan.
if(ZAAGBAKER_HAVE_PRESETS)
  add_executable(preset_library_test tests/preset_library_test.cpp)
  target_include_directories(preset_library_test PRIVATE "${ZAAGBAKER_PRESETS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(preset_library_test PRIVATE zaagbaker_ui)
  add_test(NAME preset_library_test COMMAND preset_library_test)
endif()

add_executable(preset_names_test tests/preset_names_test.cpp)
target_link_libraries(preset_names_test PRIVATE zaagbaker_ui)
add_test(NAME preset_names_test COMMAND preset_names_test)

add_executable(user_presets_test tests/user_presets_test.cpp)
target_link_libraries(user_presets_test PRIVATE zaagbaker_ui)
add_test(NAME user_presets_test COMMAND user_presets_test)

add_executable(community_profile_test tests/community_profile_test.cpp)
target_link_libraries(community_profile_test PRIVATE zaagbaker_ui)
add_test(NAME community_profile_test COMMAND community_profile_test)

add_executable(community_session_test tests/community_session_test.cpp)
target_link_libraries(community_session_test PRIVATE zaagbaker_ui)
add_test(NAME community_session_test COMMAND community_session_test)

add_executable(envelope_freeze_test tests/envelope_freeze_test.cpp)
target_include_directories(envelope_freeze_test PRIVATE src)
add_test(NAME envelope_freeze_test COMMAND envelope_freeze_test)

add_executable(zaag_tools_test tests/zaag_tools_test.cpp)
target_link_libraries(zaag_tools_test PRIVATE zaagbaker_ui)
add_test(NAME zaag_tools_test COMMAND zaag_tools_test)

add_executable(special_assignment_test tests/special_assignment_test.cpp)
target_link_libraries(special_assignment_test PRIVATE zaagbaker_ui)
add_test(NAME special_assignment_test COMMAND special_assignment_test)

add_executable(user_paths_test tests/user_paths_test.cpp)
target_link_libraries(user_paths_test PRIVATE zaagbaker_ui)
add_test(NAME user_paths_test COMMAND user_paths_test)
add_executable(user_paths_fx_test tests/user_paths_test.cpp)
target_link_libraries(user_paths_fx_test PRIVATE zaagbaker_ui_fx)
add_test(NAME user_paths_fx_test COMMAND user_paths_fx_test)

if(ZAAGBAKER_HAVE_PRESETS)
  add_executable(factory_install_test tests/factory_install_test.cpp src/ui/factory_install.cpp)
  target_link_libraries(factory_install_test PRIVATE zaagbaker_ui zaagbaker_factory_assets)
  add_test(NAME factory_install_test COMMAND factory_install_test)
endif()

# The preset browser against a stand-in community service.
add_executable(browser_test tests/browser_test.cpp)
target_link_libraries(browser_test PRIVATE zaagbaker_ui)
add_test(NAME browser_test COMMAND browser_test --fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/preview_sine.mp3")

# The same browser against a running test service over HTTPS (not part of ctest):
#   community_live_test <service url> <CA certificate file>
if(NOT WIN32)
  add_executable(community_live_test EXCLUDE_FROM_ALL tests/community_live_test.cpp src/community/curl_transport.cpp)
  target_link_libraries(community_live_test PRIVATE zaagbaker_ui PkgConfig::CURL)
endif()

# Preview audio (MP3 and WAV), the picture drawn from it, and its disk cache.
add_executable(preview_audio_test tests/preview_audio_test.cpp)
target_link_libraries(preview_audio_test PRIVATE zaagbaker_ui)
add_test(NAME preview_audio_test COMMAND preview_audio_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/preview_sine.mp3")

if(ZAAGBAKER_HAVE_PRESETS)
  add_executable(ui_test tests/ui_test.cpp)
  target_include_directories(ui_test PRIVATE "${ZAAGBAKER_PRESETS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(ui_test PRIVATE zaagbaker_ui)
  add_test(NAME ui_test COMMAND ui_test)
endif()

add_executable(mod_playback_test tests/mod_playback_test.cpp)
target_link_libraries(mod_playback_test PRIVATE zaagbaker_ui)
add_test(NAME mod_playback_test COMMAND mod_playback_test)

add_executable(gate_trace_test tests/gate_trace_test.cpp)
target_link_libraries(gate_trace_test PRIVATE zaagbaker_ui)
add_test(NAME gate_trace_test COMMAND gate_trace_test)

add_executable(eq_spectrum_test tests/eq_spectrum_test.cpp)
target_link_libraries(eq_spectrum_test PRIVATE zaagbaker_ui)
add_test(NAME eq_spectrum_test COMMAND eq_spectrum_test)

add_executable(spread_bell_test tests/spread_bell_test.cpp)
target_link_libraries(spread_bell_test PRIVATE zaagbaker_ui)
add_test(NAME spread_bell_test COMMAND spread_bell_test)

add_executable(pitch_layout_test tests/pitch_layout_test.cpp)
target_link_libraries(pitch_layout_test PRIVATE zaagbaker_ui)
add_test(NAME pitch_layout_test COMMAND pitch_layout_test)

add_executable(header_layout_test tests/header_layout_test.cpp)
target_link_libraries(header_layout_test PRIVATE zaagbaker_ui)
add_test(NAME header_layout_test COMMAND header_layout_test)

add_executable(osc_settings_test tests/osc_settings_test.cpp)
target_link_libraries(osc_settings_test PRIVATE zaagbaker_ui)
add_test(NAME osc_settings_test COMMAND osc_settings_test)

add_executable(revert_snapshot_test tests/revert_snapshot_test.cpp)
target_link_libraries(revert_snapshot_test PRIVATE zaagbaker_ui)
add_test(NAME revert_snapshot_test COMMAND revert_snapshot_test)

# The effects build's editor, signal path and preset.
add_executable(effects_test tests/effects_test.cpp)
target_link_libraries(effects_test PRIVATE zaagbaker_ui_fx)
add_test(NAME effects_test COMMAND effects_test)

add_executable(pitch_test tests/pitch_test.cpp)
target_include_directories(pitch_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_test(NAME pitch_test COMMAND pitch_test)

add_executable(sample_wav_test tests/sample_wav_test.cpp)
target_include_directories(sample_wav_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_test(NAME sample_wav_test COMMAND sample_wav_test)

add_executable(bake_export_test tests/bake_export_test.cpp)
target_include_directories(bake_export_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_test(NAME bake_export_test COMMAND bake_export_test)

if(WIN32)
  add_executable(windows_file_drag_test tests/windows_file_drag_test.cpp)
  target_include_directories(windows_file_drag_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(windows_file_drag_test PRIVATE shell32 ole32 uuid)
  add_test(NAME windows_file_drag_test COMMAND windows_file_drag_test)
endif()

if(NOT WIN32 AND NOT APPLE)
  add_executable(x11_file_drag_test tests/x11_file_drag_test.cpp)
  target_include_directories(x11_file_drag_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(x11_file_drag_test PRIVATE X11::X11)
  find_program(ZAAGBAKER_XVFB_RUN xvfb-run)
  if(ZAAGBAKER_XVFB_RUN)
    add_test(NAME x11_file_drag_test COMMAND "${ZAAGBAKER_XVFB_RUN}" -a $<TARGET_FILE:x11_file_drag_test>)
  endif()
endif()

add_executable(sample_library_test tests/sample_library_test.cpp src/ui/sample_library.cpp src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp)
target_include_directories(sample_library_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(sample_library_test PRIVATE zaagbaker_cairo)
add_test(NAME sample_library_test COMMAND sample_library_test)

# The built module end to end: state, audio, and (with a display) editing in its window.
if(NOT WIN32)
  add_executable(freezer_audio_test tests/freezer_audio_test.cpp src/ui/sample_bank.cpp src/ui/sample_library.cpp
    src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp
    "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
    "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp")
  target_include_directories(freezer_audio_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VST3SDK_DIR}")
  target_compile_definitions(freezer_audio_test PRIVATE ZAAGBAKER_HEADLESS ZAAGBAKER_TESTING)
  target_link_libraries(freezer_audio_test PRIVATE sdk sdk_common pluginterfaces base Threads::Threads)
  add_test(NAME freezer_audio_test COMMAND freezer_audio_test)
  add_executable(envelope_override_test tests/envelope_override_test.cpp src/ui/sample_bank.cpp src/ui/sample_library.cpp
    src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp
    "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
    "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp")
  target_include_directories(envelope_override_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VST3SDK_DIR}")
  target_compile_definitions(envelope_override_test PRIVATE ZAAGBAKER_HEADLESS ZAAGBAKER_TESTING)
  target_link_libraries(envelope_override_test PRIVATE sdk sdk_common pluginterfaces base Threads::Threads)
  add_test(NAME envelope_override_test COMMAND envelope_override_test)
  add_executable(pitch_bend_test tests/pitch_bend_test.cpp src/ui/sample_bank.cpp src/ui/sample_library.cpp
    src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp
    "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
    "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp")
  target_include_directories(pitch_bend_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VST3SDK_DIR}")
  target_compile_definitions(pitch_bend_test PRIVATE ZAAGBAKER_HEADLESS ZAAGBAKER_TESTING)
  target_link_libraries(pitch_bend_test PRIVATE sdk sdk_common pluginterfaces base Threads::Threads)
  add_test(NAME pitch_bend_test COMMAND pitch_bend_test)
  add_executable(pitch_bake_test tests/pitch_bake_test.cpp src/ui/sample_bank.cpp src/ui/sample_library.cpp
    src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp
    "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
    "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp")
  target_include_directories(pitch_bake_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VST3SDK_DIR}")
  target_compile_definitions(pitch_bake_test PRIVATE ZAAGBAKER_HEADLESS ZAAGBAKER_TESTING)
  target_link_libraries(pitch_bake_test PRIVATE sdk sdk_common pluginterfaces base Threads::Threads)
  add_test(NAME pitch_bake_test COMMAND pitch_bake_test)
  add_executable(ab_slots_test tests/ab_slots_test.cpp src/ui/sample_bank.cpp src/ui/sample_library.cpp
    src/ui/storage.cpp ${ZAAGBAKER_USER_PATHS_SOURCE} src/ui/theme.cpp
    "${VST3SDK_DIR}/public.sdk/source/main/pluginfactory.cpp"
    "${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp")
  target_include_directories(ab_slots_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${VST3SDK_DIR}")
  target_compile_definitions(ab_slots_test PRIVATE ZAAGBAKER_HEADLESS ZAAGBAKER_TESTING)
  target_link_libraries(ab_slots_test PRIVATE sdk sdk_common pluginterfaces base Threads::Threads)
  add_test(NAME ab_slots_test COMMAND ab_slots_test)
  add_executable(distortion_test tests/distortion_test.cpp)
  target_include_directories(distortion_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(distortion_test PRIVATE zaagbaker_ui)
  add_test(NAME distortion_test COMMAND distortion_test)
  add_executable(chord_resonator_test tests/chord_resonator_test.cpp)
  target_include_directories(chord_resonator_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(chord_resonator_test PRIVATE zaagbaker_ui)
  add_test(NAME chord_resonator_test COMMAND chord_resonator_test)
  add_executable(blend_test tests/blend_test.cpp)
  target_include_directories(blend_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(blend_test PRIVATE zaagbaker_ui)
  add_test(NAME blend_test COMMAND blend_test)
  add_executable(note_guess_test tests/note_guess_test.cpp)
  target_include_directories(note_guess_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(note_guess_test PRIVATE zaagbaker_ui)
  add_test(NAME note_guess_test COMMAND note_guess_test)
  add_executable(text_input_test tests/text_input_test.cpp)
  target_include_directories(text_input_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(text_input_test PRIVATE zaagbaker_ui)
  add_test(NAME text_input_test COMMAND text_input_test)
  add_executable(community_outdated_test tests/community_outdated_test.cpp)
  target_include_directories(community_outdated_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(community_outdated_test PRIVATE zaagbaker_ui)
  add_test(NAME community_outdated_test COMMAND community_outdated_test)
  if(ZAAGBAKER_HAVE_PRESETS)
    add_executable(factory_startup_test tests/factory_startup_test.cpp "${VST3SDK_DIR}/pluginterfaces/base/funknown.cpp")
    target_link_libraries(factory_startup_test PRIVATE zaagbaker_ui sdk sdk_common pluginterfaces base ${CMAKE_DL_LIBS} Threads::Threads)
    add_dependencies(factory_startup_test zaagbaker-plugin)
    add_test(NAME factory_startup_test COMMAND factory_startup_test "$<TARGET_FILE:zaagbaker-plugin>")
  endif()
  add_executable(state_snapshot_test tests/state_snapshot_test.cpp "${VST3SDK_DIR}/pluginterfaces/base/funknown.cpp")
  target_link_libraries(state_snapshot_test PRIVATE zaagbaker_ui sdk sdk_common pluginterfaces base ${CMAKE_DL_LIBS} Threads::Threads)
  add_dependencies(state_snapshot_test zaagbaker-plugin)
  add_test(NAME state_snapshot_test COMMAND state_snapshot_test "$<TARGET_FILE:zaagbaker-plugin>")
  if(ZAAGBAKER_HAVE_PRESETS)
    add_executable(plugin_test tests/plugin_test.cpp "${VST3SDK_DIR}/pluginterfaces/base/funknown.cpp")
    target_include_directories(plugin_test PRIVATE "${ZAAGBAKER_PRESETS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(plugin_test PRIVATE zaagbaker_ui sdk sdk_common pluginterfaces base X11::X11 ${CMAKE_DL_LIBS} Threads::Threads)
    add_dependencies(plugin_test zaagbaker-plugin)
    add_test(NAME plugin_test COMMAND plugin_test "$<TARGET_FILE:zaagbaker-plugin>")
  endif()
endif()

# Oscillators and samplers: the pieces, and the built module.
if(NOT WIN32)
  if(ZAAGBAKER_HAVE_PRESETS)
    add_executable(sampler_test tests/sampler_test.cpp "${VST3SDK_DIR}/pluginterfaces/base/funknown.cpp")
    target_include_directories(sampler_test PRIVATE "${ZAAGBAKER_PRESETS_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(sampler_test PRIVATE zaagbaker_ui sdk sdk_common pluginterfaces base ${CMAKE_DL_LIBS})
    add_dependencies(sampler_test zaagbaker-plugin)
    add_test(NAME sampler_test COMMAND sampler_test "$<TARGET_FILE:zaagbaker-plugin>")
  endif()
endif()

# Manual check of the editor's X11 window on a live display (not part of ctest). Linux only.
if(NOT WIN32)
  add_executable(zaagbaker_view_smoke tests/view_smoke.cpp src/ui/zaagbaker_view.cpp src/ui/zaagbaker_view_x11.cpp src/ui/update_check.cpp ${VST3_PLUGIN_SOURCES} "${VST3SDK_DIR}/base/source/fobject.cpp" "${VST3SDK_DIR}/base/source/fstring.cpp" "${VST3SDK_DIR}/base/source/fdebug.cpp" "${VST3SDK_DIR}/pluginterfaces/base/funknown.cpp")
  target_include_directories(zaagbaker_view_smoke PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(zaagbaker_view_smoke PRIVATE zaagbaker_ui sdk sdk_common pluginterfaces base zaagbaker_cairo PkgConfig::CURL X11::X11 $<$<BOOL:${XTST_LIB}>:${XTST_LIB}> Threads::Threads)
endif()

# Golden renders: the plugin's audio for fixed scenarios must stay bit-identical.
if(NOT WIN32)
  if(ZAAGBAKER_HAVE_PRESETS)
    add_executable(golden_test tests/golden_test.cpp "${VST3SDK_DIR}/pluginterfaces/base/funknown.cpp")
    target_link_libraries(golden_test PRIVATE sdk sdk_common pluginterfaces base ${CMAKE_DL_LIBS})
    add_dependencies(golden_test zaagbaker-plugin)
    add_test(NAME golden_test COMMAND golden_test "$<TARGET_FILE:zaagbaker-plugin>" "${ZAAGBAKER_PRESETS_DIR}/golden")
  endif()
endif()

zaagbaker_build_id_dependencies()
