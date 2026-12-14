# ovrmc-screen: Qt 6 Widgets application. Skipped (not an error) when Qt 6 is not available.
find_package(Qt6 QUIET COMPONENTS Widgets)
if(NOT Qt6_FOUND OR NOT TARGET Qt6::Widgets)
	message(STATUS "ovrmc-screen: Qt 6 (Widgets) not found - the application is skipped (core library, client DLLs and "
	               "tests are still built). Pass -DCMAKE_PREFIX_PATH=<Qt dir>, e.g. C:/Qt/6.5.3/msvc2019_64.")
	return()
endif()
message(STATUS "ovrmc-screen: using Qt ${Qt6_VERSION} from ${Qt6_DIR}")

add_executable(ovrmc-screen WIN32
	main.cpp
	main_window.cpp
	main_window.h
	pages.cpp
	widgets.cpp
	widgets.h
	style.h
	qt_msvc_compat.h)
target_link_libraries(ovrmc-screen PRIVATE ovrmc_screen_core Qt6::Widgets urlmon)
if(OVRMC_BUILD_NPCLIENT)
	target_compile_definitions(ovrmc-screen PRIVATE OVRMC_HAVE_NPCLIENT=1)
	add_dependencies(ovrmc-screen ovrmc_npclient ovrmc_trackir_dummy)
endif()
add_dependencies(ovrmc-screen ovrmc_ftclient ovrmc_screen_data)
if(MSVC)
	# See qt_msvc_compat.h: lets the Qt 6.5 headers build with the VS 2026 standard library.
	target_compile_options(ovrmc-screen PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/qt_msvc_compat.h")
endif()
set_target_properties(ovrmc-screen PROPERTIES
	RUNTIME_OUTPUT_DIRECTORY "${SCREEN_DIR}"
	RUNTIME_OUTPUT_DIRECTORY_RELEASE "${SCREEN_DIR}"
	RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${SCREEN_DIR}"
	RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${SCREEN_DIR}"
	RUNTIME_OUTPUT_DIRECTORY_DEBUG "${SCREEN_DIR}")

# Qt runtime next to the exe. Manual equivalent:
#   <Qt>/bin/windeployqt.exe --no-translations --no-compiler-runtime <path>/ovrmc-screen.exe
option(OVRMC_SCREEN_DEPLOY "Run windeployqt after building ovrmc-screen" ON)
if(OVRMC_SCREEN_DEPLOY)
	get_target_property(_ovrmc_screen_qmake Qt6::qmake IMPORTED_LOCATION)
	get_filename_component(_ovrmc_screen_qt_bin "${_ovrmc_screen_qmake}" DIRECTORY)
	find_program(OVRMC_WINDEPLOYQT windeployqt HINTS "${_ovrmc_screen_qt_bin}")
	if(OVRMC_WINDEPLOYQT)
		add_custom_command(TARGET ovrmc-screen POST_BUILD
			COMMAND "${OVRMC_WINDEPLOYQT}" --no-translations --no-compiler-runtime --no-system-d3d-compiler
			        --no-opengl-sw "$<TARGET_FILE:ovrmc-screen>"
			COMMENT "windeployqt ovrmc-screen"
			VERBATIM)
	else()
		message(STATUS "ovrmc-screen: windeployqt not found - run it manually on the built exe.")
	endif()
endif()
