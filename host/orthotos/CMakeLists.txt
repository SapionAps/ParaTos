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
foreach(file "${CMPT_LIBRARY}" "${PTOS_KERNEL_DIR}/include/mman.h" "${PTOS_KERNEL_DIR}/lib/ldso/launch.h"
		"${libc_library}" "${ortho_libdir}/objs/elfcrt0.o")
	if(NOT EXISTS "${file}")
		message(FATAL_ERROR "Missing native pTOS build input: ${file}")
	endif()
endforeach()
set(elfdir "${PTOS_KERNEL_DIR}/lib/ldso")
add_executable(orthotos graphics.c "${elfdir}/file_image.c" "${elfdir}/dynamic.c"
	"${elfdir}/image.c" "${elfdir}/image_plan.c" "${elfdir}/relocate.c"
	"${elfdir}/arch/m68k/image_abi.c" "${elfdir}/arch/m68k/reloc.c"
	"${elfdir}/arch/m68k/syscall.c" main.c image.c pexec.c gemdos.c entry.S ${PROJECT_SOURCE_DIR}/prg_image.c
	${PROJECT_SOURCE_DIR}/guest_launch.c ${PROJECT_SOURCE_DIR}/guest_launch_options.c "${ortho_libdir}/objs/elfcrt0.o")
target_compile_features(orthotos PRIVATE c_std_11)
target_include_directories(orthotos PRIVATE "${elfdir}" "${PROJECT_SOURCE_DIR}"
	"${elfdir}/arch/m68k" "${PTOS_KERNEL_DIR}/lib/gemlib"
	"${PTOS_KERNEL_DIR}/lib/vdi/include" "${PTOS_KERNEL_DIR}/lib/pt-libc/include")
target_compile_options(orthotos PRIVATE "-iquote${PTOS_KERNEL_DIR}/include" -m68020 -msoft-float ${ortho_abi_flag} -mlra
	$<$<COMPILE_LANGUAGE:C>:-fPIC> -ffunction-sections -fdata-sections -Wall -Wextra -Werror)
target_link_options(orthotos PRIVATE -m68020 -msoft-float ${ortho_abi_flag} -nostdlib -no-pie
	-Wl,-m,m68kelf,-e,_start,--dynamic-linker,/GEMSYS/LIB/M68K/LD.SO,--hash-style=sysv,-z,now,--gc-sections,--build-id=none,-z,noexecstack,-z,max-page-size=4096,-Ttext-segment=0x401000)
target_link_libraries(orthotos PRIVATE "${CMPT_LIBRARY}" "${libc_library}" gcc)
set_target_properties(orthotos PROPERTIES OUTPUT_NAME "ortho" SUFFIX ".tos")
