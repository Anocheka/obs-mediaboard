cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets Core)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
  set_property(TARGET ${CMAKE_PROJECT_NAME} APPEND PROPERTY AUTOUIC_SEARCH_PATHS src/forms)
endif()

# miniaudio (public domain / MIT-0): playback on a chosen audio device
set(_miniaudio_dir "${CMAKE_BINARY_DIR}/miniaudio")
set(_miniaudio_hash ac7af4de748b7e26b777f37e01cee313a308a7296a3eb080e2906b320cc55c89)
file(
  DOWNLOAD
    https://raw.githubusercontent.com/mackron/miniaudio/9634bedb5b5a2ca38c1ee7108a9358a4e233f14d/miniaudio.h
    "${_miniaudio_dir}/miniaudio.h"
  EXPECTED_HASH SHA256=${_miniaudio_hash}
  TLS_VERIFY ON
)
target_include_directories(${CMAKE_PROJECT_NAME} SYSTEM PRIVATE "${_miniaudio_dir}")

# RtMidi 6.0.0 (MIT-like license): MIDI controllers
set(_rtmidi_dir "${CMAKE_BINARY_DIR}/rtmidi")
set(_rtmidi_url https://raw.githubusercontent.com/thestk/rtmidi/1e5b49925aa60065db52de44c366d446a902547b)
file(
  DOWNLOAD ${_rtmidi_url}/RtMidi.cpp "${_rtmidi_dir}/RtMidi.cpp"
  EXPECTED_HASH SHA256=184d775e88e5d73b079897363fb42af155122e879f0bc9254a1c7edae4eadb3c
  TLS_VERIFY ON
)
file(
  DOWNLOAD ${_rtmidi_url}/RtMidi.h "${_rtmidi_dir}/RtMidi.h"
  EXPECTED_HASH SHA256=74f98ca172243b0b9c0c59f53c4e20285d879ffa86b3d61692109b013f4606f9
  TLS_VERIFY ON
)
target_include_directories(${CMAKE_PROJECT_NAME} SYSTEM PRIVATE "${_rtmidi_dir}")
target_sources(${CMAKE_PROJECT_NAME} PRIVATE "${_rtmidi_dir}/RtMidi.cpp")
if(APPLE)
  set(_rtmidi_api __MACOSX_CORE__)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE "-framework CoreMIDI")
elseif(WIN32)
  set(_rtmidi_api __WINDOWS_MM__)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE winmm)
else()
  find_package(ALSA REQUIRED)
  set(_rtmidi_api __LINUX_ALSA__)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE ALSA::ALSA)
endif()
set_source_files_properties(
  "${_rtmidi_dir}/RtMidi.cpp"
  PROPERTIES COMPILE_DEFINITIONS ${_rtmidi_api} COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>" SKIP_AUTOGEN ON
)
set_source_files_properties(
  src/audio/miniaudio.c
  PROPERTIES COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/w,-w>" SKIP_AUTOGEN ON
)
if(APPLE)
  target_link_libraries(
    ${CMAKE_PROJECT_NAME}
    PRIVATE "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox"
  )
elseif(UNIX)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_DL_LIBS} pthread m)
endif()

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/audio/BoardOutput.cpp
    src/audio/BoardOutput.hpp
    src/audio/DeviceOutput.cpp
    src/audio/DeviceOutput.hpp
    src/audio/miniaudio-config.h
    src/audio/miniaudio.c
    src/components/AbsoluteSlider.cpp
    src/components/AbsoluteSlider.hpp
    src/components/BoardTabs.cpp
    src/components/BoardTabs.hpp
    src/components/ClickableLabel.hpp
    src/components/SceneTree.cpp
    src/components/SceneTree.hpp
    src/components/MediaStrips.cpp
    src/components/MediaStrips.hpp
    src/components/SliderIgnorewheel.hpp
    src/components/SliderIgnorewheel.cpp
    src/components/MediaControls.cpp
    src/components/MediaControls.hpp
    src/dialogs/MediaEdit.hpp
    src/dialogs/MediaEdit.cpp
    src/midi/MidiControl.cpp
    src/midi/MidiControl.hpp
    src/models/MediaData.hpp
    src/PluginSettings.cpp
    src/PluginSettings.hpp
    src/models/MediaData.cpp
    src/FileJobs.cpp
    src/FileJobs.hpp
    src/forms/MediaControls.ui
    src/forms/MediaEdit.ui
    src/forms/Mediaboard.ui
    src/Mediaboard.hpp
    src/Mediaboard.cpp
    src/plugin-support.c.in
    src/plugin-support.h
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})
