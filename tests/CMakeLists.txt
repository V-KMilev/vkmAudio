if(NOT TARGET vkm_test)
    message(FATAL_ERROR
        "vkm_audio's suite requires the target 'vkm_test', which the consuming project must add before "
        "add_subdirectory(vkmAudio) with VKM_AUDIO_BUILD_TESTS on; see README.md."
    )
endif()

file(GLOB _vkm_audio_test_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_executable(vkm_audio_tests ${_vkm_audio_test_sources})
target_link_libraries(vkm_audio_tests PRIVATE
    ${PROJECT_NAME}
    vkm_test
)
# Beside vkm_log, where Windows looks for the DLL a program needs.
set_target_properties(vkm_audio_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_log>)
target_include_directories(vkm_audio_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(vkm_audio_tests PRIVATE
    VKM_TEST_SUITE="vkm_audio"
)
target_compile_options(vkm_audio_tests PRIVATE ${_vkm_audio_warnings})

# Every test the binary lists becomes a ctest when ctest runs: a test added is a test run, with no list to keep.
vkm_discover_tests(vkm_audio_tests vkm_audio)

# The library as a consumer builds it.
vkm_test_includes("vkm_audio: every include is its own, the standard library's, glm's or vkmLog's, miniaudio's in device.cpp and decode.cpp alone, and no public header includes a private one" ${PROJECT_NAME}
    ALLOW
        "glm/.*"
        "vkm_log/.*"
        "miniaudio.h in device.cpp|decode.cpp"
)
vkm_test_consumer("vkm_audio: a consumer adds it after glm and vkm_log, and without either it stops and says which" ${PROJECT_NAME}
    REQUIRES glm vkm_log
)
