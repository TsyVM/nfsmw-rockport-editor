cmake_minimum_required(VERSION 3.25)
project(NFSMW_MapEditor CXX)

# Issue #38 fix: ASan + UBSan configuration for debug builds.
# Enable with: cmake -DENABLE_SANITIZERS=ON
option(ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviourSanitizer" OFF)
if(ENABLE_SANITIZERS AND NOT MSVC)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
    message(STATUS "Sanitizers: ASan + UBSan enabled")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- Options ------------------------------------------------------------------
option(NFSMW_BUILD_GUI "Build the GUI editor (needs GLFW/ImGui/glad)" ON)
option(NFSMW_BUILD_CLI "Build the MapCLI verification tool"           ON)

# --- vcpkg integration ----------------------------------------------------------
# Set VCPKG_ROOT or pass -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake
if(DEFINED ENV{VCPKG_ROOT} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "")
endif()

# --- Output directories ---------------------------------------------------------
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# --- Core dependencies (header-only / lightweight) ------------------------------
find_package(glm CONFIG QUIET)
if(NOT TARGET glm::glm)
    find_path(GLM_INCLUDE_DIR glm/glm.hpp)
    if(NOT GLM_INCLUDE_DIR)
        message(FATAL_ERROR "glm not found (vcpkg: glm / apt: libglm-dev)")
    endif()
    add_library(glm_headers INTERFACE)
    target_include_directories(glm_headers INTERFACE ${GLM_INCLUDE_DIR})
    add_library(glm::glm ALIAS glm_headers)
endif()

find_package(spdlog CONFIG QUIET)
if(NOT TARGET spdlog::spdlog)
    find_path(SPDLOG_INCLUDE_DIR spdlog/spdlog.h)
    if(NOT SPDLOG_INCLUDE_DIR)
        message(FATAL_ERROR "spdlog not found (vcpkg: spdlog / apt: libspdlog-dev)")
    endif()
    add_library(spdlog_headers INTERFACE)
    target_include_directories(spdlog_headers INTERFACE ${SPDLOG_INCLUDE_DIR})
    # Header-only mode with the bundled fmt (do NOT define SPDLOG_FMT_EXTERNAL).
    add_library(spdlog::spdlog ALIAS spdlog_headers)
endif()

find_package(nlohmann_json CONFIG QUIET)
if(NOT TARGET nlohmann_json::nlohmann_json)
    find_path(NLOHMANN_INCLUDE_DIR nlohmann/json.hpp)
    if(NOT NLOHMANN_INCLUDE_DIR)
        message(FATAL_ERROR "nlohmann-json not found (vcpkg: nlohmann-json / apt: nlohmann-json3-dev)")
    endif()
    add_library(nlohmann_headers INTERFACE)
    target_include_directories(nlohmann_headers INTERFACE ${NLOHMANN_INCLUDE_DIR})
    add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_headers)
endif()

# --- nfsmw_core: file formats + editor logic (no GL dependencies) ---------------
set(CORE_SOURCES
    src/core/ChunkReader.cpp
    src/core/BINFile.cpp
    src/core/LZCDecompressor.cpp
    src/core/VaultFile.cpp
    src/core/StringHash.cpp
    src/core/KnownNames.cpp
    src/core/FxAttributes.cpp
    src/core/FlagReference.cpp
    src/core/GameInstall.cpp
    src/core/AppConfig.cpp
    src/core/EmitterVault.cpp
    src/core/AttribSchema.cpp
    src/core/Logger.cpp
)

set(FORMAT_SOURCES
    src/formats/SolidList.cpp
    src/formats/TPKBlock.cpp
    src/formats/StreamBundle.cpp
    src/formats/TrackStreamingSections.cpp
    src/formats/ScenerySection.cpp
    src/formats/WorldCollision.cpp
    src/formats/EventTriggers.cpp
    src/formats/TrafficPath.cpp
    src/formats/TroughBoundary.cpp
    src/formats/MiniMap.cpp
    src/formats/WorldMapData.cpp
)

set(EDITOR_CORE_SOURCES
    src/editor/Scene.cpp
    src/editor/SceneObject.cpp
    src/editor/UndoStack.cpp
    src/editor/SelectionManager.cpp
    src/editor/ValidationSystem.cpp
    src/editor/Exporter.cpp
    src/editor/ProjectFile.cpp
)

add_library(nfsmw_core STATIC
    ${CORE_SOURCES}
    ${FORMAT_SOURCES}
    ${EDITOR_CORE_SOURCES}
)

