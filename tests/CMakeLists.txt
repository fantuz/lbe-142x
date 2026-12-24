# The tests need no device. lbe-142x-sim is the real program with a simulated
# USB transport; the simulated clock follows docs/protocol.md.
add_executable(test_unit test_unit.c)
lbe_target_options(test_unit)
target_link_libraries(test_unit PRIVATE lbe_core)
if(NOT WIN32)
    target_sources(test_unit PRIVATE "${PROJECT_SOURCE_DIR}/src/lbe_transport_linux.c")
else()
    target_sources(test_unit PRIVATE sim_transport.c)
endif()
add_test(NAME unit COMMAND test_unit)

add_executable(lbe-142x-sim "${PROJECT_SOURCE_DIR}/src/main.c" sim_transport.c)
lbe_target_options(lbe-142x-sim)
target_link_libraries(lbe-142x-sim PRIVATE lbe_core)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    # One entry per test class, so that `ctest -j` runs them in parallel.
    foreach(group Arguments Selection Status Settings Files Doctor Monitor)
        add_test(NAME cli.${group} COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/test_cli.py" ${group})
        set_tests_properties(cli.${group} PROPERTIES
            ENVIRONMENT "LBE_SIM_PROGRAM=$<TARGET_FILE:lbe-142x-sim>")
    endforeach()
    if(NOT WIN32)
        add_test(NAME read_nmea COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/test_read_nmea.py")
    endif()
else()
    message(WARNING "Python 3 not found: only the unit tests will run")
endif()
