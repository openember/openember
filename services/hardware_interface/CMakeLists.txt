get_target_property(_device_contract openember::msgs_cpp OPENEMBER_DEVICE_CONTRACT_VERSION)
if(NOT _device_contract OR _device_contract LESS 2)
    message(FATAL_ERROR "Device inventory requires openember-msgs device contract >= 2; update the messages source")
endif()

project(openember_hardware_interface VERSION 0.1.0 LANGUAGES CXX)

if(NOT OPENEMBER_WITH_YAMLCPP)
    message(FATAL_ERROR "OPENEMBER_SERVICE_HARDWARE_INTERFACE requires OPENEMBER_WITH_YAMLCPP")
endif()

set(HARDWARE_INTERFACE_SRCS
    src/endpoint.cpp
    src/endpoint_registry.cpp
    src/builtin_endpoints.cpp
    src/hardware_config.cpp
    src/hardware_interface_app.cpp
    adapters/sensor_message_adapter.cpp
)
set(HARDWARE_INTERFACE_LIBS
    ${OPENEMBER_LIBRARIES}
    openember::core
    openember_sensor
    openember_hardware
)
set(HARDWARE_INTERFACE_INCLUDES
    ${OPENEMBER_INCLUDE_DIRS}
    ${OPENEMBER_SOURCE_DIR}/core/include
    ${OPENEMBER_SOURCE_DIR}/components/hardware/include
    ${OPENEMBER_SOURCE_DIR}/components/sensor/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}
)

set(_actuator_v2_adapter OFF)
if(NOT DEFINED OPENEMBER_COMPONENT_ACTUATOR OR OPENEMBER_COMPONENT_ACTUATOR)
    list(APPEND HARDWARE_INTERFACE_SRCS adapters/actuator_message_adapter.cpp)
    if(TARGET openember::msgs_cpp)
        get_target_property(_actuator_contract openember::msgs_cpp OPENEMBER_ACTUATOR_CONTRACT_VERSION)
        if(_actuator_contract GREATER_EQUAL 2)
            list(APPEND HARDWARE_INTERFACE_SRCS adapters/actuator_control_adapter.cpp src/joint_control_session.cpp src/joint_control_loop.cpp)
            set(_actuator_v2_adapter ON)
        endif()
    endif()
    list(APPEND HARDWARE_INTERFACE_LIBS openember_actuator)
    list(APPEND HARDWARE_INTERFACE_INCLUDES
        ${OPENEMBER_SOURCE_DIR}/components/actuator/include)
endif()

if(NOT DEFINED OPENEMBER_HARDWARE_ENDPOINT_IMU OR OPENEMBER_HARDWARE_ENDPOINT_IMU)
    list(APPEND HARDWARE_INTERFACE_SRCS endpoints/imu_endpoint.cpp)
endif()
if(NOT DEFINED OPENEMBER_HARDWARE_ENDPOINT_TEMPERATURE OR OPENEMBER_HARDWARE_ENDPOINT_TEMPERATURE)
    list(APPEND HARDWARE_INTERFACE_SRCS endpoints/temperature_endpoint.cpp)
endif()
if(NOT DEFINED OPENEMBER_HARDWARE_ENDPOINT_GNSS OR OPENEMBER_HARDWARE_ENDPOINT_GNSS)
    list(APPEND HARDWARE_INTERFACE_SRCS endpoints/gnss_endpoint.cpp)
endif()
if(OPENEMBER_HARDWARE_ENDPOINT_JOINT_CONTROLLER)
    if(DEFINED OPENEMBER_COMPONENT_ACTUATOR AND NOT OPENEMBER_COMPONENT_ACTUATOR)
        message(FATAL_ERROR "OPENEMBER_HARDWARE_ENDPOINT_JOINT_CONTROLLER requires OPENEMBER_COMPONENT_ACTUATOR")
    endif()
    list(APPEND HARDWARE_INTERFACE_SRCS endpoints/joint_controller_endpoint.cpp)
endif()

if(OPENEMBER_HARDWARE_ENDPOINT_UWB)
    get_target_property(_uwb_contract openember::msgs_cpp OPENEMBER_UWB_CONTRACT_VERSION)
    if(NOT _uwb_contract OR _uwb_contract LESS 2)
        message(FATAL_ERROR "UWB endpoint requires openember-msgs UWB contract v2 (native Cartesian validity)")
    endif()
    list(APPEND HARDWARE_INTERFACE_SRCS endpoints/uwb_endpoint.cpp)
    list(APPEND HARDWARE_INTERFACE_LIBS openember::uwb_drivers)
