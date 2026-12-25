# The FSVR plug-in: fsvrLib behind the Hollow GUI (hollow/), whose skin is skin/. Every format lands in
# bin/<format> (hollow_add_plugin's BIN). The processor never models synthesis; see plugin.cpp.
include(FetchContent)
# Import Audio's decoders, both public domain: dr_wav (WAV, AIFF) and dr_mp3, and stb_vorbis.
FetchContent_Declare(dr_libs URL https://github.com/mackron/dr_libs/archive/dfe8377631000664666519fdb83da193fd8037f4.tar.gz)
FetchContent_Declare(stb URL https://github.com/nothings/stb/archive/2c980bb59875b0d32144a71867fbdebb2f77cd20.tar.gz)
FetchContent_MakeAvailable(dr_libs stb)

# The factory banks: 1408 voices, 384 performances and 90 Fseqs, packed out of presets/ by
# tools/make_presets_blob.py (generated/README.md); then the read-only Bonus and Templates banks, written into
# presets/ by tools/extract_bonus.py and tools/make_templates.py. The Effects page's preset menus are
# tools/make_fx_presets.py's. The riffs are the browser's Play's (riffs/README.md).
hollow_embed_files("${CMAKE_CURRENT_BINARY_DIR}/factory.cpp" kFactoryFiles kFactoryFileCount FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fs1r_presets.syx"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fs1r_performances.syx"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fs1r_fseqs.syx"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/fs1r_fx_presets.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/generated/contributors.txt"
    "${PROJECT_SOURCE_DIR}/presets/bonus/1_Best_of_DX.syx"
    "${PROJECT_SOURCE_DIR}/presets/bonus/2_Popular.syx"
    "${PROJECT_SOURCE_DIR}/presets/bonus/3_Cyber.syx"
    "${PROJECT_SOURCE_DIR}/presets/bonus/4_WX5.syx"
    "${PROJECT_SOURCE_DIR}/presets/templates.syx"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/keys.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/bass.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/lead.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/slow-lead.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/pad.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/strings.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/brass.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/organ.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/bells.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/held.mid"
    "${CMAKE_CURRENT_SOURCE_DIR}/riffs/hit.mid")

hollow_add_plugin(fsvr
  NAME "FSVR"
  SKIN "${CMAKE_CURRENT_SOURCE_DIR}/skin"
  SOURCES plugin.cpp fx_presets.cpp library.cpp library_search.cpp patchfile.cpp audio_decode.cpp audio_fseq.cpp midi_link.cpp midi_ports.cpp "${CMAKE_CURRENT_BINARY_DIR}/factory.cpp"
  BUNDLE_ID studio.musica.fsvr
  VERSION ${PROJECT_VERSION}
  VENDOR musica.studio
  AU_MANUFACTURER Msst
  AU_SUBTYPE Fsvr
  WINDOWS_ICON "${PROJECT_SOURCE_DIR}/icon.ico"
  MACOS_ICON "${PROJECT_SOURCE_DIR}/icon.icns"
  BIN "${FSVR_BIN}")
target_sources(fsvr_lib PRIVATE preset_features.cpp sounds.cpp)

target_sources(fsvr_lib PRIVATE bank_info.cpp)

# The license and the notices go beside each format in bin/, so every per-format zip carries them, named for
# FSVR so they never collide with another vendor's files in a shared plug-in folder. The installer packs only
# the plug-ins themselves and shows the license as a step of its own. The folders are hollow_add_plugin's.
set(fsvr_vst2_dir VST2)
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(fsvr_vst2_dir "VST2 32-bit and DXi")
endif()
foreach(pair "clap|CLAP" "vst3|VST3" "auv2|AU" "standalone|Standalone" "vst2|${fsvr_vst2_dir}")
  string(REPLACE "|" ";" pair "${pair}")
  list(GET pair 0 t)
  list(GET pair 1 dir)
  if(TARGET fsvr_${t})
    add_custom_command(TARGET fsvr_${t} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${FSVR_BIN}/${dir}"
      COMMAND "${CMAKE_COMMAND}" -E copy "${PROJECT_SOURCE_DIR}/LICENSE" "${FSVR_BIN}/${dir}/FSVR-LICENSE.txt"
      COMMAND "${CMAKE_COMMAND}" -E copy "${PROJECT_SOURCE_DIR}/NOTICE.md" "${FSVR_BIN}/${dir}/FSVR-NOTICE.md"
      VERBATIM)
  endif()
endforeach()

target_link_libraries(fsvr_lib PRIVATE fsvrLib synp_library)
target_compile_definitions(fsvr_lib PRIVATE FSVR_VERSION="${PROJECT_VERSION}")
target_include_directories(fsvr_lib PRIVATE "${dr_libs_SOURCE_DIR}" "${stb_SOURCE_DIR}")
if(WIN32)
  target_link_libraries(fsvr_lib PRIVATE mfplat mfreadwrite mfuuid ole32 shell32)
elseif(APPLE)
  target_link_libraries(fsvr_lib PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
endif()

# The link to a real FS1R opens the system's MIDI ports through RtMidi (midi_ports.cpp): WinMM, CoreMIDI or the
# ALSA sequencer, and no port at all on a Linux without ALSA's headers. Its one source file is built into the
# plug-in, unless clap-wrapper's standalone was built on RtMidi and made the target already, from the same
# release.
if(TARGET rtmidi)
  target_link_libraries(fsvr_lib PRIVATE rtmidi)
else()
  FetchContent_Declare(rtmidi URL https://github.com/thestk/rtmidi/archive/refs/tags/6.0.0.tar.gz SOURCE_SUBDIR none)
  FetchContent_MakeAvailable(rtmidi)
  target_sources(fsvr_lib PRIVATE "${rtmidi_SOURCE_DIR}/RtMidi.cpp")
  target_include_directories(fsvr_lib PRIVATE "${rtmidi_SOURCE_DIR}")
  # a port keeps the name its driver gives it, so a session finds it again whatever else is plugged in
  target_compile_definitions(fsvr_lib PRIVATE RTMIDI_DO_NOT_ENSURE_UNIQUE_PORTNAMES)
  if(WIN32)
    target_compile_definitions(fsvr_lib PRIVATE __WINDOWS_MM__)
    target_link_libraries(fsvr_lib PRIVATE winmm)
  elseif(APPLE)
    target_compile_definitions(fsvr_lib PRIVATE __MACOSX_CORE__)
    target_link_libraries(fsvr_lib PRIVATE "-framework CoreMIDI" "-framework CoreAudio" "-framework CoreServices")
  else()
    find_package(ALSA)
    find_package(Threads REQUIRED)
    if(ALSA_FOUND)
      target_compile_definitions(fsvr_lib PRIVATE __LINUX_ALSA__)
      target_link_libraries(fsvr_lib PRIVATE ALSA::ALSA Threads::Threads)
    else()
      target_compile_definitions(fsvr_lib PRIVATE __RTMIDI_DUMMY__)
    endif()
  endif()
endif()

# The processor's own check: banks, the sysex round trip, morph, Import Audio (tests/check_plugin.cpp).
add_executable(check_plugin "${PROJECT_SOURCE_DIR}/tests/check_plugin.cpp")
target_link_libraries(check_plugin PRIVATE fsvr_lib synp)
target_include_directories(check_plugin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/src")
set_target_properties(check_plugin PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
add_test(NAME plugin COMMAND check_plugin)

# The editor's own check: the skin and the processor driven through a windowless Gui (tests/check_gui.cpp).
add_executable(check_gui "${PROJECT_SOURCE_DIR}/tests/check_gui.cpp")
target_link_libraries(check_gui PRIVATE fsvr_lib)
target_include_directories(check_gui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/src")
set_target_properties(check_gui PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
add_test(NAME gui COMMAND check_gui)

# How fast the effects' plots follow a drag (tools/dragbench.cpp, docs/performance.md): a measurement, not a test.
add_executable(dragbench EXCLUDE_FROM_ALL "${PROJECT_SOURCE_DIR}/tools/dragbench.cpp")
target_link_libraries(dragbench PRIVATE fsvr_lib)
target_include_directories(dragbench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/src")
set_target_properties(dragbench PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
