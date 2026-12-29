project (mushashi LANGUAGES C)

set (M68KMAKE_SOURCES m68kmake.c)
set (M68KMAKE_INPUT m68k_in.c)
set (SOURCE_FILES m68kcpu.c m68kdasm.c)
if(NOT PARATOS_M68K_NATIVE)
	list(APPEND SOURCE_FILES m68kfpu.c softfloat/softfloat.c)
endif()
set (GEN_OPCODE_FILES m68kopnz.c m68kopdm.c m68kopac.c)
set (GEN_SOURCE_FILES m68kops.c)
if(NOT M68K_THREADED_DISPATCH)
	list(APPEND GEN_SOURCE_FILES ${GEN_OPCODE_FILES})
endif()
include_directories( ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR} )

if(CMAKE_CROSSCOMPILING)
	find_program(PARATOS_HOST_CC NAMES cc gcc clang)
	if(NOT PARATOS_HOST_CC)
		message(FATAL_ERROR "A native C compiler is needed for m68kmake")
	endif()
	set(M68KMAKE_EXE ${CMAKE_CURRENT_BINARY_DIR}/m68kmake-host)
	add_custom_command(OUTPUT ${M68KMAKE_EXE}
		COMMAND ${PARATOS_HOST_CC} ${CMAKE_CURRENT_SOURCE_DIR}/m68kmake.c -o ${M68KMAKE_EXE}
		DEPENDS m68kmake.c VERBATIM)
else()
	add_executable(m68kmake ${M68KMAKE_SOURCES})
	set(M68KMAKE_EXE $<TARGET_FILE:m68kmake>)
endif()
add_custom_command (
  OUTPUT m68kops.c m68kops.h m68kdispatch.inc ${GEN_OPCODE_FILES}
  COMMAND ${M68KMAKE_EXE} . ${CMAKE_CURRENT_SOURCE_DIR}/${M68KMAKE_INPUT}
  DEPENDS ${M68KMAKE_EXE} ${M68KMAKE_INPUT}
  VERBATIM
  )

add_library (mushashi STATIC ${SOURCE_FILES} ${GEN_SOURCE_FILES})
target_compile_features(mushashi PUBLIC c_std_11)
foreach(src ${GEN_SOURCE_FILES})
	list(APPEND MUSASHI_GENERATED_SOURCES ${CMAKE_CURRENT_BINARY_DIR}/${src})
endforeach()
set(MUSASHI_GENERATED_SOURCES ${MUSASHI_GENERATED_SOURCES} PARENT_SCOPE)
