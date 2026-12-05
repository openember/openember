if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME runtime_release COMMAND ${Python3_EXECUTABLE}
        ${OPENEMBER_SOURCE_DIR}/tools/release/test_release.py)
    set_tests_properties(runtime_release PROPERTIES LABELS "regression;release" TIMEOUT 120)
endif()

if(TARGET openember::alerts)
    add_subdirectory(${OPENEMBER_SOURCE_DIR}/components/alerts/test alerts)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(uwb)
endif()

set(_openember_tests
    minunit_example.c
    test_algorithm.cpp
    test_log.cpp
)

if(TARGET openember::config)
    add_subdirectory(${OPENEMBER_SOURCE_DIR}/components/config/test config)
endif()

if(TARGET openember::database_sqlite OR TARGET openember::database_redis)
    add_subdirectory(${OPENEMBER_SOURCE_DIR}/components/database/test database)
endif()

if(TARGET openember::remote_control)
    add_subdirectory(${OPENEMBER_SOURCE_DIR}/components/remote_control/test remote_control)
endif()
if(TARGET openember::inference)
    add_subdirectory(${OPENEMBER_SOURCE_DIR}/components/inference/test inference)
endif()

if(OPENEMBER_ENABLE_OSAL)
    list(APPEND _openember_tests test_osal.cpp)
endif()

if(OPENEMBER_COMPONENT_ACTUATOR)
    list(APPEND _openember_tests test_actuator.cpp)
    add_subdirectory(${OPENEMBER_SOURCE_DIR}/components/actuator/test actuator_control)
endif()

foreach(_t ${_openember_tests})
    set(TEST_NAME "${_t}")
    string(REPLACE ".cpp" "" TEST_NAME "${TEST_NAME}")
    string(REPLACE ".c" "" TEST_NAME "${TEST_NAME}")
    message(STATUS "${TEST_NAME} ${_t}")
    OPENEMBER_ADD_TEST(TARGET   ${TEST_NAME}
                   SRCS     ${_t}
                   LIBS     ${OPENEMBER_LIBRARIES}
                   INCLUDES ${OPENEMBER_INCLUDE_DIRS}
    )
    set_tests_properties(${TEST_NAME} PROPERTIES LABELS "regression;unit" TIMEOUT 30)
endforeach()

if(OPENEMBER_REGRESSION_BASELINE)
    foreach(_required test_algorithm test_osal test_actuator launch_manager
            openember_hardware_interface openember_hardware_mock_listener
            openember_joint_command_sender)
        if(NOT TARGET ${_required})
            message(FATAL_ERROR "Regression baseline requires target ${_required}")
        endif()
    endforeach()
    foreach(_endpoint IMU TEMPERATURE GNSS JOINT_CONTROLLER)
        if(NOT OPENEMBER_HARDWARE_ENDPOINT_${_endpoint})
            message(FATAL_ERROR "Regression baseline requires ${_endpoint} endpoint")
        endif()
    endforeach()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    if(TARGET openember::hardware_interface)
        get_target_property(_actuator_v2_adapter openember::hardware_interface OPENEMBER_ACTUATOR_V2_MESSAGE_ADAPTER)
        if(_actuator_v2_adapter)
            add_subdirectory(${OPENEMBER_SOURCE_DIR}/services/hardware_interface/test/actuator_control actuator_control_adapter)
        endif()
        if(OPENEMBER_HARDWARE_ENDPOINT_IMU)
            add_executable(test_imu_endpoint test_imu_endpoint.cpp)
            target_link_libraries(test_imu_endpoint PRIVATE openember::hardware_interface)
            foreach(_case config publish timeout failure exception cancel)
                add_test(NAME imu_endpoint_${_case} COMMAND test_imu_endpoint ${_case})
                set_tests_properties(imu_endpoint_${_case} PROPERTIES LABELS "regression;integration" TIMEOUT 15)
            endforeach()
        endif()
        add_executable(test_imu_contract test_imu_contract.cpp)
        target_link_libraries(test_imu_contract PRIVATE openember::hardware_interface)
        foreach(_case adapter validation tracker mock)
            add_test(NAME imu_${_case} COMMAND test_imu_contract ${_case})
            set_tests_properties(imu_${_case} PROPERTIES LABELS "regression;unit" TIMEOUT 15)
        endforeach()
        add_executable(test_endpoint_registry test_endpoint_registry.cpp)
        target_link_libraries(test_endpoint_registry PRIVATE openember::hardware_interface)
        foreach(_case registry lifecycle duplicate nan missing bad_config bad_start throw runtime_error noncritical_failure topic_collision)
            add_test(NAME endpoint_${_case} COMMAND test_endpoint_registry ${_case})
            set_tests_properties(endpoint_${_case} PROPERTIES LABELS "regression;integration" TIMEOUT 15)
        endforeach()
    endif()
    if(TARGET openember::transport)
        add_executable(test_transport test_transport.cpp)
        target_link_libraries(test_transport PRIVATE openember::transport)
        add_test(NAME test_transport COMMAND test_transport)
        set_tests_properties(test_transport PROPERTIES LABELS "regression;integration" TIMEOUT 15)
    endif()
    if(TARGET launch_manager OR TARGET openember_hardware_interface)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
    endif()
    if(TARGET launch_manager)
        add_test(NAME launch_startup_failure COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/launch_startup_failure.py $<TARGET_FILE:launch_manager>)
        set_tests_properties(launch_startup_failure PROPERTIES TIMEOUT 30 LABELS "regression;integration")
        add_test(NAME launch_dependencies COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/launch_dependencies.py $<TARGET_FILE:launch_manager>)
        set_tests_properties(launch_dependencies PROPERTIES TIMEOUT 40 LABELS "regression;integration")
        add_test(NAME regression_supervision
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/runtime_regression.py
                supervision --launch-manager $<TARGET_FILE:launch_manager>)
        set_tests_properties(regression_supervision PROPERTIES
            LABELS "regression;integration" TIMEOUT 45)
    endif()
    if(TARGET openember_hardware_interface AND TARGET openember_hardware_mock_listener
            AND TARGET openember_joint_command_sender
            AND OPENEMBER_HARDWARE_ENDPOINT_IMU AND OPENEMBER_HARDWARE_ENDPOINT_TEMPERATURE
            AND OPENEMBER_HARDWARE_ENDPOINT_GNSS AND OPENEMBER_HARDWARE_ENDPOINT_JOINT_CONTROLLER)
        add_test(NAME regression_hardware
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/runtime_regression.py
                hardware --hardware $<TARGET_FILE:openember_hardware_interface>
                --listener $<TARGET_FILE:openember_hardware_mock_listener>
                --sender $<TARGET_FILE:openember_joint_command_sender>
                --source ${OPENEMBER_SOURCE_DIR})
        set_tests_properties(regression_hardware PROPERTIES
            LABELS "regression;integration" TIMEOUT 60 RESOURCE_LOCK openember_local_router)
    endif()
elseif(OPENEMBER_REGRESSION_BASELINE)
    message(FATAL_ERROR "Regression baseline requires a native Linux build")
endif()

file(GLOB CONF_FILES ${CMAKE_CURRENT_SOURCE_DIR}/*.conf)
if(CONF_FILES)
    file(COPY ${CONF_FILES} DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
endif()

add_executable(test_confirmed_change test_confirmed_change.cpp)
target_link_libraries(test_confirmed_change PRIVATE openember::core)
add_test(NAME confirmed_change COMMAND test_confirmed_change)
