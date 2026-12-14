# Packaging: the end-user distribution folder and zip, and the installer tests.
#
#   cmake --build build --config Release --target ovrmc_dist
#
# assembles ${CMAKE_BINARY_DIR}/dist/OVRMC-AutoCal/ (see assemble_dist.cmake for the layout) and
# ${CMAKE_BINARY_DIR}/dist/OVRMC-AutoCal-<version>.zip. The target is opt-in (not part of the default build)
# and needs every shipped program, i.e. a full configure with Qt 6.

# ---- version: project version plus `git describe` when available at configure time.
set(OVRMC_DIST_GIT_DESCRIBE "")
find_package(Git QUIET)
if(GIT_FOUND)
	execute_process(
		COMMAND "${GIT_EXECUTABLE}" describe --tags --always --dirty
		WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
		OUTPUT_VARIABLE OVRMC_DIST_GIT_DESCRIBE OUTPUT_STRIP_TRAILING_WHITESPACE
		ERROR_QUIET RESULT_VARIABLE _git_result)
	if(NOT _git_result EQUAL 0)
		set(OVRMC_DIST_GIT_DESCRIBE "")
	endif()
endif()
set(OVRMC_DIST_VERSION "${OVRMC_APP_VERSION}")
set(OVRMC_DIST_NAME "OVRMC-AutoCal")
if(OVRMC_DIST_GIT_DESCRIBE STREQUAL "")
	set(OVRMC_DIST_SOURCE_LINE "source: (no git information)")
else()
	set(OVRMC_DIST_SOURCE_LINE "source: ${OVRMC_DIST_GIT_DESCRIBE}")
endif()
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/VERSION.txt.in" "${CMAKE_CURRENT_BINARY_DIR}/VERSION.txt" @ONLY NEWLINE_STYLE CRLF)

