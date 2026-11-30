project(logging VERSION 1.0.0)

set(LIB_LOG_SRCS
    src/logger.cpp
)

set(_LOGGING_LIBS ${OPENEMBER_EXTERNAL_LIBRARIES})
if(TARGET openember_transport)
    list(APPEND _LOGGING_LIBS openember_transport)
endif()

OPENEMBER_ADD_STATIC_LIBRARY(TARGET ${PROJECT_NAME}
    SRCS     ${LIB_LOG_SRCS}
    LIBS     ${_LOGGING_LIBS}
    INCLUDES ${OPENEMBER_EXTERNAL_INCLUDE_DIRS}
             ${OPENEMBER_INTERNAL_INCLUDE_DIRS}
             ${CMAKE_CURRENT_SOURCE_DIR}
             ${CMAKE_CURRENT_SOURCE_DIR}/include
             ${OPENEMBER_SOURCE_DIR}/components/transport/include
    DESTINATION lib
)

set_property(TARGET logging PROPERTY CXX_STANDARD 17)
set_property(TARGET logging PROPERTY CXX_STANDARD_REQUIRED ON)

if(OPENEMBER_LOG_BACKEND STREQUAL "SPDLOG")
    if(NOT DEFINED OPENEMBER_SPDLOG_LEVEL OR "${OPENEMBER_SPDLOG_LEVEL}" STREQUAL "")
        set(OPENEMBER_SPDLOG_LEVEL "info")
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_FLUSH_LEVEL OR "${OPENEMBER_SPDLOG_FLUSH_LEVEL}" STREQUAL "")
        set(OPENEMBER_SPDLOG_FLUSH_LEVEL "info")
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_PATTERN OR "${OPENEMBER_SPDLOG_PATTERN}" STREQUAL "")
        set(OPENEMBER_SPDLOG_PATTERN "[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v")
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_ENABLE_STDOUT)
        set(OPENEMBER_SPDLOG_ENABLE_STDOUT ON)
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_ENABLE_FILE)
        set(OPENEMBER_SPDLOG_ENABLE_FILE ON)
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_FILE_DIR OR "${OPENEMBER_SPDLOG_FILE_DIR}" STREQUAL "")
        set(OPENEMBER_SPDLOG_FILE_DIR "/var/log/openember")
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_ROTATE_MAX_MB OR "${OPENEMBER_SPDLOG_ROTATE_MAX_MB}" STREQUAL "")
        set(OPENEMBER_SPDLOG_ROTATE_MAX_MB 10)
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_ROTATE_MAX_FILES OR "${OPENEMBER_SPDLOG_ROTATE_MAX_FILES}" STREQUAL "")
        set(OPENEMBER_SPDLOG_ROTATE_MAX_FILES 5)
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_ENABLE_SYSLOG)
        set(OPENEMBER_SPDLOG_ENABLE_SYSLOG OFF)
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_ENABLE_TOPIC)
        set(OPENEMBER_SPDLOG_ENABLE_TOPIC ON)
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_TOPIC_NAME OR "${OPENEMBER_SPDLOG_TOPIC_NAME}" STREQUAL "")
        set(OPENEMBER_SPDLOG_TOPIC_NAME "/openember/log")
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_TOPIC_LEVEL OR "${OPENEMBER_SPDLOG_TOPIC_LEVEL}" STREQUAL "")
        set(OPENEMBER_SPDLOG_TOPIC_LEVEL "info")
    endif()
    if(NOT DEFINED OPENEMBER_SPDLOG_TOPIC_RATE_LIMIT OR "${OPENEMBER_SPDLOG_TOPIC_RATE_LIMIT}" STREQUAL "")
        set(OPENEMBER_SPDLOG_TOPIC_RATE_LIMIT 0)
    endif()

    target_compile_definitions(logging PRIVATE
        OPENEMBER_SPDLOG_LEVEL="${OPENEMBER_SPDLOG_LEVEL}"
        OPENEMBER_SPDLOG_FLUSH_LEVEL="${OPENEMBER_SPDLOG_FLUSH_LEVEL}"
        OPENEMBER_SPDLOG_PATTERN="${OPENEMBER_SPDLOG_PATTERN}"
        OPENEMBER_SPDLOG_ENABLE_STDOUT=$<IF:$<BOOL:${OPENEMBER_SPDLOG_ENABLE_STDOUT}>,1,0>
        OPENEMBER_SPDLOG_ENABLE_FILE=$<IF:$<BOOL:${OPENEMBER_SPDLOG_ENABLE_FILE}>,1,0>
        OPENEMBER_SPDLOG_FILE_DIR="${OPENEMBER_SPDLOG_FILE_DIR}"
        OPENEMBER_SPDLOG_ROTATE_MAX_MB=${OPENEMBER_SPDLOG_ROTATE_MAX_MB}
        OPENEMBER_SPDLOG_ROTATE_MAX_FILES=${OPENEMBER_SPDLOG_ROTATE_MAX_FILES}
        OPENEMBER_SPDLOG_ENABLE_SYSLOG=$<IF:$<BOOL:${OPENEMBER_SPDLOG_ENABLE_SYSLOG}>,1,0>
        OPENEMBER_SPDLOG_ENABLE_TOPIC=$<IF:$<BOOL:${OPENEMBER_SPDLOG_ENABLE_TOPIC}>,1,0>
        OPENEMBER_SPDLOG_TOPIC_NAME="${OPENEMBER_SPDLOG_TOPIC_NAME}"
        OPENEMBER_SPDLOG_TOPIC_LEVEL="${OPENEMBER_SPDLOG_TOPIC_LEVEL}"
        OPENEMBER_SPDLOG_TOPIC_RATE_LIMIT=${OPENEMBER_SPDLOG_TOPIC_RATE_LIMIT}
    )