target_include_directories(nfsmw_core PUBLIC ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(nfsmw_core PUBLIC
    glm::glm
    spdlog::spdlog
    nlohmann_json::nlohmann_json
)

if(MSVC)
    target_compile_options(nfsmw_core PRIVATE
        /W4 /WX /permissive-
        $<$<CXX_COMPILER_ID:MSVC>:/d2SSAOptimizer->
    )
else()
    target_compile_options(nfsmw_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# --- MapCLI: headless verification tool -----------------------------------------
if(NFSMW_BUILD_CLI)
    add_executable(MapCLI tools/mapcli.cpp)
    target_link_libraries(MapCLI PRIVATE nfsmw_core)
    if(MSVC)
        target_compile_options(MapCLI PRIVATE /W4 /WX /permissive- /d2SSAOptimizer-)
    else()
        target_compile_options(MapCLI PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()

# --- MapEditor: GUI application --------------------------------------------------
if(NFSMW_BUILD_GUI)
    find_package(glfw3 CONFIG REQUIRED)
    find_package(glad CONFIG QUIET)

    # --- VanGUI (Dear ImGui 1.92.9 fork) — the editor's UI toolkit ----------
    # Enable the GLFW + OpenGL3 backends and the misc modules the editor uses,
    # then pull in vendor/VanGUI which exposes the targets below. VanGUI is
    # C++23 (propagated PUBLIC via cxx_std_23) so MapEditor builds as C++23;
    # nfsmw_core stays C++20. The C++23 module + Test sub-targets self-disable
    # because this parent project's CMAKE_CXX_STANDARD is 20.
    if(EXISTS ${CMAKE_SOURCE_DIR}/vendor/VanGUI/vangui.cpp)
        set(VANGUI_BACKEND_GLFW    ON  CACHE BOOL "" FORCE)
        set(VANGUI_BACKEND_OPENGL3 ON  CACHE BOOL "" FORCE)
        set(VANGUI_MISC_ANIM       ON  CACHE BOOL "" FORCE)  # required by LOADING/PANELS
        set(VANGUI_MISC_LOADING    ON  CACHE BOOL "" FORCE)
        set(VANGUI_MISC_NOTIFY     ON  CACHE BOOL "" FORCE)
        set(VANGUI_MISC_THEMES     ON  CACHE BOOL "" FORCE)
        set(VANGUI_MISC_PANELS     ON  CACHE BOOL "" FORCE)
        set(VANGUI_MISC_COMMAND_PALETTE ON CACHE BOOL "" FORCE) # Ctrl+K palette
        set(VANGUI_MISC_SHORTCUTS  ON  CACHE BOOL "" FORCE)      # chord registry
        add_subdirectory(vendor/VanGUI)
    else()
        message(FATAL_ERROR "VanGUI not found at vendor/VanGUI (expected vendor/VanGUI/vangui.cpp)")
    endif()

    # Vendored glad fallback (vendor/glad/{include,src/glad.c})
    if(NOT TARGET glad::glad)
        if(EXISTS ${CMAKE_SOURCE_DIR}/vendor/glad/src/glad.c)
            add_library(glad_vendored STATIC vendor/glad/src/glad.c)
            target_include_directories(glad_vendored PUBLIC ${CMAKE_SOURCE_DIR}/vendor/glad/include)
            add_library(glad::glad ALIAS glad_vendored)
        else()
            message(FATAL_ERROR "glad not found (vcpkg: glad, or vendor it at vendor/glad)")
        endif()
    endif()

    set(RENDERER_SOURCES
        src/renderer/Viewport.cpp
        src/renderer/MeshRenderer.cpp
        src/renderer/ThumbnailCache.cpp
        src/renderer/ShaderProgram.cpp
        src/renderer/ShaderLibrary.cpp
        src/renderer/PostProcess.cpp
        src/renderer/OrbitCamera.cpp
        src/renderer/TextureManager.cpp
        src/renderer/Grid.cpp
        src/renderer/DebugOverlay.cpp
    )

    set(UI_SOURCES
        src/ui/MainWindow.cpp
        src/ui/Theme.cpp
        src/ui/AssetLibraryPanel.cpp
        src/ui/GameplayPanel.cpp
        src/ui/EmitterPanel.cpp
        src/ui/VaultPanel.cpp
        src/ui/TextureBrowserPanel.cpp
        src/ui/OutlinerPanel.cpp
        src/ui/PropertiesPanel.cpp
        src/ui/ViewportPanel.cpp
        src/ui/MenuBar.cpp
        src/ui/StatusBar.cpp
        src/ui/ToolPanels.cpp
        src/ui/FileDialog.cpp
    )

    add_executable(MapEditor
        src/main.cpp
        src/editor/TransformGizmo.cpp
        ${RENDERER_SOURCES}
        ${UI_SOURCES}
    )

    target_link_libraries(MapEditor PRIVATE
        nfsmw_core
        glfw
        glad::glad
        vangui
        vangui_backend_glfw
        vangui_backend_opengl3
        vangui_notify
        vangui_themes
        vangui_loading
        vangui_panels
        vangui_command_palette
        vangui_shortcuts
    )

    # The glad loader provides all GL symbols; keep GLFW from pulling GL/gl.h.
    target_compile_definitions(MapEditor PRIVATE GLFW_INCLUDE_NONE)

    if(WIN32)
        target_compile_definitions(MapEditor PRIVATE NFSMW_PLATFORM_WINDOWS=1)
        target_link_libraries(MapEditor PRIVATE opengl32 dwmapi)
        # GUI subsystem in Release (no console window), but keep the standard
        # main() entry point so the link succeeds.
        set_target_properties(MapEditor PROPERTIES WIN32_EXECUTABLE "$<CONFIG:Release>")
        if(MSVC)
            target_link_options(MapEditor PRIVATE "$<$<CONFIG:Release>:/ENTRY:mainCRTStartup>")
        endif()
    elseif(UNIX)
        target_link_libraries(MapEditor PRIVATE GL ${CMAKE_DL_LIBS} pthread)
    endif()

    if(MSVC)
        target_compile_options(MapEditor PRIVATE /W4 /WX /permissive- /d2SSAOptimizer-)
    else()
        target_compile_options(MapEditor PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    # Copy assets next to the binary if present.
    if(EXISTS ${CMAKE_SOURCE_DIR}/assets)
        add_custom_command(TARGET MapEditor POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${CMAKE_SOURCE_DIR}/assets
                $<TARGET_FILE_DIR:MapEditor>/assets
            COMMENT "Copying assets...")
    endif()
endif()
