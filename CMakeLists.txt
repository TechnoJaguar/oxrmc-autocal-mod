cmake_minimum_required(VERSION 3.24)
project(OpenVRMotionCompensation VERSION 1.1.1 LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
	message(FATAL_ERROR "Only 64-bit Windows is supported.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
if(MSVC)
	add_compile_options(/W4 /permissive- /utf-8 /wd4100)
endif()

# Version shown by the programs and used by the update check; release builds leave the suffix empty.
set(OVRMC_VERSION_SUFFIX "" CACHE STRING "Pre-release suffix appended to the version, e.g. -rc1")
set(OVRMC_APP_VERSION "${PROJECT_VERSION}${OVRMC_VERSION_SUFFIX}")

# Build a single component (core | runtime | client | panel | wizard | driver | xrlayer | screen) plus what it depends on.
set(OVRMC_ONLY "" CACHE STRING "Restrict the build to one component")
option(OVRMC_BUILD_TESTS "Build unit tests" ON)
option(OVRMC_BUILD_PANEL "Build the Qt control panel (needs Qt 6)" ON)
if(OVRMC_BUILD_TESTS)
	enable_testing()
endif()

function(ovrmc_want out name)
	if(OVRMC_ONLY STREQUAL "" OR OVRMC_ONLY STREQUAL "${name}" OR ";${ARGN};" MATCHES ";${OVRMC_ONLY};")
		if(EXISTS "${CMAKE_SOURCE_DIR}/src/${name}/CMakeLists.txt")
			set(${out} TRUE PARENT_SCOPE)
			return()
		endif()
	endif()
	set(${out} FALSE PARENT_SCOPE)
endfunction()

# shared: protocol names + logger (always built)
add_library(ovrmc_shared STATIC src/shared/shared.cpp)
target_include_directories(ovrmc_shared PUBLIC src)

# ovrmc_want(<var> <component> <components that depend on it...>)
ovrmc_want(WANT_CORE core driver xrlayer screen)
ovrmc_want(WANT_RUNTIME runtime driver xrlayer screen)
ovrmc_want(WANT_CLIENT client panel wizard xrlayer)
ovrmc_want(WANT_XRLAYER xrlayer wizard)
ovrmc_want(WANT_DRIVER driver)
ovrmc_want(WANT_PANEL panel)
ovrmc_want(WANT_WIZARD wizard)
ovrmc_want(WANT_SCREEN screen)

if(WANT_CORE)
	add_subdirectory(src/core)     # target: ovrmc_core
endif()
if(WANT_RUNTIME)
	add_subdirectory(src/runtime)  # target: ovrmc_runtime
endif()
if(WANT_CLIENT)
	add_subdirectory(src/client)   # targets: ovrmc_client (lib), ovrmc-ctl (exe)
endif()
if(WANT_DRIVER)
	add_subdirectory(src/driver)   # target: driver_00vrmotioncompensation
endif()
option(OVRMC_BUILD_OPENXR "Build the OpenXR API layer (fetches the OpenXR headers)" ON)
if(WANT_XRLAYER AND OVRMC_BUILD_OPENXR)
	include(cmake/openxr.cmake)
	add_subdirectory(src/xrlayer)  # target: oxrmc_layer (XR_APILAYER_NOVENDOR_oxrmc_autocal.dll)
endif()
if(WANT_WIZARD AND OVRMC_BUILD_PANEL)
	add_subdirectory(src/wizard)   # targets: ovrmc-wizard (+ ovrmc_rig_sim test host)
endif()
if(WANT_PANEL AND OVRMC_BUILD_PANEL)
	add_subdirectory(src/panel)    # target: ovrmc-panel
endif()
if(WANT_SCREEN AND OVRMC_BUILD_PANEL)
	add_subdirectory(src/screen)   # targets: ovrmc_screen_core, client DLLs, ovrmc-screen
endif()

# OpenXR end to end: the wizard as an OpenXR application, the layer and a null runtime, through the real loader.
if(OVRMC_BUILD_TESTS AND TARGET oxrmc_layer AND TARGET oxrmc_null_runtime AND TARGET ovrmc-wizard AND OPENXR_INCLUDE_DIR)
	add_executable(ovrmc_xr_e2e src/xrlayer/tests/xr_e2e.cpp)
	target_link_libraries(ovrmc_xr_e2e PRIVATE ovrmc_client ovrmc_core ovrmc_shared)
	target_compile_definitions(ovrmc_xr_e2e PRIVATE
		"OVRMC_WIZARD_EXE=\"$<TARGET_FILE:ovrmc-wizard>\""
		"OXRMC_LAYER_DIR=\"${OXRMC_LAYER_ROOT}\""
		"OXRMC_LAYER_NAME=\"${OXRMC_LAYER_NAME}\""
		"OXRMC_NULL_RUNTIME_JSON=\"${OXRMC_NULL_RUNTIME_DIR}/oxrmc_null_runtime.json\"")
	add_dependencies(ovrmc_xr_e2e oxrmc_layer oxrmc_null_runtime ovrmc-wizard)
	add_test(NAME ovrmc_xr_e2e COMMAND ovrmc_xr_e2e)
	set_tests_properties(ovrmc_xr_e2e PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
endif()

# The application icon (src/panel) for the screen-correction program as well.
if(TARGET ovrmc-panel AND TARGET ovrmc-screen AND OVRMC_APP_ICON_RC)
	target_sources(ovrmc-screen PRIVATE "${OVRMC_APP_ICON_RC}")
endif()

# Update check (src/shared/updater.cpp) in the two desktop programs.
foreach(_app ovrmc-panel ovrmc-screen)
	if(TARGET ${_app})
		target_sources(${_app} PRIVATE src/shared/updater.cpp src/shared/updater.h)
		target_compile_definitions(${_app} PRIVATE "OVRMC_APP_VERSION=\"${OVRMC_APP_VERSION}\"")
		target_link_libraries(${_app} PRIVATE winhttp bcrypt)
	endif()
endforeach()

# End-user distribution (opt-in target):  cmake --build <build dir> --config Release --target ovrmc_dist
if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/CMakeLists.txt")
	add_subdirectory(packaging)    # target: ovrmc_dist; test: ovrmc_packaging_tests
endif()
