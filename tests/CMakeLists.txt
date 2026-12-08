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
# Windows looks for a program's DLLs beside it.
set_target_properties(vkm_audio_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_log>)
target_include_directories(vkm_audio_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(vkm_audio_tests PRIVATE
    VKM_TEST_SUITE="vkm_audio"
)
target_compile_options(vkm_audio_tests PRIVATE ${_vkm_audio_warnings})

vkm_discover_tests(vkm_audio_tests vkm_audio)

# These check the library as a consumer builds it.
vkm_test_includes("vkm_audio: every file includes only headers that it is allowed to" ${PROJECT_NAME}
    ALLOW
        "glm/.*"
        "vkm_log/.*"
        "miniaudio.h in device.cpp|decode.cpp"
)
vkm_test_consumer("vkm_audio: a project can add the library, and is told when glm or vkm_log is missing" ${PROJECT_NAME}
    REQUIRES glm vkm_log
)
