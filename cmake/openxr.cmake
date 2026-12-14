# OpenXR headers (and, on request, the loader) from the Khronos SDK. Fetched at configure time into the
# build tree; point OVRMC_OPENXR_SDK_DIR at an existing checkout to build without network access.
#   OPENXR_INCLUDE_DIR      : <sdk>/include
#   ovrmc_openxr_loader()   : makes the static target `openxr_loader` available (for programs that are
#                             OpenXR applications themselves, i.e. the setup wizard)
set(OVRMC_OPENXR_SDK_DIR "" CACHE PATH "Existing OpenXR-SDK checkout (empty: fetch it)")
set(OVRMC_OPENXR_SDK_TAG "release-1.0.34" CACHE STRING "OpenXR-SDK tag to fetch")

if(OVRMC_OPENXR_SDK_DIR AND EXISTS "${OVRMC_OPENXR_SDK_DIR}/include/openxr/openxr.h")
	set(OVRMC_OPENXR_SOURCE_DIR "${OVRMC_OPENXR_SDK_DIR}")
else()
	include(FetchContent)
	# SOURCE_SUBDIR names a folder without a CMakeLists.txt: the sources are fetched, nothing is built yet.
	FetchContent_Declare(openxr_sdk
		GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
		GIT_TAG "${OVRMC_OPENXR_SDK_TAG}"
		GIT_SHALLOW TRUE
		SOURCE_SUBDIR specification)
	FetchContent_MakeAvailable(openxr_sdk)
	set(OVRMC_OPENXR_SOURCE_DIR "${openxr_sdk_SOURCE_DIR}")
endif()
set(OPENXR_INCLUDE_DIR "${OVRMC_OPENXR_SOURCE_DIR}/include")
if(NOT EXISTS "${OPENXR_INCLUDE_DIR}/openxr/openxr_loader_negotiation.h")
	message(FATAL_ERROR "OpenXR headers not found in ${OPENXR_INCLUDE_DIR}")
endif()
message(STATUS "OpenXR headers: ${OPENXR_INCLUDE_DIR}")

function(ovrmc_openxr_loader)
	if(TARGET openxr_loader)
		return()
	endif()
	set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
	set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
	set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
	set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
	add_subdirectory("${OVRMC_OPENXR_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/openxr-sdk" EXCLUDE_FROM_ALL)
endfunction()
