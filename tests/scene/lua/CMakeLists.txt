add_library(ze_gameplay_fixture_lua INTERFACE)
target_link_libraries(ze_gameplay_fixture_lua INTERFACE ze_gameplay_lua)
target_compile_definitions(ze_gameplay_fixture_lua INTERFACE ZENGINE_LUA_MOVEMENT_FIXTURE)

add_executable(GameplayLuaFixtureTests LuaMovement_test.cpp LuaScriptBackend_test.cpp LuaWorldBackend_test.cpp)
target_compile_definitions(GameplayLuaFixtureTests PRIVATE
    ZENGINE_LUA_SAMPLE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/movement.lua"
    ZENGINE_LUA_COLLECT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/collect.lua"
    ZENGINE_LUA_PICKUP_PATH="${CMAKE_CURRENT_SOURCE_DIR}/pickup.lua")
target_compile_features(GameplayLuaFixtureTests PRIVATE cxx_std_20)
target_include_directories(GameplayLuaFixtureTests PRIVATE "${CMAKE_SOURCE_DIR}/ZEngine")
target_link_libraries(GameplayLuaFixtureTests PRIVATE ze_gameplay_fixture_lua GTest::gtest_main)
add_test(NAME GameplayLuaFixtureTests COMMAND GameplayLuaFixtureTests)
set_tests_properties(GameplayLuaFixtureTests PROPERTIES TIMEOUT 15)
