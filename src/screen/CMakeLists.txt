# Screen correction for motion rigs with static monitors: counter-moves the in-game camera through
# FreeTrack / TrackIR / vJoy / UDP so the virtual cockpit stays locked to the physical one.
#   ovrmc_screen_core  Qt-free model, engine and outputs
#   clients/           freetrackclient64.dll, NPClient64.dll, TrackIR.exe (+ 32-bit DLLs when possible)
#   ovrmc-screen       Qt 6 Widgets application
# Everything the application needs ends up in ${CMAKE_BINARY_DIR}/screen.
option(OVRMC_BUILD_NPCLIENT "Build the TrackIR-API client pieces (NPClient DLLs, TrackIR.exe stand-in)" ON)
option(OVRMC_SCREEN_X86_CLIENTS "Also build the 32-bit client DLLs (needs the x86 MSVC toolset)" ON)
set(SCREEN_DIR "${CMAKE_BINARY_DIR}/screen")
set(OVRMC_CLIENT_OUTPUT_DIR "${SCREEN_DIR}")
file(MAKE_DIRECTORY "${SCREEN_DIR}")

add_library(ovrmc_screen_core STATIC
	spline.cpp spline.h
	filters.cpp filters.h
	profile.cpp profile.h
	games.cpp games.h
	model.cpp model.h
	outputs.cpp outputs.h
	engine.cpp engine.h
	screen_presets.cpp screen_presets.h screen_presets_data.cpp
	clients/fttypes.h)
target_link_libraries(ovrmc_screen_core PUBLIC ovrmc_core ovrmc_runtime ws2_32 winmm advapi32)

add_subdirectory(clients)

# Data files next to the program.
add_custom_target(ovrmc_screen_data ALL
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/THIRD-PARTY.md" "${SCREEN_DIR}/THIRD-PARTY.md"
	VERBATIM)

# ---- 32-bit client DLLs for 32-bit games: a separate configure with -A Win32.
set(OVRMC_SCREEN_X86_OK FALSE)
if(OVRMC_SCREEN_X86_CLIENTS AND CMAKE_GENERATOR MATCHES "Visual Studio")
	set(_x86_dir "${CMAKE_BINARY_DIR}/screen-clients-x86")
	execute_process(
		COMMAND ${CMAKE_COMMAND} -S "${CMAKE_CURRENT_SOURCE_DIR}/clients" -B "${_x86_dir}" -G "${CMAKE_GENERATOR}" -A Win32
		        "-DOVRMC_CLIENT_OUTPUT_DIR=${SCREEN_DIR}" "-DOVRMC_BUILD_NPCLIENT=${OVRMC_BUILD_NPCLIENT}"
		RESULT_VARIABLE _x86_result OUTPUT_VARIABLE _x86_out ERROR_VARIABLE _x86_err)
	if(_x86_result EQUAL 0)
		set(OVRMC_SCREEN_X86_OK TRUE)
		add_custom_target(ovrmc_screen_clients_x86 ALL
			COMMAND ${CMAKE_COMMAND} --build "${_x86_dir}" --config $<CONFIG>
			COMMENT "32-bit client DLLs (freetrackclient.dll, NPClient.dll)"
			VERBATIM)
		message(STATUS "ovrmc-screen: 32-bit client DLLs will be built (${_x86_dir})")
	else()
		message(STATUS "ovrmc-screen: x86 toolset not usable - the 32-bit client DLLs are skipped. "
		               "Build them later with the commands at the top of src/screen/clients/CMakeLists.txt.")
	endif()
endif()

if(OVRMC_BUILD_TESTS)
	add_executable(ovrmc_screen_tests tests/screen_tests.cpp tests/test_math.cpp tests/test_io.cpp tests/test_games.cpp tests/test_presets.cpp tests/test_util.h)
	target_link_libraries(ovrmc_screen_tests PRIVATE ovrmc_screen_core)
	target_compile_definitions(ovrmc_screen_tests PRIVATE "OVRMC_SCREEN_DIR=\"${SCREEN_DIR}\"")
	add_dependencies(ovrmc_screen_tests ovrmc_ftclient)
	set(_screen_groups spline model filters freetrack vjoy udp registry settings games presets e2e)
	if(OVRMC_BUILD_NPCLIENT)
		target_compile_definitions(ovrmc_screen_tests PRIVATE OVRMC_HAVE_NPCLIENT=1)
		add_dependencies(ovrmc_screen_tests ovrmc_npclient ovrmc_trackir_dummy)
		list(APPEND _screen_groups trackir)
	endif()
	foreach(group ${_screen_groups})
		add_test(NAME ovrmc_screen_${group} COMMAND ovrmc_screen_tests ${group})
	endforeach()
	set_tests_properties(ovrmc_screen_e2e PROPERTIES TIMEOUT 120)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app/CMakeLists.txt")
	add_subdirectory(app)
endif()
