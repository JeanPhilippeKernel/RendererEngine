# Parse version components and generate version.h
#
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)([-+](.*))?$" _ver_match "${ZENGINE_VERSION}")
set(ZENGINE_VERSION_MAJOR    ${CMAKE_MATCH_1})
set(ZENGINE_VERSION_MINOR    ${CMAKE_MATCH_2})
set(ZENGINE_VERSION_PATCH    ${CMAKE_MATCH_3})
set(ZENGINE_VERSION_PRERELEASE ${CMAKE_MATCH_5})

execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE ZENGINE_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT ZENGINE_GIT_HASH)
    set(ZENGINE_GIT_HASH "unknown")
endif()

if(ZENGINE_VERSION_PRERELEASE)
    set(ZENGINE_VERSION_FULL "${ZENGINE_VERSION_MAJOR}.${ZENGINE_VERSION_MINOR}.${ZENGINE_VERSION_PATCH}-${ZENGINE_VERSION_PRERELEASE}")
else()
    set(ZENGINE_VERSION_FULL "${ZENGINE_VERSION_MAJOR}.${ZENGINE_VERSION_MINOR}.${ZENGINE_VERSION_PATCH}")
endif()
math(EXPR ZENGINE_PIPELINE_CACHE_ENGINE_VERSION "(${ZENGINE_VERSION_MAJOR} << 22) | (${ZENGINE_VERSION_MINOR} << 12) | ${ZENGINE_VERSION_PATCH}")
message("-- Engine version: v${ZENGINE_VERSION_FULL}")

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/version.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/Core/version.h
    @ONLY
)