# ---- installer tests: fake directory trees only, nothing of the real system is touched.
if(OVRMC_BUILD_TESTS)
	find_program(OVRMC_POWERSHELL powershell)
	if(OVRMC_POWERSHELL)
		add_test(NAME ovrmc_packaging_tests
			COMMAND "${OVRMC_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass
			        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_install.ps1")
		set_tests_properties(ovrmc_packaging_tests PROPERTIES TIMEOUT 300)
		# The OpenXR layer's installer: temporary folders and a registry key of its own only.
		add_test(NAME oxrmc_packaging_tests
			COMMAND "${OVRMC_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass
			        -File "${CMAKE_CURRENT_SOURCE_DIR}/openxr/tests/test_install_openxr.ps1")
		set_tests_properties(oxrmc_packaging_tests PROPERTIES TIMEOUT 300)
	endif()
endif()

# ---- the distribution
set(_dist_targets driver_00vrmotioncompensation ovrmc-wizard ovrmc-panel ovrmc-ctl ovrmc-screen ovrmc_ftclient ovrmc_screen_data)
set(_dist_missing "")
foreach(_t ${_dist_targets})
	if(NOT TARGET ${_t})
		list(APPEND _dist_missing ${_t})
	endif()
endforeach()
if(_dist_missing)
	message(STATUS "packaging: target ovrmc_dist not available (missing: ${_dist_missing}). "
	               "It needs a full configure with Qt 6 (-DCMAKE_PREFIX_PATH=<Qt dir>).")
	return()
endif()
foreach(_t ovrmc_npclient ovrmc_trackir_dummy ovrmc_screen_clients_x86)
	if(TARGET ${_t})
		list(APPEND _dist_targets ${_t})
	endif()
endforeach()

get_target_property(_dist_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_dist_qt_bin "${_dist_qmake}" DIRECTORY)
find_program(OVRMC_WINDEPLOYQT windeployqt HINTS "${_dist_qt_bin}")
if(NOT OVRMC_WINDEPLOYQT)
	message(STATUS "packaging: windeployqt not found - target ovrmc_dist not available.")
	return()
endif()

# The Visual C++ runtime DLLs go next to every program, so that no redistributable has to be installed.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
include(InstallRequiredSystemLibraries)
if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
	message(STATUS "packaging: Visual C++ runtime DLLs not found - the distribution will need the "
	               "'Microsoft Visual C++ Redistributable (x64)' on the target machine.")
endif()

set(_dist_config "${CMAKE_CURRENT_BINARY_DIR}/dist_config_$<CONFIG>.cmake")
file(GENERATE OUTPUT "${_dist_config}" CONTENT
"set(DIST_SOURCE_DIR [==[${CMAKE_SOURCE_DIR}]==])
set(DIST_PACKAGING_DIR [==[${CMAKE_CURRENT_SOURCE_DIR}]==])
set(DIST_ROOT [==[${CMAKE_BINARY_DIR}/dist]==])
set(DIST_NAME [==[${OVRMC_DIST_NAME}]==])
set(DIST_VERSION [==[${OVRMC_DIST_VERSION}]==])
set(DIST_VERSION_FILE [==[${CMAKE_CURRENT_BINARY_DIR}/VERSION.txt]==])
set(DIST_DRIVER_DIR [==[${CMAKE_BINARY_DIR}/00vrmotioncompensation]==])
set(DIST_SCREEN_DIR [==[${CMAKE_BINARY_DIR}/screen]==])
set(DIST_PANEL_EXE [==[$<TARGET_FILE:ovrmc-panel>]==])
set(DIST_CTL_EXE [==[$<TARGET_FILE:ovrmc-ctl>]==])
set(DIST_WINDEPLOYQT [==[${OVRMC_WINDEPLOYQT}]==])
set(DIST_CRT_LIBS [==[${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}]==])
")

add_custom_target(ovrmc_dist
	COMMAND ${CMAKE_COMMAND} "-DDIST_CONFIG=${_dist_config}" -P "${CMAKE_CURRENT_SOURCE_DIR}/assemble_dist.cmake"
	DEPENDS ${_dist_targets}
	COMMENT "Assembling ${CMAKE_BINARY_DIR}/dist/${OVRMC_DIST_NAME} and the release zip"
	VERBATIM)

# ---- the OpenXR layer's distribution:  cmake --build build --config Release --target oxrmc_dist
# assembles ${CMAKE_BINARY_DIR}/dist/OXRMC-AutoCal/ (see openxr/assemble_openxr_dist.cmake) and the zip.
if(TARGET oxrmc_layer)
	set(OXRMC_DIST_VERSION "${OVRMC_APP_VERSION}")
	set(_ovrmc_dist_version_line "${OVRMC_DIST_VERSION}")
	set(OVRMC_DIST_VERSION "${OXRMC_DIST_VERSION}")
	configure_file("${CMAKE_CURRENT_SOURCE_DIR}/openxr/VERSION.txt.in" "${CMAKE_CURRENT_BINARY_DIR}/openxr/VERSION.txt" @ONLY NEWLINE_STYLE CRLF)
	set(OVRMC_DIST_VERSION "${_ovrmc_dist_version_line}")
	set(_oxrmc_dist_config "${CMAKE_CURRENT_BINARY_DIR}/oxrmc_dist_config_$<CONFIG>.cmake")
	file(GENERATE OUTPUT "${_oxrmc_dist_config}" CONTENT
"set(DIST_SOURCE_DIR [==[${CMAKE_SOURCE_DIR}]==])
set(DIST_PACKAGING_DIR [==[${CMAKE_CURRENT_SOURCE_DIR}]==])
set(DIST_ROOT [==[${CMAKE_BINARY_DIR}/dist]==])
set(DIST_NAME [==[OXRMC-AutoCal]==])
set(DIST_VERSION [==[${OXRMC_DIST_VERSION}]==])
set(DIST_VERSION_FILE [==[${CMAKE_CURRENT_BINARY_DIR}/openxr/VERSION.txt]==])
set(DIST_LAYER_DIR [==[${CMAKE_BINARY_DIR}/oxrmc-autocal]==])
set(DIST_LAYER_NAME [==[$<TARGET_FILE_BASE_NAME:oxrmc_layer>]==])
set(DIST_WIZARD_DIR [==[${CMAKE_BINARY_DIR}/00vrmotioncompensation/wizard]==])
set(DIST_SCREEN_DIR [==[${CMAKE_BINARY_DIR}/screen]==])
set(DIST_PANEL_EXE [==[$<TARGET_FILE:ovrmc-panel>]==])
set(DIST_CTL_EXE [==[$<TARGET_FILE:ovrmc-ctl>]==])
set(DIST_WINDEPLOYQT [==[${OVRMC_WINDEPLOYQT}]==])
set(DIST_CRT_LIBS [==[${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}]==])
")
	add_custom_target(oxrmc_dist
		COMMAND ${CMAKE_COMMAND} "-DDIST_CONFIG=${_oxrmc_dist_config}" -P "${CMAKE_CURRENT_SOURCE_DIR}/openxr/assemble_openxr_dist.cmake"
		DEPENDS oxrmc_layer ${_dist_targets}
		COMMENT "Assembling ${CMAKE_BINARY_DIR}/dist/OXRMC-AutoCal and the release zip"
		VERBATIM)
endif()