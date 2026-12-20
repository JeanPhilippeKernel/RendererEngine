# Compile only the interpreter and auxiliary API, not the CLI or standard libraries.
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(ze_fixture_lua_source
    URL https://www.lua.org/ftp/lua-5.4.9.tar.gz
    URL_HASH SHA256=2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6)
FetchContent_MakeAvailable(ze_fixture_lua_source)

set(_lua_sources
    lapi.c lauxlib.c lcode.c lctype.c ldebug.c ldo.c ldump.c lfunc.c lgc.c
    llex.c lmem.c lobject.c lopcodes.c lparser.c lstate.c lstring.c ltable.c
    ltm.c lundump.c lvm.c lzio.c)
list(TRANSFORM _lua_sources PREPEND "${ze_fixture_lua_source_SOURCE_DIR}/src/")
add_library(ze_gameplay_lua STATIC ${_lua_sources}
    "${CMAKE_SOURCE_DIR}/ZEngine/ZEngine/Gameplay/LuaFixedBehavior.cpp"
    "${CMAKE_SOURCE_DIR}/ZEngine/ZEngine/Gameplay/LuaWorldBehavior.cpp")
target_include_directories(ze_gameplay_lua SYSTEM PUBLIC "${ze_fixture_lua_source_SOURCE_DIR}/src")
target_link_libraries(ze_gameplay_lua PRIVATE zEngineLib)
target_compile_features(ze_gameplay_lua PRIVATE cxx_std_20)
set_target_properties(ze_gameplay_lua PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES)
if(UNIX AND NOT APPLE)
    target_link_libraries(ze_gameplay_lua PUBLIC m)
endif()
install(FILES "${ze_fixture_lua_source_SOURCE_DIR}/doc/readme.html"
    DESTINATION share/zengine/licenses RENAME Lua-5.4.html)
