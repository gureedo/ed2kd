find_package(GTest REQUIRED CONFIG)
include(GoogleTest)

# C++23 is the first one to have stdatomic.h, which is used by the server headers
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# server logic on top of a mocked database: db_* functions defined by the test are found first, so the real ones are never pulled from ed2kd_core
add_executable(ed2kd_tests
        config_test.cpp
        packet_test.cpp
        portcheck_test.cpp
        server_test.cpp
        test_main.cpp
        util_test.cpp
        )

add_executable(ed2kd_db_tests
        db_test.cpp
        test_main.cpp
        )

foreach (target ed2kd_tests ed2kd_db_tests)
    target_link_libraries(${target} PRIVATE ed2kd_core GTest::gmock)
    gtest_discover_tests(${target} DISCOVERY_MODE PRE_TEST)
endforeach ()
