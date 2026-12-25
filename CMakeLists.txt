cmake_minimum_required(VERSION 3.28.0)

project(vkm_audio VERSION 1.0.0 LANGUAGES C CXX)

# clang-cl is refused too: it is Clang, but it ignores -ffp-contract=off and reads -Wall as every warning there is.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$" OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    message(FATAL_ERROR
        "vkm_audio builds with GCC or Clang through a GNU-style driver, not ${CMAKE_CXX_COMPILER} "
        "(${CMAKE_CXX_COMPILER_ID}): set CMAKE_CXX_COMPILER to g++ or clang++; see README.md."
    )
endif()

message("[VKM_AUDIO] Building vkm_audio v${PROJECT_VERSION}")

# glm's types are in this library's API, so the library and the consumer must use the same copy.
foreach(_vkm_audio_required glm vkm_log)
    if(NOT TARGET ${_vkm_audio_required})
        message(FATAL_ERROR
            "vkm_audio requires the target '${_vkm_audio_required}', which the consuming project "
            "must add before add_subdirectory(vkmAudio); see README.md."
        )
    endif()
endforeach()

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/modules)

file(GLOB_RECURSE _vkm_audio_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/vkm_audio/*.cpp)

# Position-independent, so that a consumer can link it into a shared library of its own.
add_library(${PROJECT_NAME} STATIC ${_vkm_audio_sources})
set_target_properties(${PROJECT_NAME} PROPERTIES POSITION_INDEPENDENT_CODE ON)

# An include names the library: "vkm_audio/device.h".
target_include_directories(${PROJECT_NAME} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(${PROJECT_NAME} PUBLIC
    glm
    vkm_log
)

target_compile_features(${PROJECT_NAME} PUBLIC cxx_std_17)

# Private, so that only the library's own sources see miniaudio's header and its definitions.
target_link_libraries(${PROJECT_NAME} PRIVATE
    miniaudio
)

# Clang also checks the doc blocks, so a @param that names no parameter is an error.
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

# A fused multiply-add only where the source writes one, so every compiler rounds a gain or a ray the same way.
target_compile_options(${PROJECT_NAME} PRIVATE -ffp-contract=off)

target_compile_definitions(${PROJECT_NAME} PRIVATE
    VKM_LOG_SUFFIX="VKM-AUDIO"
)

option(VKM_AUDIO_BUILD_TESTS "Build the vkm_audio test suite" OFF)
if(VKM_AUDIO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
