if(NOT TARGET vkm_test)
    message(FATAL_ERROR
        "vkm_audio's suite requires the target 'vkm_test', which the consuming project must add before "
        "add_subdirectory(vkmAudio) with VKM_AUDIO_BUILD_TESTS on; see README.md."
    )
endif()

file(GLOB _vkm_audio_test_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
list(REMOVE_ITEM _vkm_audio_test_sources ${CMAKE_CURRENT_SOURCE_DIR}/device_thread.cpp)
# Only device_thread.cpp sees miniaudio's header, for the types of the functions it stands in for.
add_library(vkm_audio_test_stand_in OBJECT device_thread.cpp)
target_link_libraries(vkm_audio_test_stand_in PRIVATE
    ${PROJECT_NAME}
    miniaudio
    vkm_test
)
add_executable(vkm_audio_tests ${_vkm_audio_test_sources} $<TARGET_OBJECTS:vkm_audio_test_stand_in>)
target_link_libraries(vkm_audio_tests PRIVATE
    ${PROJECT_NAME}
    vkm_test
)
# device_thread.cpp stands in for these functions of miniaudio: the linker gives it the library's calls of them.
set(_vkm_audio_wrapped
    ma_context_init
    ma_context_uninit
    ma_context_enumerate_devices
    ma_device_init
    ma_device_uninit
    ma_device_start
    ma_device_stop
    ma_device_get_state
    ma_log_init
    ma_log_uninit
)
list(TRANSFORM _vkm_audio_wrapped PREPEND "LINKER:--wrap=")
target_link_options(vkm_audio_tests PRIVATE ${_vkm_audio_wrapped})
if(WIN32)
    # For CoGetApartmentType.
    target_link_libraries(vkm_audio_tests PRIVATE ole32)
endif()
# Windows looks for a program's DLLs beside it.
set_target_properties(vkm_audio_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_log>)
target_include_directories(vkm_audio_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
foreach(_vkm_audio_test_target vkm_audio_tests vkm_audio_test_stand_in)
    target_compile_definitions(${_vkm_audio_test_target} PRIVATE
        VKM_TEST_SUITE="vkm_audio"
    )
    target_compile_options(${_vkm_audio_test_target} PRIVATE ${_vkm_audio_warnings})
endforeach()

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
