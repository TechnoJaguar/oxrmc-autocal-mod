# Assembles the end-user distribution. Run by the ovrmc_dist target:
#   cmake -DDIST_CONFIG=<build>/packaging/dist_config_<config>.cmake -P assemble_dist.cmake
#
# <build>/dist/OVRMC-AutoCal/
#   install.bat  uninstall.bat  README.txt  LICENSE  THIRD-PARTY.md  VERSION.txt
#   scripts/     install.ps1  uninstall.ps1  common.ps1
#   driver/00vrmotioncompensation/   the complete SteamVR driver folder, including wizard/
#   app/         ovrmc-panel.exe  ovrmc-ctl.exe  ovrmc-screen.exe + its companion files, one shared Qt runtime
# <build>/dist/OVRMC-AutoCal-<version>.zip
if(NOT DIST_CONFIG OR NOT EXISTS "${DIST_CONFIG}")
	message(FATAL_ERROR "assemble_dist: DIST_CONFIG not given or missing (${DIST_CONFIG})")
endif()
include("${DIST_CONFIG}")

set(OUT "${DIST_ROOT}/${DIST_NAME}")
set(ZIP "${DIST_ROOT}/${DIST_NAME}-${DIST_VERSION}.zip")
file(REMOVE_RECURSE "${OUT}")
file(REMOVE "${ZIP}")
file(MAKE_DIRECTORY "${OUT}/scripts" "${OUT}/driver" "${OUT}/app")

function(dist_require)
	foreach(path ${ARGN})
		if(NOT EXISTS "${path}")
			message(FATAL_ERROR "assemble_dist: missing ${path}")
		endif()
	endforeach()
endfunction()

# ---- top level
dist_require("${DIST_SOURCE_DIR}/LICENSE" "${DIST_SOURCE_DIR}/THIRD-PARTY-NOTICES.md" "${DIST_SOURCE_DIR}/src/screen/THIRD-PARTY.md" "${DIST_VERSION_FILE}")
file(COPY "${DIST_PACKAGING_DIR}/install.bat" "${DIST_PACKAGING_DIR}/uninstall.bat" "${DIST_PACKAGING_DIR}/README.txt"
          "${DIST_SOURCE_DIR}/LICENSE" "${DIST_SOURCE_DIR}/THIRD-PARTY-NOTICES.md" "${DIST_SOURCE_DIR}/src/screen/THIRD-PARTY.md" "${DIST_VERSION_FILE}"
     DESTINATION "${OUT}")
file(COPY "${DIST_PACKAGING_DIR}/scripts/install.ps1" "${DIST_PACKAGING_DIR}/scripts/uninstall.ps1"
          "${DIST_PACKAGING_DIR}/scripts/common.ps1"
     DESTINATION "${OUT}/scripts")

# ---- driver folder (build by-products are left out)
dist_require("${DIST_DRIVER_DIR}/driver.vrdrivermanifest"
             "${DIST_DRIVER_DIR}/bin/win64/driver_00vrmotioncompensation.dll"
             "${DIST_DRIVER_DIR}/wizard/ovrmc-wizard.exe"
             "${DIST_DRIVER_DIR}/wizard/openvr_api.dll"
             "${DIST_DRIVER_DIR}/wizard/Qt6Widgets.dll"
             "${DIST_DRIVER_DIR}/wizard/platforms/qwindows.dll")
file(COPY "${DIST_DRIVER_DIR}" DESTINATION "${OUT}/driver"
     PATTERN "*.pdb" EXCLUDE PATTERN "*.ilk" EXCLUDE PATTERN "*.exp" EXCLUDE PATTERN "*.lib" EXCLUDE)

# ---- app folder: the three programs, the screen-correction companion files, one Qt runtime for both Qt programs
dist_require("${DIST_PANEL_EXE}" "${DIST_CTL_EXE}" "${DIST_SCREEN_DIR}/ovrmc-screen.exe"
             "${DIST_SCREEN_DIR}/freetrackclient64.dll")
file(COPY "${DIST_PANEL_EXE}" "${DIST_CTL_EXE}" "${DIST_SCREEN_DIR}/ovrmc-screen.exe" DESTINATION "${OUT}/app")
file(GLOB screen_companions
     "${DIST_SCREEN_DIR}/freetrackclient*.dll" "${DIST_SCREEN_DIR}/NPClient*.dll" "${DIST_SCREEN_DIR}/TrackIR.exe"
     "${DIST_SCREEN_DIR}/THIRD-PARTY.md")
file(COPY ${screen_companions} DESTINATION "${OUT}/app")
foreach(optional NPClient64.dll TrackIR.exe freetrackclient.dll NPClient.dll)
	if(NOT EXISTS "${OUT}/app/${optional}")
		message(WARNING "assemble_dist: ${optional} was not built - the distribution lacks it")
	endif()
endforeach()

execute_process(
	COMMAND "${DIST_WINDEPLOYQT}" --no-translations --no-compiler-runtime --no-system-d3d-compiler --no-opengl-sw
	        --dir "${OUT}/app" "${OUT}/app/ovrmc-panel.exe" "${OUT}/app/ovrmc-screen.exe"
	RESULT_VARIABLE deploy_result OUTPUT_VARIABLE deploy_output ERROR_VARIABLE deploy_output)
if(NOT deploy_result EQUAL 0)
	message(FATAL_ERROR "assemble_dist: windeployqt failed (${deploy_result})\n${deploy_output}")
endif()
dist_require("${OUT}/app/Qt6Widgets.dll" "${OUT}/app/platforms/qwindows.dll")

# ---- Visual C++ runtime next to every program (app-local deployment)
foreach(crt ${DIST_CRT_LIBS})
	if(EXISTS "${crt}")
		file(COPY "${crt}" DESTINATION "${OUT}/app")
		file(COPY "${crt}" DESTINATION "${OUT}/driver/00vrmotioncompensation/wizard")
		file(COPY "${crt}" DESTINATION "${OUT}/driver/00vrmotioncompensation/bin/win64")
	endif()
endforeach()

# ---- zip for a release
execute_process(
	COMMAND "${CMAKE_COMMAND}" -E tar cf "${ZIP}" --format=zip "${DIST_NAME}"
	WORKING_DIRECTORY "${DIST_ROOT}"
	RESULT_VARIABLE zip_result)
if(NOT zip_result EQUAL 0)
	message(FATAL_ERROR "assemble_dist: creating ${ZIP} failed")
endif()

file(GLOB_RECURSE all_files "${OUT}/*")
list(LENGTH all_files file_count)
file(SIZE "${ZIP}" zip_size)
message(STATUS "dist: ${OUT} (${file_count} files)")
message(STATUS "dist: ${ZIP} (${zip_size} bytes)")
