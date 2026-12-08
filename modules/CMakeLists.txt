# miniaudio: the device, the mixer graph and wav, mp3 and flac decoding, in one translation unit of its own. The resource manager is compiled out, not left unused: it is miniaudio's own file loader, which would spawn a job thread and give the mixer a second way to acquire a sound, past the consumer's assets. So is the null backend, which opens with no audio hardware: a host with none would play to nothing instead of saying so.
message("[VKM_AUDIO] Modules:")
message("\t- miniaudio | Path: ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio (https://github.com/mackron/miniaudio)")

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio/miniaudio.c)
    message(FATAL_ERROR
        "vkm_audio's miniaudio is not checked out at ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio: run "
        "git submodule update --init --recursive in the consuming project; see README.md."
    )
endif()
add_library(miniaudio STATIC ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio/miniaudio.c)
# GCC's -O3 reads two writes in the mp3 decoder's scale factors (ma_dr_mp3_L3_decode_scalefactors) as past their region; the source stays as its authors ship it.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(miniaudio PRIVATE -Wno-stringop-overflow)
endif()
# Split for export: miniaudio travels in a consumer's link interface when vkm_audio is linked into a library it installs, so its include path has to resolve against an install too.
target_include_directories(miniaudio SYSTEM PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/miniaudio>
    $<INSTALL_INTERFACE:include>
)
# PUBLIC because the header reads them as well: a source that compiled with a different set would see a different ma_engine_config layout.
target_compile_definitions(miniaudio PUBLIC
    MA_NO_ENCODING
    MA_NO_GENERATION
    MA_NO_NULL
    MA_NO_RESOURCE_MANAGER
)
# The Linux backends (ALSA, PulseAudio, JACK) are opened at run time, so miniaudio links none of them: it needs the loader and a thread library.
find_package(Threads REQUIRED)
target_link_libraries(miniaudio PUBLIC
    Threads::Threads
    ${CMAKE_DL_LIBS}
)
