# ovrmc-wizard: first-run setup wizard (Qt 6 Widgets + OpenVR overlay), its UI-independent logic
# library, unit tests, and the rig simulator used for the end-to-end test.
set(OPENVR_DIR "${CMAKE_SOURCE_DIR}/openvr")

# ---- logic: state machine + telemetry sender. No Qt, no OpenVR; talks to the driver through ovrmc_client only.
add_library(ovrmc_wizard_logic STATIC
	wizard_core.cpp
	wizard_core.h
	motion_sender.cpp
	motion_sender.h
	motion_packets.h
	driver_link.h
	demo_link.h
	rig_model.h
	udp_listener.h)
target_link_libraries(ovrmc_wizard_logic PUBLIC ovrmc_client ws2_32)

if(OVRMC_BUILD_TESTS)
	add_executable(ovrmc_wizard_tests tests/wizard_tests.cpp)
	target_link_libraries(ovrmc_wizard_tests PRIVATE ovrmc_wizard_logic)
	add_test(NAME ovrmc_wizard_tests COMMAND ovrmc_wizard_tests)
	# Includes ~40 s of real-time closed-loop tests of the telemetry sender on private UDP ports.
	set_tests_properties(ovrmc_wizard_tests PROPERTIES TIMEOUT 180)
endif()

# ---- the wizard itself. Skipped (not an error) when Qt 6 is not available.
find_package(Qt6 QUIET COMPONENTS Widgets)
if(NOT Qt6_FOUND OR NOT TARGET Qt6::Widgets)
	message(STATUS "ovrmc-wizard: Qt 6 (Widgets) not found - the setup wizard is skipped. "
	               "Pass -DCMAKE_PREFIX_PATH=<Qt dir>, e.g. C:/Qt/6.5.3/msvc2019_64, to build it.")
else()
	message(STATUS "ovrmc-wizard: using Qt ${Qt6_VERSION} from ${Qt6_DIR}")
	add_executable(ovrmc-wizard WIN32
		main.cpp
		wizard_widget.cpp
		wizard_widget.h
		vr_overlay.cpp
		vr_overlay.h
		qt_msvc_compat.h)
	target_include_directories(ovrmc-wizard PRIVATE "${OPENVR_DIR}/headers")
	target_link_libraries(ovrmc-wizard PRIVATE ovrmc_wizard_logic Qt6::Widgets "${OPENVR_DIR}/lib/win64/openvr_api.lib" d3d11 dxgi)
	# --openxr: the wizard as an OpenXR application of its own, for the OpenXR layer (src/xrlayer).
	if(OPENXR_INCLUDE_DIR)
		ovrmc_openxr_loader()
		target_sources(ovrmc-wizard PRIVATE xr_overlay.cpp xr_overlay.h headset_surface.h)
		target_compile_definitions(ovrmc-wizard PRIVATE OVRMC_WIZARD_OPENXR)
		target_include_directories(ovrmc-wizard PRIVATE "${OPENXR_INCLUDE_DIR}")
		target_link_libraries(ovrmc-wizard PRIVATE openxr_loader)
	endif()
	if(MSVC)
		# See qt_msvc_compat.h: lets the Qt 6.5 headers build with the VS 2026 standard library.
		target_compile_options(ovrmc-wizard PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/qt_msvc_compat.h")
	endif()

	# The driver starts <driver root>/wizard/ovrmc-wizard.exe on the first run.
	set(WIZARD_DIR "${CMAKE_BINARY_DIR}/00vrmotioncompensation/wizard")
	set_target_properties(ovrmc-wizard PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${WIZARD_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_RELEASE "${WIZARD_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${WIZARD_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${WIZARD_DIR}"
		RUNTIME_OUTPUT_DIRECTORY_DEBUG "${WIZARD_DIR}")
	add_custom_command(TARGET ovrmc-wizard POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${OPENVR_DIR}/bin/win64/openvr_api.dll" "${WIZARD_DIR}/openvr_api.dll"
		VERBATIM)

	if(OVRMC_BUILD_TESTS)
		# Keyboard, mouse and gaze-dwell input against an off-screen page (needs a desktop session).
		add_test(NAME ovrmc_wizard_ui_selftest COMMAND ovrmc-wizard --ui-selftest)
		set_tests_properties(ovrmc_wizard_ui_selftest PROPERTIES TIMEOUT 60)
	endif()

	# Qt runtime next to the exe. Manual equivalent:
	#   <Qt>/bin/windeployqt.exe --no-translations --no-compiler-runtime <path>/ovrmc-wizard.exe
	option(OVRMC_WIZARD_DEPLOY "Run windeployqt after building ovrmc-wizard" ON)
	if(OVRMC_WIZARD_DEPLOY)
		get_target_property(_ovrmc_wizard_qmake Qt6::qmake IMPORTED_LOCATION)
		get_filename_component(_ovrmc_wizard_qt_bin "${_ovrmc_wizard_qmake}" DIRECTORY)
		find_program(OVRMC_WINDEPLOYQT windeployqt HINTS "${_ovrmc_wizard_qt_bin}")
		if(OVRMC_WINDEPLOYQT)
			add_custom_command(TARGET ovrmc-wizard POST_BUILD
				COMMAND "${OVRMC_WINDEPLOYQT}" --no-translations --no-compiler-runtime --no-system-d3d-compiler
				        --no-opengl-sw "$<TARGET_FILE:ovrmc-wizard>"
				COMMENT "windeployqt ovrmc-wizard"
				VERBATIM)
		else()
			message(STATUS "ovrmc-wizard: windeployqt not found - run it manually on the built exe.")
		endif()
	endif()
endif()

# ---- rig simulator: plays SteamVR + rig + motion software around the real driver DLL (no hardware needed).
if(OVRMC_BUILD_TESTS AND TARGET driver_00vrmotioncompensation)
	add_executable(ovrmc_rig_sim tests/rig_sim.cpp)
	target_include_directories(ovrmc_rig_sim PRIVATE "${OPENVR_DIR}/headers")
	target_link_libraries(ovrmc_rig_sim PRIVATE ovrmc_wizard_logic)
	target_compile_definitions(ovrmc_rig_sim PRIVATE
		"OVRMC_DRIVER_DLL=\"$<TARGET_FILE:driver_00vrmotioncompensation>\"")
	add_dependencies(ovrmc_rig_sim driver_00vrmotioncompensation)
	if(TARGET ovrmc-wizard)
		target_compile_definitions(ovrmc_rig_sim PRIVATE "OVRMC_WIZARD_EXE=\"$<TARGET_FILE:ovrmc-wizard>\"")
		add_dependencies(ovrmc_rig_sim ovrmc-wizard)
		# End-to-end: simulator + `ovrmc-wizard --desktop --auto` for the telemetry path with external motion,
		# the built-in sender (DiRT packets, inverted profile axis) and the physical-tracker path.
		# Uses the fixed control-channel names: never run next to another driver test, never while SteamVR runs.
		add_test(NAME ovrmc_wizard_e2e COMMAND ovrmc_rig_sim --e2e)
		set_tests_properties(ovrmc_wizard_e2e PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
	endif()
endif()
