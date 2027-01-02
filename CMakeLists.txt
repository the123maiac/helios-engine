cmake_minimum_required(VERSION 3.24)

# Allow FetchContent_Populate for source-only ImGui/ImGuizmo repos on CMake 3.30+
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()

project(HeliosEngine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Match MSVC /MD (/MDd) across all targets including JoltPhysics
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# Keep outputs organized inside build dir
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# ------------------------------------------------------------------------------
# Dependencies (FetchContent, shallow clones, zero bloated samples/tests)
# ------------------------------------------------------------------------------
include(${CMAKE_SOURCE_DIR}/cmake/Dependencies.cmake)

# ------------------------------------------------------------------------------
# Shader Compilation (GLSL 460 -> SPIR-V Vulkan 1.3 via glslc)
# ------------------------------------------------------------------------------
find_program(GLSLC_EXECUTABLE
    NAMES glslc
    HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
    REQUIRED
)
message(STATUS "Helios: using glslc at ${GLSLC_EXECUTABLE}")

file(GLOB_RECURSE HELIOS_SHADER_COMMON CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/shaders/*.glsl"
)
file(GLOB_RECURSE HELIOS_SHADER_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/shaders/*.vert"
    "${CMAKE_SOURCE_DIR}/src/shaders/*.frag"
    "${CMAKE_SOURCE_DIR}/src/shaders/*.comp"
)

set(HELIOS_SHADER_OUTPUTS "")
foreach(SHADER_SRC IN LISTS HELIOS_SHADER_SOURCES)
    file(RELATIVE_PATH SHADER_REL "${CMAKE_SOURCE_DIR}/src/shaders" "${SHADER_SRC}")
    set(SHADER_OUT "${CMAKE_BINARY_DIR}/shaders/${SHADER_REL}.spv")
    get_filename_component(SHADER_OUT_DIR "${SHADER_OUT}" DIRECTORY)
    add_custom_command(
        OUTPUT "${SHADER_OUT}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT_DIR}"
        COMMAND "${GLSLC_EXECUTABLE}" --target-env=vulkan1.3 -O -I "${CMAKE_SOURCE_DIR}/src/shaders" "${SHADER_SRC}" -o "${SHADER_OUT}"
        DEPENDS "${SHADER_SRC}" ${HELIOS_SHADER_COMMON}
        COMMENT "Compiling shader ${SHADER_REL}"
        VERBATIM
    )
    list(APPEND HELIOS_SHADER_OUTPUTS "${SHADER_OUT}")
endforeach()

add_custom_target(helios_shaders ALL DEPENDS ${HELIOS_SHADER_OUTPUTS})

# ------------------------------------------------------------------------------
# Engine & Standalone Runtime Sources
# ------------------------------------------------------------------------------
file(GLOB_RECURSE HELIOS_COMMON_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/core/*.cpp"
    "${CMAKE_SOURCE_DIR}/src/renderer/*.cpp"
    "${CMAKE_SOURCE_DIR}/src/systems/*.cpp"
)
file(GLOB_RECURSE HELIOS_EDITOR_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/editor/*.cpp"
)
file(GLOB_RECURSE HELIOS_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/*.hpp"
    "${CMAKE_SOURCE_DIR}/src/*.h"
)

# Target names vary slightly across older/newer Luau versions; link safely.
set(HELIOS_LUAU_LIBS Luau.Compiler Luau.VM Luau.Ast)
if(TARGET Luau.Common)
    list(APPEND HELIOS_LUAU_LIBS Luau.Common)
endif()

set(HELIOS_COMMON_LIBS
    glfw
    glm::glm
    volk
    GPUOpen::VulkanMemoryAllocator
    nlohmann_json::nlohmann_json
    stb_headers
    tinygltf_headers
    imgui_lib
    Jolt
    miniaudio_headers
    ${HELIOS_LUAU_LIBS}
)

function(helios_configure_target TARGET_NAME)
    add_dependencies(${TARGET_NAME} helios_shaders)
    target_include_directories(${TARGET_NAME} PRIVATE
        "${CMAKE_SOURCE_DIR}/src"
        "${Vulkan_INCLUDE_DIRS}"
    )
    target_compile_definitions(${TARGET_NAME} PRIVATE
        GLM_FORCE_RADIANS
        GLM_FORCE_DEPTH_ZERO_TO_ONE
        GLM_ENABLE_EXPERIMENTAL
        VK_NO_PROTOTYPES
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_WARNINGS
    )
    if(MSVC)
        target_compile_options(${TARGET_NAME} PRIVATE
            /utf-8
            /W3
            /MP
            /EHsc
            $<$<CONFIG:Release>:/O2>
        )
    else()
        target_compile_options(${TARGET_NAME} PRIVATE -Wall -Wextra)
    endif()
    target_link_libraries(${TARGET_NAME} PRIVATE ${HELIOS_COMMON_LIBS})
    if(WIN32)
        target_link_libraries(${TARGET_NAME} PRIVATE ws2_32)
    endif()
endfunction()

# Full Editor executable
add_executable(helios_engine ${HELIOS_COMMON_SOURCES} ${HELIOS_EDITOR_SOURCES} "${CMAKE_SOURCE_DIR}/src/main.cpp" ${HELIOS_HEADERS})
helios_configure_target(helios_engine)
target_link_libraries(helios_engine PRIVATE imguizmo_lib)
if(WIN32)
    target_link_libraries(helios_engine PRIVATE winhttp comdlg32)
endif()

# Lightweight Standalone Player Runtime executable (zero Editor dockspace / ImGuizmo)
add_executable(helios_runtime ${HELIOS_COMMON_SOURCES} "${CMAKE_SOURCE_DIR}/src/runtime_main.cpp" ${HELIOS_HEADERS})
helios_configure_target(helios_runtime)
target_compile_definitions(helios_runtime PRIVATE HELIOS_RUNTIME_ONLY)

# Copy assets/ next to binary so scripts/scenes/prefabs resolve directly at runtime.
if(EXISTS "${CMAKE_SOURCE_DIR}/assets")
    add_custom_command(TARGET helios_engine POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets"
            "$<TARGET_FILE_DIR:helios_engine>/assets"
        COMMENT "Copying assets to output directory"
    )
endif()
