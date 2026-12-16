# The director: the supervisor that plays a replay in the worlds s2w-webots
# writes. It needs Webots' controller library, so it is built only when
# Webots R2027a or later is found: S2W_WEBOTS_HOME if set, else WEBOTS_HOME,
# else .deps/webots-R2027a/webots (see webots/run-webots.sh), else
# /usr/local/webots. s2w-webots copies it into each project it writes.
set(S2W_WEBOTS_HOME "" CACHE PATH "Webots R2027a or later, for the director (empty: look for it)")
if(NOT S2W_WEBOTS_HOME)
    set(candidates "${PROJECT_SOURCE_DIR}/.deps/webots-R2027a/webots" /usr/local/webots)
    if(DEFINED ENV{WEBOTS_HOME})
        list(INSERT candidates 0 "$ENV{WEBOTS_HOME}")
    endif()
    foreach(dir IN LISTS candidates)
        if(EXISTS "${dir}/include/controller/c/webots/supervisor.h")
            set(S2W_WEBOTS_HOME "${dir}" CACHE PATH
                "Webots R2027a or later, for the director (empty: look for it)" FORCE)
            break()
        endif()
    endforeach()
endif()

set(controller_lib
    "${S2W_WEBOTS_HOME}/lib/controller/libController${CMAKE_SHARED_LIBRARY_SUFFIX}")
if(S2W_WEBOTS_HOME AND EXISTS "${controller_lib}")
    message(STATUS "Webots: ${S2W_WEBOTS_HOME}")
    add_executable(s2w_director controllers/s2w_director/s2w_director.cpp)
    target_include_directories(s2w_director PRIVATE "${S2W_WEBOTS_HOME}/include/controller/c")
    target_link_libraries(s2w_director PRIVATE s2w_match s2w_style "${controller_lib}")
    # Webots puts its own lib/controller on the library path of the
    # controllers it starts; this finds one when it is started by hand.
    set_target_properties(s2w_director PROPERTIES
        BUILD_RPATH "${S2W_WEBOTS_HOME}/lib/controller")
    target_compile_definitions(s2w-webots PRIVATE
        S2W_DEFAULT_DIRECTOR="$<TARGET_FILE:s2w_director>")
    add_dependencies(s2w-webots s2w_director)
else()
    message(STATUS "Webots: not found; s2w-webots will write projects without the director "
                   "(set S2W_WEBOTS_HOME to build it)")
endif()
