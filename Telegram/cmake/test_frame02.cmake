# Same production painter and resource set as Telegram, without messaging libraries.
if (NOT TARGET Qt6::Widgets)
    find_package(Qt6 6.2 REQUIRED COMPONENTS Core Gui Widgets Network)
elseif (NOT TARGET Qt6::Network)
    find_package(Qt6 6.2 REQUIRED COMPONENTS Network)
endif()
get_filename_component(frame02_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
add_executable(test_frame02
    "${frame02_root}/SourceFiles/tests/test_frame02.cpp"
    "${frame02_root}/SourceFiles/tests/test_vim_navigation.cpp"
    "${frame02_root}/SourceFiles/tests/test_paper_background.cpp"
    "${frame02_root}/SourceFiles/tests/test_obsidian_design.cpp"
    "${frame02_root}/SourceFiles/ayu/ui/obsidian_design.cpp"
    "${frame02_root}/SourceFiles/ayu/ui/paper_background.cpp"
    "${frame02_root}/SourceFiles/ayu/ui/vim_navigation.cpp"
    "${frame02_root}/SourceFiles/ayu/ui/frame02_paint.cpp"
    "${frame02_root}/Resources/qrc/ayu/frame02.qrc"
)
set_target_properties(test_frame02 PROPERTIES AUTORCC ON)
target_compile_features(test_frame02 PRIVATE cxx_std_20)
target_include_directories(test_frame02 PRIVATE
    "${frame02_root}/SourceFiles"
    "${frame02_root}/lib_ui"
)
target_link_libraries(test_frame02 PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME frame02 COMMAND test_frame02)
set_tests_properties(frame02 PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 30
)

add_executable(test_omp_bridge
    "${frame02_root}/SourceFiles/tests/test_omp_bridge.cpp"
    "${frame02_root}/SourceFiles/ayu/features/omp_protocol.cpp"
)
target_compile_features(test_omp_bridge PRIVATE cxx_std_20)
target_include_directories(test_omp_bridge PRIVATE "${frame02_root}/SourceFiles")
target_link_libraries(test_omp_bridge PRIVATE Qt6::Core)
add_test(NAME omp_bridge_protocol COMMAND test_omp_bridge)
set_tests_properties(omp_bridge_protocol PROPERTIES TIMEOUT 30)

add_executable(test_telegram_mcp
    "${frame02_root}/SourceFiles/tests/test_telegram_mcp.cpp"
    "${frame02_root}/SourceFiles/ayu/features/telegram_mcp_policy.cpp"
    "${frame02_root}/SourceFiles/ayu/features/telegram_mcp_protocol.cpp"
    "${frame02_root}/SourceFiles/ayu/features/telegram_mcp_server.cpp"
    "${frame02_root}/SourceFiles/ayu/ui/obsidian_design.cpp"
)
target_compile_features(test_telegram_mcp PRIVATE cxx_std_20)
target_include_directories(test_telegram_mcp PRIVATE "${frame02_root}/SourceFiles")
target_link_libraries(test_telegram_mcp PRIVATE Qt6::Core Qt6::Gui Qt6::Network)
add_test(NAME telegram_mcp COMMAND test_telegram_mcp)
set_tests_properties(telegram_mcp PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 30
)

add_executable(test_tern_handoff
    "${frame02_root}/SourceFiles/tests/test_tern_handoff.cpp"
    "${frame02_root}/SourceFiles/ayu/features/tern_handoff_core.cpp"
)
target_compile_features(test_tern_handoff PRIVATE cxx_std_20)
target_include_directories(test_tern_handoff PRIVATE "${frame02_root}/SourceFiles")
target_link_libraries(test_tern_handoff PRIVATE Qt6::Core Qt6::Network)
add_test(NAME tern_handoff COMMAND test_tern_handoff)
set_tests_properties(tern_handoff PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 30
)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME omp_bridge_runner
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover
        -s "${frame02_root}/../tools/omp_bridge/tests" -p test_bridge.py -v)
set_tests_properties(omp_bridge_runner PROPERTIES
    TIMEOUT 30
    ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1"
)

add_test(NAME ayugram_mcp_bridge
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover
        -s "${frame02_root}/../scripts" -p test_ayugram_mcp_bridge.py -v)
set_tests_properties(ayugram_mcp_bridge PROPERTIES
    TIMEOUT 30
    ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1"
)
