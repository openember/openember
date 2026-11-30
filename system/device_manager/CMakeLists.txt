get_target_property(_device_contract openember::msgs_cpp OPENEMBER_DEVICE_CONTRACT_VERSION)
if(NOT _device_contract OR _device_contract LESS 2)
    message(FATAL_ERROR "Device inventory requires openember-msgs device contract >= 2; update the messages source")
endif()

project(device_manager VERSION 1.0.0 LANGUAGES CXX)

set( DEVICE_MODULE_SRCS 
    main.cpp
)

OPENEMBER_ADD_EXECUTABLE(TARGET ${PROJECT_NAME} 
    SRCS     ${DEVICE_MODULE_SRCS} 
    LIBS     ${OPENEMBER_LIBRARIES} openember_core openember::device_inventory
    INCLUDES ${OPENEMBER_INCLUDE_DIRS}
             ${OPENEMBER_SOURCE_DIR}/core/include
    DESTINATION bin 
)
target_compile_features(device_manager PRIVATE cxx_std_17)
if(TESTS_ENABLED OR OPENEMBER_ENABLE_TESTS)
    add_executable(test_device_inventory_integration
        ${OPENEMBER_SOURCE_DIR}/components/device_inventory/test/integration.cpp)
    target_link_libraries(test_device_inventory_integration PRIVATE openember_core)
    target_compile_features(test_device_inventory_integration PRIVATE cxx_std_17)
    add_test(NAME device_inventory_integration COMMAND test_device_inventory_integration $<TARGET_FILE:device_manager>)
    set_tests_properties(device_inventory_integration PROPERTIES TIMEOUT 25 LABELS "device;integration")
endif()
