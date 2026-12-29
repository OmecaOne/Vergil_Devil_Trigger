cmake_minimum_required(VERSION 3.21)

if(NOT DEFINED ENV{COMMONLIB_SSE_FOLDER})
    message(FATAL_ERROR "Missing COMMONLIB_SSE_FOLDER environment variable")
endif()

# Edit for each plugin. PLUGIN_NAME is also the DLL name.
set(PLUGIN_NAME "VergilSinDevilTrigger")
set(PLUGIN_AUTHOR "OmecaOne")
project(${PLUGIN_NAME} VERSION 2.0.0.0 LANGUAGES CXX RC)

option(DEPLOY_TO_MO2 "Copy the build into the mod folder MOD_NAME under %SKYRIM_MODS_FOLDER%" ON)
set(MOD_NAME "Vergil's Sin Devil Trigger" CACHE STRING "Mod folder under %SKYRIM_MODS_FOLDER% that receives the DLL")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)

# Target runtime: ALL (default) = one DLL for SE 1.5.97 and AE 1.6.640+/1.7.x, addresses and struct layouts are chosen
# at launch. SE or AE alone are for debugging. In an ALL build, upcast an Actor with AsMagicTarget(), AsActorState() or
# AsActorValueOwner(): a plain cast uses the SE offset. Own addresses: RELOCATION_ID(se, ae).
set(PLUGIN_RUNTIME "ALL" CACHE STRING "Target runtime: ALL (SE + AE), SE (1.5.97) or AE (1.6.x/1.7.x)")
string(TOUPPER "${PLUGIN_RUNTIME}" PLUGIN_RUNTIME)
if(PLUGIN_RUNTIME STREQUAL "ALL")
    set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
    set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
    set(PLUGIN_RUNTIME_LABEL "SE+AE")
elseif(PLUGIN_RUNTIME STREQUAL "SE")
    set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
    set(ENABLE_SKYRIM_AE OFF CACHE BOOL "" FORCE)
    set(PLUGIN_RUNTIME_LABEL "SE")
elseif(PLUGIN_RUNTIME STREQUAL "AE")
    set(ENABLE_SKYRIM_SE OFF CACHE BOOL "" FORCE)
    set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
    set(PLUGIN_RUNTIME_LABEL "AE")
else()
    message(FATAL_ERROR "PLUGIN_RUNTIME must be ALL, SE or AE, not '${PLUGIN_RUNTIME}'")
endif()
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)

add_subdirectory("$ENV{COMMONLIB_SSE_FOLDER}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/clib-build")
get_target_property(COMMONLIB_SRC_DIR CommonLibSSE SOURCE_DIR)
include("${COMMONLIB_SRC_DIR}/cmake/CommonLibSSE.cmake")

find_path(CLIB_UTIL_INCLUDE_DIRS "ClibUtil/utils.hpp" REQUIRED)
find_path(CLIB_UTILS_QTR_INCLUDE_DIRS "ClibUtilsQTR/utils.hpp" REQUIRED)
find_path(SKSE_MCP_INCLUDE_DIRS "SKSEMCP/utils.hpp" REQUIRED)
find_library(DETOURS_LIBRARY detours REQUIRED)

file(GLOB_RECURSE sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
file(GLOB_RECURSE headers CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h")
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${headers} ${sources})

configure_file(cmake/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/version.rc" @ONLY)

add_commonlibsse_plugin(
    ${PROJECT_NAME}
    AUTHOR "${PLUGIN_AUTHOR}"
    SOURCES ${headers} ${sources} "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
)
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_compile_definitions(${PROJECT_NAME} PRIVATE PLUGIN_RUNTIME_NAME="${PLUGIN_RUNTIME_LABEL}")
target_precompile_headers(${PROJECT_NAME} PRIVATE include/PCH.h)
target_include_directories(
    ${PROJECT_NAME}
    PRIVATE
    ${CLIB_UTIL_INCLUDE_DIRS}
    ${CLIB_UTILS_QTR_INCLUDE_DIRS}
    ${SKSE_MCP_INCLUDE_DIRS}
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(${PROJECT_NAME} PRIVATE ${DETOURS_LIBRARY})

if(DEPLOY_TO_MO2 AND DEFINED ENV{SKYRIM_MODS_FOLDER} AND IS_DIRECTORY "$ENV{SKYRIM_MODS_FOLDER}")
    set(DLL_FOLDER "$ENV{SKYRIM_MODS_FOLDER}/${MOD_NAME}/SKSE/Plugins")
    message(STATUS "SKSE plugin output folder: ${DLL_FOLDER}")
    add_custom_command(
        TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${DLL_FOLDER}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${PROJECT_NAME}>" "${DLL_FOLDER}"
        VERBATIM
    )
    if(CMAKE_BUILD_TYPE MATCHES "^(Debug|RelWithDebInfo)$")
        add_custom_command(
            TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_PDB_FILE:${PROJECT_NAME}>" "${DLL_FOLDER}"
            VERBATIM
        )
    endif()
endif()
