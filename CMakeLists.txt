cmake_minimum_required(VERSION 3.28.0)

project(vkm_audio VERSION 0.0.0 LANGUAGES C CXX)

# Not an MSVC-style driver either: clang-cl is Clang, but drops -ffp-contract=off and reads -Wall as every warning there is.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$" OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    message(FATAL_ERROR
        "vkm_audio builds with GCC or Clang through a GNU-style driver, not ${CMAKE_CXX_COMPILER} "
        "(${CMAKE_CXX_COMPILER_ID}): set CMAKE_CXX_COMPILER to g++ or clang++; see README.md."
    )
endif()

message("[VKM_AUDIO] Building vkm_audio v${PROJECT_VERSION}")

# glm and vkm_log are the consuming project's to provide: glm crosses this library's API, so a copy in here would be a second one across the boundary. Fail with the reason rather than with whatever error a missing target produces three files later.
foreach(_vkm_audio_required glm vkm_log)
    if(NOT TARGET ${_vkm_audio_required})
        message(FATAL_ERROR
            "vkm_audio requires the target '${_vkm_audio_required}', which the consuming project "
            "must add before add_subdirectory(vkmAudio); see README.md."
        )
    endif()
endforeach()

# miniaudio, which is this library's alone.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/modules)

file(GLOB_RECURSE _vkm_audio_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/vkm_audio/*.cpp)

# Static and position-independent: a consumer links it whole into a shared library of its own, so it ships no binary of its own.
add_library(${PROJECT_NAME} STATIC ${_vkm_audio_sources})
set_target_properties(${PROJECT_NAME} PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The repository's root, above vkm_audio/, so an include names the library: "vkm_audio/device.h". The library's own headers are in vkm_audio/detail/, which no consumer includes.
target_include_directories(${PROJECT_NAME} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(${PROJECT_NAME} PUBLIC
    glm
    vkm_log
)

target_compile_features(${PROJECT_NAME} PUBLIC cxx_std_17)

# Private: miniaudio's header and definitions reach the library's own sources alone.
target_link_libraries(${PROJECT_NAME} PRIVATE
    miniaudio
)

# Its warning set. Clang reads the doc blocks: a @param naming no parameter is an error.
set(_vkm_audio_warnings
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wformat=2
    -Wnon-virtual-dtor
    -Woverloaded-virtual
)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    list(APPEND _vkm_audio_warnings -Werror=documentation)
endif()
target_compile_options(${PROJECT_NAME} PRIVATE ${_vkm_audio_warnings})

# No fused multiply-add unless the source writes one, so a gain or a ray rounds as written, whichever compiler builds it. Private: a mix is heard, not replayed, so a consumer need not round the headers' inline math alike.
target_compile_options(${PROJECT_NAME} PRIVATE -ffp-contract=off)

target_compile_definitions(${PROJECT_NAME} PRIVATE
    VKM_LOG_SUFFIX="VKM-AUDIO"
)

option(VKM_AUDIO_BUILD_TESTS "Build the vkm_audio test suite" OFF)
if(VKM_AUDIO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
