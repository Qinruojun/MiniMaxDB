cmake_minimum_required(VERSION 3.16)
project(MiniMaxDB VERSION 0.8.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
FetchContent_Declare(hyrise
    GIT_REPOSITORY https://github.com/hyrise/sql-parser.git
    GIT_TAG ccd3f68b50bb2b96ce69afa7b956b3bd826643cc
    GIT_SUBMODULES ""
    UPDATE_DISCONNECTED TRUE)
FetchContent_MakeAvailable(hyrise)
file(GLOB parser_sources "${hyrise_SOURCE_DIR}/src/*.cpp"
    "${hyrise_SOURCE_DIR}/src/sql/*.cpp" "${hyrise_SOURCE_DIR}/src/parser/*.cpp"
    "${hyrise_SOURCE_DIR}/src/util/*.cpp")
include(cmake/HyriseLexer.cmake)
add_library(sqlparser STATIC ${parser_sources})
target_include_directories(sqlparser PRIVATE "${hyrise_SOURCE_DIR}/src/parser")
target_include_directories(sqlparser SYSTEM PUBLIC "${hyrise_SOURCE_DIR}/src")

add_library(minimax
    src/buffer_pool.cpp src/btree.cpp src/record.cpp src/storage.cpp
    src/operators.cpp src/aggregate.cpp src/binder.cpp src/planner.cpp src/engine.cpp
    src/transaction.cpp src/mvcc.cpp src/wal.cpp)
target_include_directories(minimax PUBLIC src)
target_link_libraries(minimax PRIVATE sqlparser)
target_compile_options(minimax PRIVATE -Wall -Wextra -Wpedantic)
add_executable(minimaxdb src/main.cpp)
target_link_libraries(minimaxdb PRIVATE minimax)

include(CTest)
if(BUILD_TESTING)
    target_compile_definitions(minimax PRIVATE MINIMAX_TESTING)
    find_package(Threads REQUIRED)
    add_executable(transaction_tests tests/transaction_tests.cpp)
    target_compile_definitions(transaction_tests PRIVATE MINIMAX_TESTING)
    target_link_libraries(transaction_tests PRIVATE minimax Threads::Threads)
    add_test(NAME transactions COMMAND transaction_tests)
    set_tests_properties(transactions PROPERTIES TIMEOUT 60)
    add_executable(engine_tests tests/engine_tests.cpp)
    target_link_libraries(engine_tests PRIVATE minimax)
    add_test(NAME engine COMMAND engine_tests)
    add_test(NAME cli COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli.sh
             $<TARGET_FILE:minimaxdb> ${CMAKE_CURRENT_SOURCE_DIR}/examples)
endif()
