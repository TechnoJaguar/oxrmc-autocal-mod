set(OPENVR_INCLUDE "${CMAKE_SOURCE_DIR}/openvr/headers")
set(MINHOOK_DIR "${CMAKE_SOURCE_DIR}/third-party/MinHook")

add_library(driver_00vrmotioncompensation SHARED
	driver.cpp
	hooks.cpp
	service.cpp
)
target_include_directories(driver_00vrmotioncompensation PRIVATE "${OPENVR_INCLUDE}" "${MINHOOK_DIR}/include")
# The version goes into the first line of driver.log.
target_compile_definitions(driver_00vrmotioncompensation PRIVATE "OVRMC_APP_VERSION=\"${OVRMC_APP_VERSION}\"")
target_link_libraries(driver_00vrmotioncompensation PRIVATE
	ovrmc_core ovrmc_runtime ovrmc_shared
	"${MINHOOK_DIR}/lib/libMinHook-x64-v141-md$<$<CONFIG:Debug>:d>.lib"
)

# Assemble the SteamVR driver folder: <build>/00vrmotioncompensation/{driver.vrdrivermanifest,resources,bin/win64}
set(DRIVER_ROOT "${CMAKE_BINARY_DIR}/00vrmotioncompensation")
set_target_properties(driver_00vrmotioncompensation PROPERTIES
	RUNTIME_OUTPUT_DIRECTORY_RELEASE "${DRIVER_ROOT}/bin/win64"
	RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${DRIVER_ROOT}/bin/win64"
	RUNTIME_OUTPUT_DIRECTORY_DEBUG "${DRIVER_ROOT}/bin/win64"
)
add_custom_command(TARGET driver_00vrmotioncompensation POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		"${CMAKE_CURRENT_SOURCE_DIR}/driver.vrdrivermanifest" "${DRIVER_ROOT}/driver.vrdrivermanifest"
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${CMAKE_CURRENT_SOURCE_DIR}/resources" "${DRIVER_ROOT}/resources"
)

if(OVRMC_BUILD_TESTS)
	add_executable(ovrmc_driver_tests tests/pose_math_tests.cpp)
	target_include_directories(ovrmc_driver_tests PRIVATE "${OPENVR_INCLUDE}")
	target_link_libraries(ovrmc_driver_tests PRIVATE ovrmc_core ovrmc_shared)
	add_test(NAME ovrmc_driver_tests COMMAND ovrmc_driver_tests)

	# End-to-end test: a fake vrserver loads the built driver DLL, feeds it poses through the hooked
	# host interface and drives it over the real control channel. Needs the client library.
	if(TARGET ovrmc_client)
		add_executable(ovrmc_host_harness tests/host_harness.cpp)
		target_include_directories(ovrmc_host_harness PRIVATE "${OPENVR_INCLUDE}")
		target_link_libraries(ovrmc_host_harness PRIVATE ovrmc_client ovrmc_shared)
		target_compile_definitions(ovrmc_host_harness PRIVATE
			"OVRMC_DRIVER_DLL=\"$<TARGET_FILE:driver_00vrmotioncompensation>\"")
		add_dependencies(ovrmc_host_harness driver_00vrmotioncompensation)
		add_test(NAME ovrmc_host_harness COMMAND ovrmc_host_harness)
		# The control channel uses fixed kernel object names: never run next to another test.
		set_tests_properties(ovrmc_host_harness PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
	endif()
endif()
