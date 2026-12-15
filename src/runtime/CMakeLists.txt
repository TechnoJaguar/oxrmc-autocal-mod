add_library(ovrmc_runtime STATIC
	config.cpp
	hotkeys.cpp
	sound.cpp
	recorder.cpp
	control_server.cpp
	room.cpp
	runtime.h
	runtime_internal.h
)
target_link_libraries(ovrmc_runtime PUBLIC ovrmc_shared winmm shell32 ole32 advapi32 uuid)

if(OVRMC_BUILD_TESTS)
	add_executable(ovrmc_runtime_tests tests/runtime_tests.cpp)
	target_link_libraries(ovrmc_runtime_tests PRIVATE ovrmc_runtime)
	foreach(group config hotkeys sound recorder control)
		add_test(NAME ovrmc_runtime_${group} COMMAND ovrmc_runtime_tests ${group})
	endforeach()
endif()
