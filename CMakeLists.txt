cmake_minimum_required(VERSION 3.13)
project(ParaTos LANGUAGES C)

option(PARATOS_PTOS "Build a pTOS backend" OFF)
include(CTest)
if(CMAKE_SYSTEM_NAME STREQUAL "Generic" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "m68k")
	enable_language(ASM)
	set(PARATOS_M68K_NATIVE ON)
	set(PARATOS_PTOS ON)
endif()

option(M68K_EMULATE_TIMING "Account for 68k cycles instead of instructions" OFF)
option(M68K_THREADED_DISPATCH "Use a computed-goto Musashi interpreter" OFF)
if(M68K_THREADED_DISPATCH)
	include(CheckCSourceCompiles)
	function(check_musashi_dispatch)
		set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
		check_c_source_compiles(
			"int dispatch(void) { static const void *const targets[] = { &&done }; goto *targets[0]; done: return 0; }"
			PARATOS_HAVE_COMPUTED_GOTO)
	endfunction()
	check_musashi_dispatch()
	if(NOT PARATOS_HAVE_COMPUTED_GOTO)
		message(FATAL_ERROR "M68K_THREADED_DISPATCH needs labels as values. Configure with -DM68K_THREADED_DISPATCH=OFF.")
	endif()
endif()
add_compile_definitions(
	M68K_EMULATE_TIMING=$<BOOL:${M68K_EMULATE_TIMING}>
	M68K_THREADED_DISPATCH=$<BOOL:${M68K_THREADED_DISPATCH}>)

if(PARATOS_PTOS)
	if(NOT PARATOS_M68K_NATIVE)
		option(CMAKE_INTERPROCEDURAL_OPTIMIZATION "Use link-time optimization in the native pTOS build" ON)
	endif()
	add_compile_definitions(PARATOS_PTOS=1)
endif()
if(PARATOS_M68K_NATIVE)
	add_compile_definitions(PARATOS_M68K_NATIVE=1 M68K_INSTRUCTION_HOOK=1)
endif()
add_subdirectory (mushashi)

if(PARATOS_M68K_NATIVE)
	add_subdirectory(host/orthotos)
	return()
endif()

if(PARATOS_PTOS)
	add_subdirectory(host/ptos)
	return()
endif()
add_subdirectory (gemdos)

if (CMAKE_C_COMPILER_ID MATCHES "Clang")
	add_compile_options(
		-Wno-sign-conversion
		-Wno-shorten-64-to-32
		-Wno-implicit-int-conversion
		-Wno-unused-parameter
		-Wno-pointer-sign
		-Wno-logical-op-parentheses
		-Wno-gnu-statement-expression-from-macro-expansion
		-Wno-unreachable-code-generic-assoc
		-Wno-parentheses
		-Wno-sign-compare
	)
endif ()

add_subdirectory(host/posix)

if(BUILD_TESTING)
	add_subdirectory(tests/mushashi)
endif()

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_subdirectory(tests/ptos)
endif()