endif()

# Managed journals are optional when the public message contracts are absent.
if(TARGET openember::msgs_cpp)
    find_package(Threads REQUIRED)
    target_sources(logging PRIVATE src/journal.cpp src/runs.cpp)
    target_link_libraries(logging openember::msgs_cpp nlohmann_json::nlohmann_json Threads::Threads)
    target_compile_definitions(logging PUBLIC OPENEMBER_LOG_JOURNAL=1)
endif()
if(TARGET openember::msgs_cpp AND (TESTS_ENABLED OR OPENEMBER_ENABLE_TESTS OR QUADRUPED_BUILD_TESTS))
    add_executable(test_log_journal test/journal_test.cpp)
    target_link_libraries(test_log_journal PRIVATE logging)
    foreach(_case storage failure lock levels)
        add_test(NAME logging_${_case} COMMAND test_log_journal ${_case})
        set_tests_properties(logging_${_case} PROPERTIES TIMEOUT 20 LABELS "logging;regression")
    endforeach()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME logging_shutdown COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test/shutdown_test.py $<TARGET_FILE:test_log_journal>)
    set_tests_properties(logging_shutdown PROPERTIES TIMEOUT 30 LABELS "logging;regression")
endif()

if(TARGET test_log_journal)
    add_test(NAME logging_console COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test/console_test.py $<TARGET_FILE:test_log_journal>)
    set_tests_properties(logging_console PROPERTIES TIMEOUT 20 LABELS "logging;regression")
endif()
if(TARGET test_log_journal)
    add_executable(test_log_runs test/runs_test.cpp)
    target_link_libraries(test_log_runs PRIVATE logging)
    add_test(NAME logging_runs COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/runs_test.py $<TARGET_FILE:test_log_runs>)
    set_tests_properties(logging_runs PROPERTIES TIMEOUT 25 LABELS "logging;regression")
endif()

if(TARGET test_log_journal)
    add_executable(test_log_updates test/updates_test.cpp)
    target_link_libraries(test_log_updates PRIVATE logging)
    add_test(NAME logging_updates COMMAND test_log_updates)
    set_tests_properties(logging_updates PROPERTIES TIMEOUT 15 LABELS "logging;regression")
endif()
