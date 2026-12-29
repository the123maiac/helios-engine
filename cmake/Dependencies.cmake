include(FetchContent)

set(FETCHCONTENT_QUIET ON)

# Ensure Vulkan SDK headers are discovered before volk/VMA/ImGui
find_package(Vulkan REQUIRED)

# ------------------------------------------------------------------------------
# GLFW 3.4
# ------------------------------------------------------------------------------
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# GLM 1.0.1
# ------------------------------------------------------------------------------
set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLM_BUILD_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG        1.0.1
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# Volk (Vulkan meta-loader)
# ------------------------------------------------------------------------------
set(VOLK_STATIC_DEFINES VK_USE_PLATFORM_WIN32_KHR CACHE STRING "" FORCE)
set(VOLK_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    volk
    GIT_REPOSITORY https://github.com/zeux/volk.git
    GIT_TAG        vulkan-sdk-1.3.296.0
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# Vulkan Memory Allocator (VMA 3.1.0)
# ------------------------------------------------------------------------------
set(VMA_BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(VMA_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    vma
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG        v3.1.0
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# nlohmann/json 3.11.3
# ------------------------------------------------------------------------------
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# stb (header-only image load/write)
# ------------------------------------------------------------------------------
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# tinygltf v2.9.3 (header-only, wired to stb + nlohmann_json)
# ------------------------------------------------------------------------------
set(TINYGLTF_HEADER_ONLY ON CACHE BOOL "" FORCE)
set(TINYGLTF_INSTALL OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_LOADER_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_GL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_VALIDATOR_EXAMPLE OFF CACHE BOOL "" FORCE)
set(TINYGLTF_BUILD_BUILDER_EXAMPLE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    tinygltf
    GIT_REPOSITORY https://github.com/syoyo/tinygltf.git
    GIT_TAG        v2.9.3
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# Dear ImGui (docking branch) + ImGuizmo
# ------------------------------------------------------------------------------
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        docking
    GIT_SHALLOW    TRUE
)

FetchContent_Declare(
    imguizmo
    GIT_REPOSITORY https://github.com/CedricGuillemet/ImGuizmo.git
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# Jolt Physics v5.1.0
# ------------------------------------------------------------------------------
set(BUILD_SHARED_LIBS               OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS             OFF CACHE BOOL "" FORCE)
set(TARGET_UNIT_TESTS               OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD              OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST         OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES                  OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER                   OFF CACHE BOOL "" FORCE)
set(CPP_EXCEPTIONS_ENABLED          ON  CACHE BOOL "" FORCE)
set(DOUBLE_PRECISION                OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION    OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(CROSS_PLATFORM_DETERMINISTIC    OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.1.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  Build
)

# ------------------------------------------------------------------------------
# miniaudio 0.11.21 (header-only)
# ------------------------------------------------------------------------------
set(MINIAUDIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MINIAUDIO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(MINIAUDIO_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG        0.11.21
    GIT_SHALLOW    TRUE
)

# ------------------------------------------------------------------------------
# Luau scripting VM
# ------------------------------------------------------------------------------
set(LUAU_BUILD_CLI   OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB   OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    luau
    GIT_REPOSITORY https://github.com/luau-lang/luau.git
    GIT_SHALLOW    TRUE
)

# Populate all dependencies cleanly
FetchContent_MakeAvailable(
    glfw
    glm
    volk
    vma
    nlohmann_json
    stb
    tinygltf
    JoltPhysics
    miniaudio
    luau
)

# Populate source-only repos (imgui & imguizmo) and define static libs manually.
FetchContent_Populate(imgui)
FetchContent_Populate(imguizmo)

# stb header-only interface target
if (NOT TARGET stb_headers)
    add_library(stb_headers INTERFACE)
    target_include_directories(stb_headers INTERFACE ${stb_SOURCE_DIR})
endif()

# tinygltf header-only interface target (uses stb + nlohmann_json)
if (NOT TARGET tinygltf_headers)
    add_library(tinygltf_headers INTERFACE)
    target_include_directories(tinygltf_headers INTERFACE ${tinygltf_SOURCE_DIR})
    target_compile_definitions(tinygltf_headers INTERFACE
        TINYGLTF_USE_CPP14
    )
    target_link_libraries(tinygltf_headers INTERFACE stb_headers nlohmann_json::nlohmann_json)
endif()

# miniaudio header-only interface target
if (NOT TARGET miniaudio_headers)
    add_library(miniaudio_headers INTERFACE)
    target_include_directories(miniaudio_headers INTERFACE ${miniaudio_SOURCE_DIR})
endif()

# Dear ImGui static library (core + GLFW + Vulkan w/ volk)
if (NOT TARGET imgui_lib)
    add_library(imgui_lib STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
    )
    target_include_directories(imgui_lib PUBLIC
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
        ${Vulkan_INCLUDE_DIRS}
    )
    target_compile_definitions(imgui_lib PUBLIC
        IMGUI_IMPL_VULKAN_USE_VOLK
        VK_NO_PROTOTYPES
    )
    target_link_libraries(imgui_lib PUBLIC glfw volk)
endif()

# ImGuizmo static library
if (NOT TARGET imguizmo_lib)
    add_library(imguizmo_lib STATIC
        ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp
    )
    target_include_directories(imguizmo_lib PUBLIC
        ${imguizmo_SOURCE_DIR}/src
    )
    target_link_libraries(imguizmo_lib PUBLIC imgui_lib)
endif()
