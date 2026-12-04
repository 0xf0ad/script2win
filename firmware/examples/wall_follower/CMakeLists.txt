cmake_minimum_required(VERSION 3.22)
# The participant SDK (component "robot") lives in firmware/sdk.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../sdk")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(wall_follower)
