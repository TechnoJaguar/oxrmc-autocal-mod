# Assembles the end-user distribution of the OpenXR layer. Run by the oxrmc_dist target:
#   cmake -DDIST_CONFIG=<build>/packaging/oxrmc_dist_config_<config>.cmake -P assemble_openxr_dist.cmake
#
# <build>/dist/OXRMC-AutoCal/
#   install.bat  uninstall.bat  README.txt  LICENSE  THIRD-PARTY.md  VERSION.txt
#   scripts/     install-openxr.ps1  uninstall-openxr.ps1  common-openxr.ps1  common.ps1
#   layer/       XR_APILAYER_NOVENDOR_oxrmc_autocal.dll + .json   (static C runtime: nothing else needed)
#   app/         ovrmc-panel.exe  ovrmc-ctl.exe  ovrmc-screen.exe + companions, one shared Qt runtime
#   app/wizard/  ovrmc-wizard.exe with its Qt runtime (started with --openxr)
#   docs/        the guides
# <build>/dist/OXRMC-AutoCal-<version>.zip
if(NOT DIST_CONFIG OR NOT EXISTS "${DIST_CONFIG}")
	message(FATAL_ERROR "assemble_openxr_dist: DIST_CONFIG not given or missing (${DIST_CONFIG})")
endif()
include("${DIST_CONFIG}")

set(OUT "${DIST_ROOT}/${DIST_NAME}")
set(ZIP "${DIST_ROOT}/${DIST_NAME}-${DIST_VERSION}.zip")
file(REMOVE_RECURSE "${OUT}")
file(REMOVE "${ZIP}")
file(MAKE_DIRECTORY "${OUT}/scripts" "${OUT}/layer" "${OUT}/app" "${OUT}/docs")

function(dist_require)
	foreach(path ${ARGN})
		if(NOT EXISTS "${path}")
			message(FATAL_ERROR "assemble_openxr_dist: missing ${path}")
		endif()
	endforeach()
endfunction()

# ---- top level and scripts
set(XR_PACKAGING "${DIST_PACKAGING_DIR}/openxr")
dist_require("${DIST_SOURCE_DIR}/LICENSE" "${DIST_SOURCE_DIR}/THIRD-PARTY-NOTICES.md" "${DIST_SOURCE_DIR}/src/screen/THIRD-PARTY.md" "${DIST_VERSION_FILE}")
file(COPY "${XR_PACKAGING}/install.bat" "${XR_PACKAGING}/uninstall.bat" "${XR_PACKAGING}/README.txt"
          "${DIST_SOURCE_DIR}/LICENSE" "${DIST_SOURCE_DIR}/THIRD-PARTY-NOTICES.md" "${DIST_SOURCE_DIR}/src/screen/THIRD-PARTY.md" "${DIST_VERSION_FILE}"
     DESTINATION "${OUT}")
file(COPY "${XR_PACKAGING}/scripts/install-openxr.ps1" "${XR_PACKAGING}/scripts/uninstall-openxr.ps1"
          "${XR_PACKAGING}/scripts/common-openxr.ps1" "${DIST_PACKAGING_DIR}/scripts/common.ps1"
     DESTINATION "${OUT}/scripts")

# ---- the layer
dist_require("${DIST_LAYER_DIR}/${DIST_LAYER_NAME}.dll" "${DIST_LAYER_DIR}/${DIST_LAYER_NAME}.json")
file(COPY "${DIST_LAYER_DIR}/${DIST_LAYER_NAME}.dll" "${DIST_LAYER_DIR}/${DIST_LAYER_NAME}.json" DESTINATION "${OUT}/layer")

# ---- the wizard with its own Qt runtime (as deployed next to it by the build)
dist_require("${DIST_WIZARD_DIR}/ovrmc-wizard.exe" "${DIST_WIZARD_DIR}/openvr_api.dll" "${DIST_WIZARD_DIR}/Qt6Widgets.dll"
             "${DIST_WIZARD_DIR}/platforms/qwindows.dll")
file(COPY "${DIST_WIZARD_DIR}" DESTINATION "${OUT}/app"
     PATTERN "*.pdb" EXCLUDE PATTERN "*.ilk" EXCLUDE PATTERN "*.exp" EXCLUDE PATTERN "*.lib" EXCLUDE)

# ---- the desktop programs
dist_require("${DIST_PANEL_EXE}" "${DIST_CTL_EXE}" "${DIST_SCREEN_DIR}/ovrmc-screen.exe"
             "${DIST_SCREEN_DIR}/freetrackclient64.dll")
file(COPY "${DIST_PANEL_EXE}" "${DIST_CTL_EXE}" "${DIST_SCREEN_DIR}/ovrmc-screen.exe" DESTINATION "${OUT}/app")
file(GLOB screen_companions
     "${DIST_SCREEN_DIR}/freetrackclient*.dll" "${DIST_SCREEN_DIR}/NPClient*.dll" "${DIST_SCREEN_DIR}/TrackIR.exe"
     "${DIST_SCREEN_DIR}/THIRD-PARTY.md")
file(COPY ${screen_companions} DESTINATION "${OUT}/app")
execute_process(
	COMMAND "${DIST_WINDEPLOYQT}" --no-translations --no-compiler-runtime --no-system-d3d-compiler --no-opengl-sw
	        --dir "${OUT}/app" "${OUT}/app/ovrmc-panel.exe" "${OUT}/app/ovrmc-screen.exe"
	RESULT_VARIABLE deploy_result OUTPUT_VARIABLE deploy_output ERROR_VARIABLE deploy_output)
if(NOT deploy_result EQUAL 0)
	message(FATAL_ERROR "assemble_openxr_dist: windeployqt failed (${deploy_result})\n${deploy_output}")
endif()
dist_require("${OUT}/app/Qt6Widgets.dll" "${OUT}/app/platforms/qwindows.dll")

# ---- Visual C++ runtime next to every program (the layer needs none)
foreach(crt ${DIST_CRT_LIBS})
	if(EXISTS "${crt}")
		file(COPY "${crt}" DESTINATION "${OUT}/app")
		file(COPY "${crt}" DESTINATION "${OUT}/app/wizard")
	endif()
endforeach()

# ---- guides
file(COPY "${DIST_SOURCE_DIR}/docs/" DESTINATION "${OUT}/docs" PATTERN "developer" EXCLUDE)

# ---- zip for a release
execute_process(
	COMMAND "${CMAKE_COMMAND}" -E tar cf "${ZIP}" --format=zip "${DIST_NAME}"
	WORKING_DIRECTORY "${DIST_ROOT}"
	RESULT_VARIABLE zip_result)
if(NOT zip_result EQUAL 0)
	message(FATAL_ERROR "assemble_openxr_dist: creating ${ZIP} failed")
endif()

file(GLOB_RECURSE all_files "${OUT}/*")
list(LENGTH all_files file_count)
file(SIZE "${ZIP}" zip_size)
message(STATUS "dist: ${OUT} (${file_count} files)")
message(STATUS "dist: ${ZIP} (${zip_size} bytes)")
