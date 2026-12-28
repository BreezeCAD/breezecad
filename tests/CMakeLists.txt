add_executable(bz_tests
    main.cpp
    app/DimensionArrangeTests.cpp
    app/DimensionLayoutTests.cpp
    app/NewTemplatesTests.cpp
    app/SettingsTests.cpp
    app/GestureTests.cpp
    app/TouchTextTests.cpp
    app/SectionTests.cpp
    app/ExtrudeDirectionTests.cpp
    app/ProjectIntoTests.cpp
    app/DrawingRecoveryTests.cpp
    app/RecoveryStoreTests.cpp
    ${PROJECT_SOURCE_DIR}/src/app/AutosaveStore.cpp
    ${PROJECT_SOURCE_DIR}/src/app/drawing/DrawingState.cpp
    # The app is an executable; its OCCT-free pieces are compiled in directly.
    ${PROJECT_SOURCE_DIR}/src/app/Format.cpp
    ${PROJECT_SOURCE_DIR}/src/app/NewTemplates.cpp
    ${PROJECT_SOURCE_DIR}/src/app/sketch/DimensionArrange.cpp
    ${PROJECT_SOURCE_DIR}/src/app/sketch/DimensionLayout.cpp
    ${PROJECT_SOURCE_DIR}/src/app/Settings.cpp
    ${PROJECT_SOURCE_DIR}/src/app/mobile/Gestures.cpp
    ${PROJECT_SOURCE_DIR}/src/app/mobile/TouchText.cpp
    ${PROJECT_SOURCE_DIR}/src/app/features/ExtrudeDirection.cpp
    drawing/BalloonTests.cpp
    drawing/DimensionTests.cpp
    drawing/DrawingTests.cpp
    drawing/DxfTests.cpp
    drawing/DrawingViewTests.cpp
    drawing/PdfTests.cpp
    drawing/SectionTests.cpp
    drawing/SpecificationTests.cpp
    assembly/AssemblyFileTests.cpp
    assembly/HandoffTests.cpp
    assembly/InventorConstraintsTests.cpp
    assembly/PartsBesideTests.cpp
    assembly/ProjectPackTests.cpp
    assembly/RotationAnglesTests.cpp
    assembly/SolverTests.cpp
    core/ArabicTextTests.cpp
    core/CrashCodeTests.cpp
    core/MathTests.cpp
    core/ExpressionTests.cpp
    core/FaultGuardTests.cpp
    core/FoldersTests.cpp
    core/I18nTests.cpp
    core/ImageTests.cpp
    core/PathTextTests.cpp
    core/SourceRulesTests.cpp
    app/TransientUiTests.cpp
    document/AppearanceTests.cpp
    document/CorruptFileTests.cpp
    document/DocumentTests.cpp
    document/SaveTests.cpp
    document/PersistenceSafetyTests.cpp
    document/StandardPacksTests.cpp
    kernel/AssemblyDesignTests.cpp
    kernel/ChangeDialogTests.cpp
    kernel/CorpusTests.cpp
    kernel/AssemblyModelTests.cpp
    kernel/AutoDropTests.cpp
    kernel/ComponentPatternTests.cpp
    kernel/BracketTests.cpp
    kernel/CoilTests.cpp
    kernel/FilletTests.cpp
    kernel/SlotSeatTests.cpp
    kernel/SeamTests.cpp
    kernel/HiddenLinesTests.cpp
    kernel/HoleTests.cpp
    kernel/ImportTests.cpp
    kernel/LoftTests.cpp
    kernel/MaterialSideTests.cpp
    kernel/MeasureTests.cpp
    kernel/ExtrudeToFaceTests.cpp
    kernel/ExtrudeToCurvedTests.cpp
    kernel/RegressionOpenTests.cpp
    kernel/ModelTests.cpp
    kernel/GeometrySafetyTests.cpp
    kernel/MeshExportWriteTests.cpp
    kernel/PatternTests.cpp
    kernel/ProjectionTests.cpp
    kernel/SketchSourceTests.cpp
    kernel/ProjectGeometryTests.cpp
    kernel/ProjectionRepairTests.cpp
    kernel/RevolvedProjectionTests.cpp
    kernel/RevolveTests.cpp
    kernel/RevolveProjectedTests.cpp
    kernel/SectionTests.cpp
    kernel/SheetMetalModelTests.cpp
    kernel/ShellTests.cpp
    kernel/StandardPartsTests.cpp
    kernel/SweepTests.cpp
    kernel/ThreadTests.cpp
    kernel/ToolRunTests.cpp
    kernel/TopologyTests.cpp
    kernel/WorkPlaneTests.cpp
    kernel/WorkPointTests.cpp
    modules/ModuleTests.cpp
    sheetmetal/DxfTests.cpp
    sheetmetal/SheetMetalTests.cpp
    sketch/FilletTests.cpp
    sketch/MirrorTests.cpp
    sketch/ClipboardTests.cpp
    sketch/CollinearTests.cpp
    sketch/MoveTests.cpp
    sketch/OffsetTests.cpp
    sketch/ShapesTests.cpp
    sketch/SolverTests.cpp
    sketch/StressTests.cpp
    sketch/TrimTests.cpp)
