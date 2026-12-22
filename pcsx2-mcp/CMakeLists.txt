cmake_minimum_required(VERSION 3.16)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(mcp-server LANGUAGES CXX)
endif()

# All MCP code shares PCSX2's C++ ABI. Explicit exceptions remain enabled;
# Mcp::Failure owns dynamic diagnostics with MSVC's _HAS_EXCEPTIONS=0 STL.
set(REFLECTCPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/vendor/json/reflect-cpp")
set(CPP_MCP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/vendor/mcp-sdk/cpp-mcp")
set(MCP_CORE_SOURCES server/Typed.cpp server/McpHttpServer.cpp server/McpFailure.cpp
    control/McpControl.cpp tools/McpTools.cpp
    "${CPP_MCP_ROOT}/src/mcp_server.cpp"
    "${CPP_MCP_ROOT}/src/mcp_message.cpp"
    "${CPP_MCP_ROOT}/src/mcp_resource.cpp"
    "${CPP_MCP_ROOT}/src/mcp_tool.cpp"
    "${REFLECTCPP_ROOT}/src/reflectcpp.cpp"
    "${REFLECTCPP_ROOT}/src/reflectcpp_json.cpp"
    "${REFLECTCPP_ROOT}/src/yyjson.c")
set_source_files_properties("${REFLECTCPP_ROOT}/src/yyjson.c" PROPERTIES LANGUAGE CXX)
add_library(mcp-server STATIC ${MCP_CORE_SOURCES})
target_compile_features(mcp-server PUBLIC cxx_std_20)
set_target_properties(mcp-server PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(mcp-server PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(mcp-server PRIVATE
    "${CPP_MCP_ROOT}/include"
    "${CPP_MCP_ROOT}/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/json/nlohmann")
target_include_directories(mcp-server PUBLIC
    "${REFLECTCPP_ROOT}/include"
    "${REFLECTCPP_ROOT}/include/rfl/thirdparty")
target_compile_definitions(mcp-server PRIVATE MCP_MAX_SESSIONS=10 MCP_SESSION_TIMEOUT=0)
find_package(Threads REQUIRED)
target_link_libraries(mcp-server PRIVATE Threads::Threads)
if(WIN32)
    target_link_libraries(mcp-server PRIVATE ws2_32)
endif()
if(MSVC)
    target_compile_definitions(mcp-server PUBLIC _HAS_EXCEPTIONS=0)
    target_compile_definitions(mcp-server PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(mcp-server PRIVATE /EHsc /utf-8 /bigobj /Zc:__cplusplus)
else()
    target_compile_options(mcp-server PRIVATE -fexceptions)
endif()

# The standalone target contains transport/registry only; the app adds the core adapter.
if(TARGET PCSX2)
    target_sources(mcp-server PRIVATE server/McpServer.cpp emulator/McpEmulator.cpp)
    target_compile_definitions(mcp-server PRIVATE ${PCSX2_DEFS})
    target_link_libraries(mcp-server PRIVATE PCSX2)
    target_include_directories(mcp-server PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../pcsx2"
        "${CMAKE_BINARY_DIR}/common/include"
        "${CMAKE_BINARY_DIR}/pcsx2"
        "${CMAKE_CURRENT_SOURCE_DIR}/../3rdparty/fmt/include")
endif()

option(PCSX2_MCP_BUILD_TESTS "Build standalone MCP tests and a test host" OFF)
if(PCSX2_MCP_BUILD_TESTS)
    enable_testing()
    add_executable(mcp-server-input-test tests/InputOverrideTest.cpp)
    target_compile_features(mcp-server-input-test PRIVATE cxx_std_20)
    add_test(NAME mcp-server-input-override COMMAND mcp-server-input-test)
    add_executable(mcp-server-control-test tests/ControlTest.cpp)
    target_link_libraries(mcp-server-control-test PRIVATE mcp-server Threads::Threads)
    add_test(NAME mcp-server-control COMMAND mcp-server-control-test)
    add_executable(mcp-server-test tests/LifecycleTest.cpp)
    target_link_libraries(mcp-server-test PRIVATE mcp-server Threads::Threads)
    add_test(NAME mcp-server-lifecycle COMMAND mcp-server-test)
    set_tests_properties(mcp-server-lifecycle PROPERTIES TIMEOUT 45)
    add_executable(mcp-server-testhost tests/TestHost.cpp)
    target_link_libraries(mcp-server-testhost PRIVATE mcp-server Threads::Threads)
endif()
