set(PTOS_KERNEL_DIR "" CACHE PATH "pTOS checkout providing the native mapping and launch ABI headers")
set(PTOS_LIBC_BUILD_DIR "" CACHE PATH "m68k pt/libc build directory containing shared libc, libcmpt and the ELF startup object")
option(ORTHOTOS_FASTCALL "Use the m68k register ABI for OrthoTOS and its libraries" OFF)
set(ortho_libdir "${PTOS_LIBC_BUILD_DIR}")
set(cmpt_dir "${PTOS_LIBC_BUILD_DIR}/cmpt/m68k-unknown-ptos-prgelf")
set(libc_dir "${PTOS_LIBC_BUILD_DIR}/shared/m68k-unknown-ptos-prgelf")
if(ORTHOTOS_FASTCALL)
	set(ortho_abi_flag -mfastcall)
	execute_process(COMMAND "${CMAKE_C_COMPILER}" -m68020 -mfastcall -print-multi-directory
		OUTPUT_VARIABLE multilib OUTPUT_STRIP_TRAILING_WHITESPACE)
	set(ortho_libdir "${ortho_libdir}/${multilib}")
	set(libc_library "${libc_dir}/mfastcall/libcf.so")
	set(CMPT_LIBRARY "${cmpt_dir}/mfastcall/libcmptf.so")
else()
	set(ortho_abi_flag -mno-fastcall)
	set(libc_library "${libc_dir}/libc.so")
	set(CMPT_LIBRARY "${cmpt_dir}/libcmpt.so")
endif()
set(PTOS_LDSO "${PTOS_KERNEL_DIR}/obj/ldso/ld.so" CACHE FILEPATH "Built m68k pTOS ELF interpreter")
foreach(file "${PTOS_LDSO}" "${CMPT_LIBRARY}" "${PTOS_KERNEL_DIR}/include/mman.h" "${PTOS_KERNEL_DIR}/lib/ldso/launch.h"
		"${libc_library}" "${ortho_libdir}/objs/elfcrt0.o")
	if(NOT EXISTS "${file}")
		message(FATAL_ERROR "Missing native pTOS build input: ${file}")
	endif()
endforeach()
add_executable(paratos ../aes_classic.c aes_native.c graphics.c main.c image.c pexec.c gemdos.c entry.S virtual_cpu.c ${PROJECT_SOURCE_DIR}/prg_image.c
	${PROJECT_SOURCE_DIR}/keytbl.c
	${PROJECT_SOURCE_DIR}/guest_launch.c ${PROJECT_SOURCE_DIR}/guest_launch_options.c "${ortho_libdir}/objs/elfcrt0.o")
target_compile_features(paratos PRIVATE c_std_11)
target_compile_definitions(paratos PRIVATE PARATOS_ORTHOTOS=1)
target_include_directories(paratos PRIVATE "${PTOS_KERNEL_DIR}/lib/ldso" "${PROJECT_SOURCE_DIR}"
	"${PTOS_KERNEL_DIR}/lib/gemlib"
	"${PTOS_KERNEL_DIR}/lib/vdi/include" "${PTOS_KERNEL_DIR}/lib/pt-libc/include")
target_compile_options(paratos PRIVATE "-iquote${PTOS_KERNEL_DIR}/include" -m68020 -msoft-float ${ortho_abi_flag} -mlra
	$<$<COMPILE_LANGUAGE:C>:-fPIC> -ffunction-sections -fdata-sections -Wall -Wextra -Werror)
target_link_options(paratos PRIVATE -m68020 -msoft-float ${ortho_abi_flag} -nostdlib -no-pie
	-Wl,-m,m68kelf,-e,_start,--dynamic-linker,/GEMSYS/LIB/M68K/LD.SO,--hash-style=sysv,-z,now,--gc-sections,--build-id=none,-z,noexecstack,-z,max-page-size=4096,-Ttext-segment=0x401000)
target_compile_options(mushashi PRIVATE -m68020 -msoft-float ${ortho_abi_flag} -mlra -fPIC)
target_include_directories(mushashi PRIVATE "${PTOS_KERNEL_DIR}/lib/pt-libc/include")
target_link_libraries(paratos PRIVATE mushashi "${CMPT_LIBRARY}" "${libc_library}" "${PTOS_LDSO}" gcc)
set_target_properties(paratos PROPERTIES OUTPUT_NAME "para" SUFFIX ".tos")

# Older pTOS build rules still expect this target and filename.
add_custom_target(orthotos
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:paratos>" "$<TARGET_FILE_DIR:paratos>/ortho.tos"
	DEPENDS paratos)
