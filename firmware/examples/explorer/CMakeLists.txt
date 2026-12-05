cmake_minimum_required(VERSION 3.22)
# The participant SDK (component "robot") lives in firmware/sdk, the shared
# explorer (component "maze_explorer") in firmware/examples/components.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../sdk"
                         "${CMAKE_CURRENT_LIST_DIR}/../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(explorer)
