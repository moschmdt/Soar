cmake_minimum_required(VERSION 3.22)
project(gtest_soar
    LANGUAGES CXX)

find_package(GTest REQUIRED)

add_executable(test_identifier_exceptions_gtest UnitTests/IdentifierExceptionTests.cpp)
target_link_libraries(test_identifier_exceptions_gtest
    PRIVATE
    soar_lib
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(test_identifier_exceptions_gtest PUBLIC
    cxx_std_17
)

add_executable(test_operator_explanation_gtest UnitTests/OperatorExplanationTests.cpp)
target_link_libraries(test_operator_explanation_gtest
    PRIVATE
    soar_lib
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(test_operator_explanation_gtest PUBLIC
    cxx_std_17
)

add_executable(test_print_pattern_regex_gtest UnitTests/PrintPatternRegexTests.cpp)
target_link_libraries(test_print_pattern_regex_gtest
    PRIVATE
    soar_lib
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(test_print_pattern_regex_gtest PUBLIC
    cxx_std_17
)

add_executable(test_explain_question_gtest UnitTests/ExplainQuestionTests.cpp)
target_link_libraries(test_explain_question_gtest
    PRIVATE
    soar_lib
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(test_explain_question_gtest PUBLIC
    cxx_std_17
)

add_executable(test_embedding_linker_gtest UnitTests/EmbeddingLinkerTests.cpp)
target_link_libraries(test_embedding_linker_gtest
    PRIVATE
    soar_lib
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(test_embedding_linker_gtest PUBLIC
    cxx_std_17
)
target_compile_definitions(test_embedding_linker_gtest PRIVATE
    SOAR_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/UnitTests/data"
)

if(MCP)
    add_executable(test_soar_mcp_gtest UnitTests/SoarMcpTests.cpp)
    target_link_libraries(test_soar_mcp_gtest
        PRIVATE
        soar_mcp_server
        GTest::gtest
        GTest::gtest_main
    )
    target_compile_features(test_soar_mcp_gtest PUBLIC
        cxx_std_17
    )
endif()

if(ONNXRUNTIME)
    add_executable(test_onnxruntime_gtest UnitTests/OnnxRuntimeTests.cpp)
    target_link_libraries(test_onnxruntime_gtest
        PRIVATE
        onnxruntime::onnxruntime
        GTest::gtest
        GTest::gtest_main
    )
    target_compile_features(test_onnxruntime_gtest PUBLIC
        cxx_std_17
    )
    target_compile_definitions(test_onnxruntime_gtest PRIVATE
        SOAR_ONNXRUNTIME_VERSION="${ONNXRUNTIME_VERSION}"
    )
endif()

add_executable(test_snapshot_gtest UnitTests/SnapshotTests.cpp)
target_link_libraries(test_snapshot_gtest
    PRIVATE
    soar_lib
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(test_snapshot_gtest PUBLIC
    cxx_std_17
)

if(BUILD_TESTING)
    add_test(NAME test_identifier_exceptions_gtest COMMAND test_identifier_exceptions_gtest)
    add_test(NAME test_operator_explanation_gtest COMMAND test_operator_explanation_gtest)
    add_test(NAME test_print_pattern_regex_gtest COMMAND test_print_pattern_regex_gtest)
    add_test(NAME test_snapshot_gtest COMMAND test_snapshot_gtest)
    add_test(NAME test_explain_question_gtest COMMAND test_explain_question_gtest)
    add_test(NAME test_embedding_linker_gtest COMMAND test_embedding_linker_gtest)
    if(MCP)
        add_test(NAME test_soar_mcp_gtest COMMAND test_soar_mcp_gtest)
    endif()
    if(ONNXRUNTIME)
        add_test(NAME test_onnxruntime_gtest COMMAND test_onnxruntime_gtest)
    endif()
endif()