if(NOT ANDROID AND NOT IOS)
    target_sources(bz_tests PRIVATE assembly/SaveTransactionTests.cpp)
endif()
target_link_libraries(bz_tests PRIVATE bz::miniz bz::core bz::sketch bz::document bz::drawing bz::assembly bz::kernel bz::sheetmetal bz::modules bz::doctest bz::json)
add_dependencies(bz_tests bz_example_module bz_example_module_fail)
target_link_libraries(bz_tests PRIVATE bz::occt_exchange)   # ImportTests write their own STEP files
if(TARGET bz_render AND NOT ANDROID AND NOT IOS)   # the app's pieces: desktop only (GLFW)
    # The assembly as the program runs it (solving, adaptivity, undo): its
    # state and the part sessions in it, without a window.
    target_sources(bz_tests PRIVATE app/AssemblyAdaptTests.cpp app/ChangeQueueTests.cpp app/DrawingSessionTests.cpp
        render/FloorShadowTests.cpp render/PhotoBuffersTests.cpp
        ${PROJECT_SOURCE_DIR}/src/app/AssemblyState.cpp
        ${PROJECT_SOURCE_DIR}/src/app/Session.cpp
        ${PROJECT_SOURCE_DIR}/src/app/drawing/DrawingState.cpp
        ${PROJECT_SOURCE_DIR}/src/app/sketch/SketchRepair.cpp
        app/SketchSnapTests.cpp
        ${PROJECT_SOURCE_DIR}/src/app/sketch/SketchPick.cpp
        ${PROJECT_SOURCE_DIR}/src/app/sketch/SketchText.cpp)
    target_link_libraries(bz_tests PRIVATE bz::render bz::ui bz::imgui glfw OpenGL::GL)
endif()
if(IOS)
    # The tests run on the iOS simulator (scripts/ios/run-tests.sh): it sees
    # the Mac's files, so the paths below are the build machine's. OCCT is
    # static there and its toolkits want these system frameworks.
    target_link_libraries(bz_tests PRIVATE "-framework Foundation" "-framework CoreFoundation" "-framework CoreGraphics"
                                           "-framework CoreText" "-framework UIKit")
endif()
if(ANDROID)
    # The tests run on a phone or the emulator, not where they were built:
    # scripts/android/run-tests.sh copies the sources' data (assets, src,
    # tests) and the example modules to these places on the device.
    set(BZ_TEST_DEVICE_DIR "/data/local/tmp/breezecad" CACHE STRING "Where run-tests.sh puts the tests on the device")
    target_compile_definitions(bz_tests PRIVATE BZ_SOURCE_DIR="${BZ_TEST_DEVICE_DIR}/source"
        BZ_EXAMPLE_MODULE="${BZ_TEST_DEVICE_DIR}/modules/hello/$<TARGET_FILE_NAME:bz_example_module>"
        BZ_EXAMPLE_MODULE_FAIL="${BZ_TEST_DEVICE_DIR}/modules/hello-fail/$<TARGET_FILE_NAME:bz_example_module_fail>"
        BZ_CMAKE="cmake")   # no CMake on a device: the one test using it is off there
else()
    target_compile_definitions(bz_tests PRIVATE BZ_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        BZ_EXAMPLE_MODULE="$<TARGET_FILE:bz_example_module>"
        BZ_EXAMPLE_MODULE_FAIL="$<TARGET_FILE:bz_example_module_fail>"
        BZ_CMAKE="${CMAKE_COMMAND}")
endif()
# The PR workflow invokes bz_tests -ts=fast directly on desktop.
if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
    find_package(Python3 3.8 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        message(STATUS "CAD agent package contract test enabled (Python ${Python3_VERSION})")
        target_sources(bz_tests PRIVATE skills/CadAgentSkillPackageTests.cpp)
        target_compile_definitions(bz_tests PRIVATE BZ_CAD_AGENT_TEST_PYTHON="${Python3_EXECUTABLE}")
    endif()
endif()
bz_set_warnings(bz_tests)
add_test(NAME bz_tests COMMAND bz_tests)

# Headless-диагностика медленного открытия: каждый файл из
# tests/data/regression загружается и пересчитывается без отрисовки,
# печатаются времена операций и топ-20. Не часть bz_tests: запускается
# вручную (scripts/dev/check.sh) — зависание здесь не должно вешать CI.
if(NOT ANDROID AND NOT IOS)
    add_executable(bz_openbench openbench.cpp)
    target_link_libraries(bz_openbench PRIVATE bz::core bz::document bz::assembly bz::kernel)
    bz_set_warnings(bz_openbench)
endif()
