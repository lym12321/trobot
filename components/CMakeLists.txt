cmake_minimum_required(VERSION 3.22)

file(GLOB _COMP_DIRS CONFIGURE_DEPENDS LIST_DIRECTORIES TRUE "${CMAKE_CURRENT_SOURCE_DIR}/*")

add_library(components INTERFACE)

foreach(p IN LISTS _COMP_DIRS)
    if(IS_DIRECTORY "${p}" AND EXISTS "${p}/CMakeLists.txt")
        add_subdirectory("${p}" EXCLUDE_FROM_ALL)
        get_filename_component(_name "${p}" NAME)
        if(TARGET "components::${_name}")
            target_link_libraries(components INTERFACE "components::${_name}")
        endif()
    endif()
endforeach()
