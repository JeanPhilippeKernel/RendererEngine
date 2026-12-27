# Lua integration is kept separate from the core engine and the Lua dependency.
add_library(ze_gameplay_lua STATIC
    LuaFixedBehavior.cpp
    LuaLiveReload.cpp
    LuaScriptBackend.cpp
    LuaWorldBehavior.cpp
)
target_link_libraries(ze_gameplay_lua PUBLIC zEngineLib ze_lua)
target_compile_features(ze_gameplay_lua PRIVATE cxx_std_20)
