cmake_minimum_required(VERSION 3.22)
project(app VERSION 0.0.1 LANGUAGES C CXX ASM)

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
)

add_library(app OBJECT ${SOURCES})
target_include_directories(app PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_link_libraries(app PUBLIC bsp m components)

if(TARGET components::bridge)
    # 旧压测构建目录沿用原端口，也构建完整应用。
    if(DEFINED TROBOT_BRIDGE_BENCH AND NOT TROBOT_BRIDGE_BENCH STREQUAL "OFF")
        set(TROBOT_BRIDGE_PORT "${TROBOT_BRIDGE_BENCH}" CACHE STRING "Application Bridge port")
    endif()
    unset(TROBOT_BRIDGE_BENCH CACHE)
    set(TROBOT_BRIDGE_PORT USB CACHE STRING "Application Bridge port (USB, CDC, UART7)")
    set_property(CACHE TROBOT_BRIDGE_PORT PROPERTY STRINGS UART7 CDC USB)
    if(NOT TROBOT_BRIDGE_PORT MATCHES "^(UART7|CDC|USB)$")
        message(FATAL_ERROR "TROBOT_BRIDGE_PORT must be UART7, CDC or USB")
    endif()
    if(TROBOT_BRIDGE_PORT STREQUAL "CDC" AND TROBOT_USB_CDC_COUNT EQUAL 0)
        message(FATAL_ERROR "CDC requires TROBOT_USB_CDC_COUNT >= 1")
    endif()
    target_compile_definitions(app PRIVATE TROBOT_BRIDGE TROBOT_BRIDGE_PORT_${TROBOT_BRIDGE_PORT})
endif()

set_target_properties(app PROPERTIES
        C_STANDARD 17
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED YES
        POSITION_INDEPENDENT_CODE NO
)
