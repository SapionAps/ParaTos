# Linux and macOS share this backend; small platform differences stay here.
find_package(Threads REQUIRED)
add_executable(paratos main.c executable.c memory.c tasks.c image.c bios.c terminal.c
	cdev.c date.c dir.c file.c net.c path.c pexec.c proc.c signals.c sys.c tos_errors.c
	${PROJECT_SOURCE_DIR}/guest_keytbl.c ${PROJECT_SOURCE_DIR}/keytbl.c
	${PROJECT_SOURCE_DIR}/guest_launch.c ${PROJECT_SOURCE_DIR}/guest_launch_options.c)
target_include_directories(paratos PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(paratos PRIVATE gemdos mushashi Threads::Threads)
target_compile_options(paratos PRIVATE -std=c11)
target_compile_definitions(paratos PRIVATE _GNU_SOURCE)
set_target_properties(paratos PROPERTIES OUTPUT_NAME "para" SUFFIX ".tos"
	RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

if(BUILD_TESTING)
	add_subdirectory(${PROJECT_SOURCE_DIR}/tests/posix ${PROJECT_BINARY_DIR}/tests/posix)
endif()
