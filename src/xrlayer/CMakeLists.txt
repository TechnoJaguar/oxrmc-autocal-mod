# OXRMC AutoCal: the OpenXR API layer. Hosts the same service as the SteamVR driver (src/driver/service.cpp)
# between the game and the OpenXR runtime. Output: <build>/oxrmc-autocal/{dll, manifest}.
set(OXRMC_LAYER_NAME "XR_APILAYER_NOVENDOR_oxrmc_autocal")
set(OXRMC_LAYER_ROOT "${CMAKE_BINARY_DIR}/oxrmc-autocal")
set(OPENVR_INCLUDE "${CMAKE_SOURCE_DIR}/openvr/headers") # service.h describes devices with OpenVR's types

# The DLL is loaded into games: it must not depend on anything a game folder may lack. So it is linked
# against the static C runtime, which means compiling the engine sources into it instead of linking the
# (DLL-runtime) libraries the other programs share.
add_library(oxrmc_layer SHARED
	layer.cpp
	xr_math.h
	../driver/service.cpp
	../driver/service.h
	../core/compensator.cpp
	../core/glitch.cpp
	../core/modifier.cpp
	../core/stabilizer.cpp
	../core/virtual_tracker.cpp
	../core/autocal.cpp
	../runtime/config.cpp
	../runtime/hotkeys.cpp
	../runtime/sound.cpp
	../runtime/recorder.cpp
	../runtime/control_server.cpp
	../runtime/room.cpp
	../shared/shared.cpp)
set_target_properties(oxrmc_layer PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(oxrmc_layer PRIVATE "${OPENVR_INCLUDE}" "${OPENXR_INCLUDE_DIR}" "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(oxrmc_layer PRIVATE winmm shell32 ole32 advapi32 uuid)
target_compile_definitions(oxrmc_layer PRIVATE
	"OXRMC_LAYER_NAME=\"${OXRMC_LAYER_NAME}\""
	"OVRMC_APP_VERSION=\"${OVRMC_APP_VERSION}\"")
set_target_properties(oxrmc_layer PROPERTIES
	OUTPUT_NAME "${OXRMC_LAYER_NAME}"
	RUNTIME_OUTPUT_DIRECTORY "${OXRMC_LAYER_ROOT}"
	RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OXRMC_LAYER_ROOT}"
	RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${OXRMC_LAYER_ROOT}"
	RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${OXRMC_LAYER_ROOT}"
	RUNTIME_OUTPUT_DIRECTORY_DEBUG "${OXRMC_LAYER_ROOT}")
configure_file(layer_manifest.json.in "${OXRMC_LAYER_ROOT}/${OXRMC_LAYER_NAME}.json" @ONLY)

if(OVRMC_BUILD_TESTS)
	add_executable(ovrmc_xr_math_tests tests/xr_math_tests.cpp)
	target_include_directories(ovrmc_xr_math_tests PRIVATE "${OPENXR_INCLUDE_DIR}")
	target_link_libraries(ovrmc_xr_math_tests PRIVATE ovrmc_core ovrmc_shared)
	add_test(NAME ovrmc_xr_math_tests COMMAND ovrmc_xr_math_tests)

	# End-to-end: a fake OpenXR runtime and a simulated rig around the built layer DLL, driven over
	# the real control channel. Uses the fixed control-channel and telemetry names: never run next to
	# another driver test, SteamVR with the driver, or motion software (it skips itself then).
	if(TARGET ovrmc_client)
		add_executable(ovrmc_xr_harness tests/xr_harness.cpp)
		target_include_directories(ovrmc_xr_harness PRIVATE "${OPENXR_INCLUDE_DIR}")
		target_link_libraries(ovrmc_xr_harness PRIVATE ovrmc_client ovrmc_core ovrmc_shared)
		target_compile_definitions(ovrmc_xr_harness PRIVATE
			"OXRMC_LAYER_DLL=\"$<TARGET_FILE:oxrmc_layer>\""
			"OXRMC_LAYER_NAME=\"${OXRMC_LAYER_NAME}\"")
		add_dependencies(ovrmc_xr_harness oxrmc_layer)
		add_test(NAME ovrmc_xr_harness COMMAND ovrmc_xr_harness)
		set_tests_properties(ovrmc_xr_harness PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
	endif()

	# A null OpenXR runtime (real D3D11 swapchains, headset on a simulated rig) for tests that go through
	# the real OpenXR loader. Never installed.
	add_library(oxrmc_null_runtime SHARED tests/null_runtime.cpp)
	target_include_directories(oxrmc_null_runtime PRIVATE "${OPENXR_INCLUDE_DIR}")
	target_link_libraries(oxrmc_null_runtime PRIVATE ovrmc_core ovrmc_shared d3d11 dxgi)
	set(OXRMC_NULL_RUNTIME_DIR "${CMAKE_BINARY_DIR}/oxrmc-null-runtime")
	set_target_properties(oxrmc_null_runtime PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${OXRMC_NULL_RUNTIME_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OXRMC_NULL_RUNTIME_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${OXRMC_NULL_RUNTIME_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${OXRMC_NULL_RUNTIME_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_DEBUG "${OXRMC_NULL_RUNTIME_DIR}")
	file(WRITE "${OXRMC_NULL_RUNTIME_DIR}/oxrmc_null_runtime.json"
		"{\n\t\"file_format_version\": \"1.0.0\",\n\t\"runtime\": {\n\t\t\"name\": \"OXRMC null runtime\",\n\t\t\"library_path\": \".\\\\oxrmc_null_runtime.dll\"\n\t}\n}\n")
	set(OXRMC_NULL_RUNTIME_DIR "${OXRMC_NULL_RUNTIME_DIR}" PARENT_SCOPE)
	set(OXRMC_LAYER_ROOT "${OXRMC_LAYER_ROOT}" PARENT_SCOPE)
	set(OXRMC_LAYER_NAME "${OXRMC_LAYER_NAME}" PARENT_SCOPE)
endif()
