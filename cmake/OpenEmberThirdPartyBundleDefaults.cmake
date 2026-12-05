# 在 include(config.cmake) 之后加载：为 Kconfig 未生成的 bundle 开关提供默认 ON（与旧行为一致）。
# 版本号仍以 cmake/Dependencies.cmake 为准；此处仅布尔开关。

foreach(_b
    NLOHMANN_JSON SQLITE MONGOOSE YAMLCPP ASIO SPDLOG PAHO
    LIBZMQ NNG LCM CPPZMQ ZENOH_C ZENOHCXX RUCKIG OPENEMBER_MSGS)
    if(NOT DEFINED OPENEMBER_THIRD_PARTY_BUNDLE_${_b})
        set(OPENEMBER_THIRD_PARTY_BUNDLE_${_b} ON CACHE BOOL
            "Include third-party bundle ${_b} in FETCH/VENDOR (OFF = use system install if found)" FORCE)
    endif()
endforeach()

# New optional dependency: missing legacy symbols must not enable downloads.
if(NOT DEFINED OPENEMBER_THIRD_PARTY_BUNDLE_HIREDIS)
    set(OPENEMBER_THIRD_PARTY_BUNDLE_HIREDIS "${OPENEMBER_COMPONENT_DATABASE_REDIS}")
endif()
