add_executable(TetragramaTests EditorActions_test.cpp FolderTreeCache_test.cpp AssetImporterPanel_test.cpp HierarchyPanel_test.cpp InspectorPanel_test.cpp UIWidgetMetrics_test.cpp ZUILayerInput_test.cpp ZUISettings_test.cpp SelectionModel_test.cpp EditorHistory_test.cpp EditorSession_test.cpp EditorIntegration_test.cpp EditorSceneIO_test.cpp EditorSceneSettings_test.cpp EditorSceneChange_test.cpp EditorScenePrompt_test.cpp EditorSceneCandidate_test.cpp GizmoDebugFrame_test.cpp GizmoHitTest_test.cpp GizmoState_test.cpp GizmoFrameBuilder_test.cpp GizmoViewport_test.cpp GizmoTranslation_test.cpp GizmoRotation_test.cpp GizmoValuePill_test.cpp EditorMeshDrop_test.cpp)
target_sources(TetragramaTests PRIVATE GizmoScale_test.cpp)
target_sources(TetragramaTests PRIVATE GizmoPivot_test.cpp)
target_sources(TetragramaTests PRIVATE GizmoLight_test.cpp)
target_sources(TetragramaTests PRIVATE GizmoCamera_test.cpp)
target_sources(TetragramaTests PRIVATE SelectedRootCache_test.cpp)
target_sources(TetragramaTests PRIVATE GizmoBatch_test.cpp)
target_sources(TetragramaTests PRIVATE EditorGrid_test.cpp)
target_sources(TetragramaTests PRIVATE EditorPlayCoordinator_test.cpp)
target_sources(TetragramaTests PRIVATE EditorRenderHandoff_test.cpp)
target_sources(TetragramaTests PRIVATE GizmoGrid_test.cpp)
target_sources(TetragramaTests PRIVATE ThumbnailService_test.cpp)
target_sources(TetragramaTests PRIVATE DirectoryListing_test.cpp)
target_link_libraries(TetragramaTests PRIVATE Tetragrama GTest::gtest_main)

# Reconstruction fixtures and their callees can exceed the Windows default
# thread stack. Reserve virtual address space; pages commit only as used.
if(MSVC)
    target_link_options(TetragramaTests PRIVATE /STACK:8388608)
endif()

# Explicit real-editor smoke/soak runner. Not a CTest fixture: it requires a
# desktop Vulkan session, packaged engine assets and a caller-owned project.
add_executable(SceneLifecycleProcess EXCLUDE_FROM_ALL SceneLifecycleProcess.cpp)
target_link_libraries(SceneLifecycleProcess PRIVATE Tetragrama)
add_executable(PlayLifecycleProcess EXCLUDE_FROM_ALL PlayLifecycleProcess.cpp)
target_link_libraries(PlayLifecycleProcess PRIVATE Tetragrama)
add_executable(SceneLifetimeFixtureProcess EXCLUDE_FROM_ALL SceneLifetimeFixtureProcess.cpp)
target_link_libraries(SceneLifetimeFixtureProcess PRIVATE zEngineLib)
if(APPLE)
    set_target_properties(TetragramaTests PROPERTIES INSTALL_RPATH "@loader_path/../lib")
else()
    set_target_properties(TetragramaTests PROPERTIES INSTALL_RPATH "${CMAKE_INSTALL_PREFIX}/lib")
endif()
install(TARGETS TetragramaTests RUNTIME DESTINATION tests)
zengine_sign_installed_target(TetragramaTests tests)
if(APPLE)
    add_custom_command(TARGET TetragramaTests POST_BUILD
        COMMAND codesign --force --sign - $<TARGET_FILE:TetragramaTests>)
endif()
if(BUILD_TESTING)
    include(GoogleTest)
    gtest_discover_tests(TetragramaTests)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME SceneLifecycleEvidenceTests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/scene/unit/test_scene_lifecycle.py")
        add_test(NAME SceneCaptureComparisonTests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/scene/unit/test_scene_capture.py")
        add_test(NAME CookedRuntimeTraceEvidenceTests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/scene/unit/test_cooked_runtime_trace.py")
        add_test(NAME PlayTraceEvidenceTests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/scene/unit/test_play_trace.py")
    endif()
endif()
