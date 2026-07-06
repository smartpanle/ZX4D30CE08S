# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

set(ENV{USER_COMPONENT_PATH} ${CMAKE_SOURCE_DIR}/components_ext)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
include($ENV{USER_COMPONENT_PATH}/component.cmake)

add_compile_options(-Wno-attributes
                    -Wno-format)



set(SOFT_VERSION "v0.0.1")
add_definitions(-DSOFT_VERSION="${SOFT_VERSION}")

project(lcd_layer_blending)
