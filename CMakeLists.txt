cmake_minimum_required(VERSION 3.20)
project(open-mic LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

enable_testing()

add_library(openmic_core STATIC
  src/config/config.cpp
  src/vad/vad.cpp
  src/audio/audio_capture.cpp
  src/input/key_controller.cpp
  src/sound/sound_fx.cpp
  src/ui/ui_renderer.cpp
  src/ui/hud_overlay.cpp
  src/ui/app_window.cpp
)

target_include_directories(openmic_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(openmic_core PUBLIC
  UNICODE
  _UNICODE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
)

if(MSVC)
  target_compile_options(openmic_core PUBLIC
    /W4
    /permissive-
    /utf-8
    $<$<CONFIG:Release>:/O2>
    $<$<CONFIG:Release>:/GL>
  )
  set_target_properties(openmic_core PROPERTIES
    STATIC_LIBRARY_OPTIONS "$<$<CONFIG:Release>:/LTCG>"
  )
  target_link_options(openmic_core INTERFACE
    $<$<CONFIG:Release>:/LTCG>
  )
else()
  target_compile_options(openmic_core PUBLIC
    -Wall
    -Wextra
  )
endif()

target_link_libraries(openmic_core PUBLIC
  user32
  gdi32
  shell32
  ole32
  oleaut32
  uuid
  winmm
  dwmapi
  avrt
  msimg32
  comctl32
  advapi32
  psapi
  windowscodecs
)

add_executable(open-mic WIN32
  src/main.cpp
  resources/openmic.rc
)

target_link_libraries(open-mic PRIVATE openmic_core)

if(MSVC)
  target_link_options(open-mic PRIVATE /MANIFEST:NO)
endif()

add_executable(openmic_tests
  tests/test_main.cpp
  tests/test_vad.cpp
  tests/test_config.cpp
  tests/test_sound_and_keys.cpp
  tests/test_ui_render.cpp
)

target_link_libraries(openmic_tests PRIVATE openmic_core)

add_test(NAME openmic_tests COMMAND openmic_tests)

add_library(openmic_msi_ca SHARED
  tools/msi_custom_action.cpp
  tools/msi_custom_action.def
)

target_compile_definitions(openmic_msi_ca PRIVATE
  UNICODE
  _UNICODE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
)

if(MSVC)
  target_compile_options(openmic_msi_ca PRIVATE
    /W4
    /permissive-
    /utf-8
    $<$<CONFIG:Release>:/O2>
    $<$<CONFIG:Release>:/GL>
  )
  target_link_options(openmic_msi_ca PRIVATE
    $<$<CONFIG:Release>:/LTCG>
  )
endif()

target_link_libraries(openmic_msi_ca PRIVATE
  advapi32
)

add_executable(openmic_make_msi
  tools/make_msi.cpp
)

target_include_directories(openmic_make_msi PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(openmic_make_msi PRIVATE
  UNICODE
  _UNICODE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
)

if(MSVC)
  target_compile_options(openmic_make_msi PRIVATE
    /W4
    /permissive-
    /utf-8
    $<$<CONFIG:Release>:/O2>
    $<$<CONFIG:Release>:/GL>
  )
  target_link_options(openmic_make_msi PRIVATE
    $<$<CONFIG:Release>:/LTCG>
  )
endif()

target_link_libraries(openmic_make_msi PRIVATE
  msi
  ole32
  rpcrt4
  shell32
)