endif()

if(TARGET yaml-cpp::yaml-cpp)
    set(HARDWARE_INTERFACE_YAMLCPP_LIB yaml-cpp::yaml-cpp)
elseif(TARGET yaml-cpp)
    set(HARDWARE_INTERFACE_YAMLCPP_LIB yaml-cpp)
else()
    message(FATAL_ERROR "yaml-cpp target was not found")
endif()

add_library(openember_hardware_interface_runtime STATIC ${HARDWARE_INTERFACE_SRCS})
add_library(openember::hardware_interface ALIAS openember_hardware_interface_runtime)
if(_actuator_v2_adapter)
    find_package(Threads REQUIRED)
    set_property(TARGET openember_hardware_interface_runtime PROPERTY OPENEMBER_ACTUATOR_V2_MESSAGE_ADAPTER 1)
    target_link_libraries(openember_hardware_interface_runtime PUBLIC openember_actuator PRIVATE Threads::Threads)
    set_property(TARGET openember_hardware_interface_runtime PROPERTY OPENEMBER_ACTUATOR_V2_CONTROL_LOOP 1)
endif()
if(NOT DEFINED OPENEMBER_HARDWARE_ENDPOINT_IMU OR OPENEMBER_HARDWARE_ENDPOINT_IMU)
    set_property(TARGET openember_hardware_interface_runtime PROPERTY OPENEMBER_IMU_ENDPOINT_FACTORY 1)
endif()
target_compile_features(openember_hardware_interface_runtime PUBLIC cxx_std_17)
target_include_directories(openember_hardware_interface_runtime
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${HARDWARE_INTERFACE_INCLUDES})
target_link_libraries(openember_hardware_interface_runtime
    PUBLIC openember::core openember_hardware openember_sensor
    PRIVATE ${HARDWARE_INTERFACE_LIBS} ${HARDWARE_INTERFACE_YAMLCPP_LIB})

target_compile_definitions(openember_hardware_interface_runtime PRIVATE
    OPENEMBER_HARDWARE_ENDPOINT_UWB=$<IF:$<BOOL:${OPENEMBER_HARDWARE_ENDPOINT_UWB}>,1,0>
    OPENEMBER_HARDWARE_ENDPOINT_IMU=$<IF:$<BOOL:${OPENEMBER_HARDWARE_ENDPOINT_IMU}>,1,0>
    OPENEMBER_HARDWARE_ENDPOINT_TEMPERATURE=$<IF:$<BOOL:${OPENEMBER_HARDWARE_ENDPOINT_TEMPERATURE}>,1,0>
    OPENEMBER_HARDWARE_ENDPOINT_GNSS=$<IF:$<BOOL:${OPENEMBER_HARDWARE_ENDPOINT_GNSS}>,1,0>
    OPENEMBER_HARDWARE_ENDPOINT_JOINT_CONTROLLER=$<IF:$<BOOL:${OPENEMBER_HARDWARE_ENDPOINT_JOINT_CONTROLLER}>,1,0>
)

OPENEMBER_ADD_EXECUTABLE(TARGET ${PROJECT_NAME}
    SRCS main.cpp
    LIBS openember::hardware_interface ${HARDWARE_INTERFACE_LIBS}
    INCLUDES ${HARDWARE_INTERFACE_INCLUDES}
    DESTINATION bin)
set_property(TARGET ${PROJECT_NAME} PROPERTY CXX_STANDARD 17)
set_property(TARGET ${PROJECT_NAME} PROPERTY CXX_STANDARD_REQUIRED ON)

if(OPENEMBER_HARDWARE_ENDPOINT_UWB)
    set_property(TARGET openember_hardware_interface_runtime PROPERTY OPENEMBER_UWB_ENDPOINT_FACTORY 1)
endif()

if(TARGET openember::yesense_imu AND OPENEMBER_HARDWARE_ENDPOINT_IMU)
    target_link_libraries(openember_hardware_interface_runtime PRIVATE openember::yesense_imu)
    target_compile_definitions(openember_hardware_interface_runtime PRIVATE OPENEMBER_HI_YESENSE=1)
    set_property(TARGET openember_hardware_interface_runtime PROPERTY OPENEMBER_YESENSE_ENDPOINT_FACTORY 1)
endif()
