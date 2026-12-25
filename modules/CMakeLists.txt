# Builds miniaudio from its one C file, without two of its parts. The resource manager would be a second way to load a sound. The null backend opens even without audio hardware, so nothing would say that no sound is heard.
message("[VKM_AUDIO] Modules:")
message("\t- miniaudio | Path: ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio (https://github.com/mackron/miniaudio)")

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio/miniaudio.c)
    message(FATAL_ERROR
        "vkm_audio's miniaudio is not checked out at ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio: run "
        "git submodule update --init --recursive in the consuming project; see README.md."
    )
endif()
add_library(miniaudio STATIC ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio/miniaudio.c)
# GCC at -O3 warns that two writes in the mp3 decoder (ma_dr_mp3_L3_decode_scalefactors) go past their array.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(miniaudio PRIVATE -Wno-stringop-overflow)
endif()
# A consumer may install a library that links vkm_audio, and miniaudio's include path must be valid there too.
target_include_directories(miniaudio SYSTEM PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/miniaudio>
    $<INSTALL_INTERFACE:include>
)
# Public, because miniaudio's header reads them too. A source compiled with others would see another layout of ma_engine_config.
target_compile_definitions(miniaudio PUBLIC
    MA_NO_ENCODING
    MA_NO_GENERATION
    MA_NO_NULL
    MA_NO_RESOURCE_MANAGER
)
# miniaudio opens the Linux backends (ALSA, PulseAudio, JACK) at run time, so it links none of them.
find_package(Threads REQUIRED)
target_link_libraries(miniaudio PUBLIC
    Threads::Threads
    ${CMAKE_DL_LIBS}
)