# Per-subsystem source globs — add platform-specific .cpp files by appending to
# the relevant variable inside the per-platform blocks further below, e.g.:
#   list(APPEND ZENGINE_SOURCES_WINDOWS
#       ${CMAKE_CURRENT_SOURCE_DIR}/Windows/Inputs/Platform/Win32/Win32Input.cpp)
#
file(GLOB_RECURSE ZENGINE_SOURCES_CORE CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/*.cpp
)
# The standalone yaml target owns the allocation bridge (no engine dependency).
list(REMOVE_ITEM ZENGINE_SOURCES_CORE ${CMAKE_CURRENT_SOURCE_DIR}/Core/Serialization/YAMLAllocation.cpp)
file(GLOB_RECURSE ZENGINE_SOURCES_ECS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/ECS/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_COOK CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Cook/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_GAMEPLAY CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Gameplay/*.cpp
)
# The optional Lua target owns the interpreter-dependent world implementation.
list(REMOVE_ITEM ZENGINE_SOURCES_GAMEPLAY
    ${CMAKE_CURRENT_SOURCE_DIR}/Gameplay/LuaFixedBehavior.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Gameplay/LuaLiveReload.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Gameplay/LuaScriptBackend.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Gameplay/LuaWorldBehavior.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_PROFILING CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Profiling/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_RENDERING CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Rendering/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_WINDOWS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Windows/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_APPLICATION CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Applications/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Layers/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Controllers/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_MANAGERS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Managers/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Serializers/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Importers/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_HELPERS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Helpers/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Logging/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_EVENT CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Event/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_INPUT CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Input/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_HARDWARE CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Hardwares/*.cpp
)
file(GLOB_RECURSE ZENGINE_SOURCES_UI CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/UI/*.cpp
)

if(APPLE)
    list(APPEND ZENGINE_SOURCES_CRASH_HANDLERS
        ${CMAKE_CURRENT_SOURCE_DIR}/CrashHandlers/CrashHandlerMacOS.mm
    )
    list(APPEND ZENGINE_SOURCES_CORE
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/VFS/Platform/VFSFSEventsWatcher.mm
    )
    list(APPEND ZENGINE_SOURCES_WINDOWS
        ${CMAKE_CURRENT_SOURCE_DIR}/Windows/Platform/MacOSFileDialog.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/Windows/Platform/MacOSAppIcon.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/Windows/Platform/MacOSTextInput.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/Windows/Platform/MacOSLiveResize.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/Windows/Platform/MacOSBitmap.mm
    )
elseif(${CMAKE_SYSTEM_NAME} STREQUAL "Windows")
    list(APPEND ZENGINE_SOURCES_CRASH_HANDLERS
        ${CMAKE_CURRENT_SOURCE_DIR}/CrashHandlers/CrashHandlerWindows.cpp
    )
elseif(${CMAKE_SYSTEM_NAME} STREQUAL "Linux")
    list(APPEND ZENGINE_SOURCES_CRASH_HANDLERS
        ${CMAKE_CURRENT_SOURCE_DIR}/CrashHandlers/CrashHandlerLinux.cpp
    )
else()
    message(WARNING "CrashHandler: unsupported platform '${CMAKE_SYSTEM_NAME}' — crash reporting disabled")
endif()

file(GLOB_RECURSE ZENGINE_RESOURCES  CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/../Resources/Shaders/*.*)

source_group(TREE ${PROJECT_SOURCE_DIR}/ZEngine PREFIX "Source Files" FILES
    ${ZENGINE_HEADERS}
    ${ZENGINE_SOURCES_COOK}
    ${ZENGINE_SOURCES_CORE}
    ${ZENGINE_SOURCES_PROFILING}
    ${ZENGINE_SOURCES_RENDERING}
    ${ZENGINE_SOURCES_WINDOWS}
    ${ZENGINE_SOURCES_APPLICATION}
    ${ZENGINE_SOURCES_MANAGERS}
    ${ZENGINE_SOURCES_HELPERS}
    ${ZENGINE_SOURCES_EVENT}
    ${ZENGINE_SOURCES_INPUT}
    ${ZENGINE_SOURCES_HARDWARE}
    ${ZENGINE_SOURCES_CRASH_HANDLERS}
    ${ZENGINE_SOURCES_UI}
)
source_group(TREE ${PROJECT_SOURCE_DIR}/../Resources PREFIX "Resources Files" FILES ${ZENGINE_RESOURCES})

# ZEngine source files
#
add_library(zEngineLib STATIC)
target_compile_features(zEngineLib PUBLIC cxx_std_20)

target_sources(zEngineLib PUBLIC FILE_SET HEADERS BASE_DIRS ${PROJECT_SOURCE_DIR})

target_sources(zEngineLib PRIVATE
    ${ZENGINE_SOURCES_COOK}
    ${ZENGINE_SOURCES_CORE}
    ${ZENGINE_SOURCES_ECS}
    ${ZENGINE_SOURCES_GAMEPLAY}
    ${ZENGINE_SOURCES_PROFILING}
    ${ZENGINE_SOURCES_RENDERING}
    ${ZENGINE_SOURCES_WINDOWS}
    ${ZENGINE_SOURCES_APPLICATION}
    ${ZENGINE_SOURCES_MANAGERS}
    ${ZENGINE_SOURCES_HELPERS}
    ${ZENGINE_SOURCES_EVENT}
    ${ZENGINE_SOURCES_INPUT}
    ${ZENGINE_SOURCES_HARDWARE}
    ${ZENGINE_SOURCES_CRASH_HANDLERS}
    ${ZENGINE_SOURCES_UI}
    ${CMAKE_CURRENT_SOURCE_DIR}/Engine.cpp
)

# Tracy profiling integration
#
if(ZENGINE_TRACY)
    target_compile_definitions(zEngineLib PRIVATE ZENGINE_TRACY=1)
endif()

# Editor-only engine code.
option(ZENGINE_BUILD_EDITOR "Compile editor-only engine code" ON)
if (ZENGINE_BUILD_EDITOR)
    target_compile_definitions(zEngineLib PUBLIC ZENGINE_EDITOR=1)
endif()
if (ZENGINE_ENABLE_CAMERA_CUT_PROBE)
    target_compile_definitions(zEngineLib PUBLIC ZENGINE_ENABLE_CAMERA_CUT_PROBE=1)
endif()

# Logging defaults
# it expands in
# ZENGINE_LOG_LEVEL_${CHANNEL}=ZENGINE_LOG_LEVEL_${ZENGINE_LOG_LEVEL_${CHANNEL}} => ZENGINE_LOG_LEVEL_ENGINE=ZENGINE_LOG_LEVEL_WARN
foreach(CHANNEL IN ITEMS ENGINE ECS RENDER PHYSICS AUDIO NETWORK VFS ASSET UI GAME)
    target_compile_definitions(zEngineLib PUBLIC
        ZENGINE_LOG_LEVEL_${CHANNEL}=ZENGINE_LOG_LEVEL_${ZENGINE_LOG_LEVEL_${CHANNEL}})
endforeach()

target_compile_definitions (zEngineLib
    PRIVATE
        ZENGINE_PIPELINE_CACHE_ENGINE_VERSION=${ZENGINE_PIPELINE_CACHE_ENGINE_VERSION}
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:ZENGINE_CRASH_HANDLER_ENABLED=1>
        $<$<CONFIG:Release>:ZENGINE_RELEASE=1>
        $<$<CONFIG:RelWithDebInfo>:ZENGINE_RELWITHDEBINFO=1>
        $<$<CONFIG:Debug>:ENABLE_VULKAN_VALIDATION_LAYER>
        $<$<CONFIG:Debug>:VMA_DEBUG_MARGIN=16>
        $<$<CONFIG:Debug>:VMA_DEBUG_DETECT_CORRUPTION=1>
	PUBLIC
		$<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:ZENGINE_PROFILING=1>
		ZENGINE_PLATFORM
)

target_link_libraries (zEngineLib PUBLIC imported::ZEngine_External_Dependencies)

if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
	target_link_libraries (zEngineLib PUBLIC imported::cppwinrt_headers WindowsApp.lib DbgHelp.lib User32.lib Ole32.lib Shell32.lib Uuid.lib)
    target_link_libraries(zEngineLib PRIVATE Imm32.lib Comctl32.lib Gdi32.lib)
    target_compile_definitions(zEngineLib PUBLIC NOMINMAX GLFW_EXPOSE_NATIVE_WIN32)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(zEngineLib PUBLIC stdc++fs dl)
    # GLFW 3.5 includes both backends and selects the active session at runtime.
    # The file-dialog layer needs both native window types for correct parenting.
    target_compile_definitions(zEngineLib PUBLIC GLFW_EXPOSE_NATIVE_X11 GLFW_EXPOSE_NATIVE_WAYLAND)

    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
    pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
    pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb)
    find_package(X11 REQUIRED)
    target_link_libraries(zEngineLib PRIVATE PkgConfig::GIO PkgConfig::WAYLAND_CLIENT PkgConfig::XCB X11::X11)

    find_program(WAYLAND_SCANNER_EXECUTABLE NAMES wayland-scanner REQUIRED)
    foreach(protocol IN ITEMS xdg-foreign-unstable-v2 text-input-unstable-v3)
        set(protocol_xml ${CMAKE_CURRENT_SOURCE_DIR}/Windows/Platform/${protocol}.xml)
        set(protocol_header ${CMAKE_CURRENT_BINARY_DIR}/${protocol}-client-protocol.h)
        set(protocol_code ${CMAKE_CURRENT_BINARY_DIR}/${protocol}-protocol.c)
        add_custom_command(
            OUTPUT ${protocol_header} ${protocol_code}
            COMMAND ${WAYLAND_SCANNER_EXECUTABLE} client-header ${protocol_xml} ${protocol_header}
            COMMAND ${WAYLAND_SCANNER_EXECUTABLE} private-code ${protocol_xml} ${protocol_code}
            DEPENDS ${protocol_xml}
            VERBATIM
        )
        target_sources(zEngineLib PRIVATE ${protocol_header} ${protocol_code})
    endforeach()
    target_include_directories(zEngineLib PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
elseif (CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_link_libraries(zEngineLib PRIVATE "-lobjc" "-framework AppKit" "-framework CoreGraphics" "-framework CoreServices" "-framework QuartzCore")
    target_compile_definitions(zEngineLib PUBLIC GLFW_EXPOSE_NATIVE_COCOA)
endif()

# The interpreter is optional; create its engine integration only when fetched.
if(TARGET ze_lua)
    add_subdirectory(Gameplay)
endif()
