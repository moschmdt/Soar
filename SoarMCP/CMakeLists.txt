cmake_minimum_required(VERSION 3.22)

# The server logic is a library, so that the tests can drive it over streams
add_library(soar_mcp_server STATIC mcp_server.cpp question_classifier.cpp)
target_link_libraries(soar_mcp_server PUBLIC soar_lib)
target_include_directories(soar_mcp_server PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(soar-mcp soar_mcp.cpp)
target_link_libraries(soar-mcp PRIVATE soar_mcp_server)

install(TARGETS soar-mcp
    DESTINATION ${CMAKE_INSTALL_BINDIR})
