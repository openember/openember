project(launch_manager VERSION 1.0.0 LANGUAGES CXX)

set(LAUNCH_MANAGER_SRCS
    main.cpp
    launch_config.cpp
    process_manager.cpp
)

if(NOT TARGET yaml-cpp::yaml-cpp)
    message(FATAL_ERROR "launch_manager requires yaml-cpp::yaml-cpp. Enable OPENEMBER_USE_YAMLCPP.")
endif()

OPENEMBER_ADD_EXECUTABLE(TARGET ${PROJECT_NAME}
    SRCS     ${LAUNCH_MANAGER_SRCS}
    LIBS     ${OPENEMBER_LIBRARIES} openember_core yaml-cpp::yaml-cpp openember::device_inventory
    INCLUDES ${OPENEMBER_INCLUDE_DIRS}
             ${OPENEMBER_SOURCE_DIR}/core/include
    DESTINATION bin
)

set_property(TARGET ${PROJECT_NAME} PROPERTY CXX_STANDARD 17)
set_property(TARGET ${PROJECT_NAME} PROPERTY CXX_STANDARD_REQUIRED ON)

if(TESTS_ENABLED OR OPENEMBER_ENABLE_TESTS)
    add_executable(test_device_inventory_launch
        ${OPENEMBER_SOURCE_DIR}/components/device_inventory/test/launch_test.cpp launch_config.cpp)
    target_include_directories(test_device_inventory_launch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(test_device_inventory_launch PRIVATE openember::device_inventory logging)
    add_test(NAME device_inventory_launch COMMAND test_device_inventory_launch)
endif()
