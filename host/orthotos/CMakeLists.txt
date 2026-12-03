set(PTOS_KERNEL_DIR "" CACHE PATH "pTOS checkout providing the native mapping and launch ABI headers")
set(PTOS_LIBC_BUILD_DIR "" CACHE PATH "m68k pt/libc build directory containing libc.a and objs/elfcrt0.o")
foreach(file "${PTOS_KERNEL_DIR}/include/mman.h" "${PTOS_KERNEL_DIR}/lib/ldso/launch.h"
		"${PTOS_LIBC_BUILD_DIR}/libc.a" "${PTOS_LIBC_BUILD_DIR}/objs/elfcrt0.o")
	if(NOT EXISTS "${file}")
		message(FATAL_ERROR "Missing native pTOS build input: ${file}")
	endif()
endforeach()
add_executable(orthotos main.c image.c pexec.c entry.S ${PROJECT_SOURCE_DIR}/prg_image.c
	${PROJECT_SOURCE_DIR}/guest_launch.c ${PROJECT_SOURCE_DIR}/guest_launch_options.c "${PTOS_LIBC_BUILD_DIR}/objs/elfcrt0.o")
target_compile_features(orthotos PRIVATE c_std_11)
target_include_directories(orthotos PRIVATE "${PROJECT_SOURCE_DIR}" "${PTOS_KERNEL_DIR}/lib/ldso"
	"${PTOS_KERNEL_DIR}/lib/pt-libc/include")
target_compile_options(orthotos PRIVATE "-iquote${PTOS_KERNEL_DIR}/include" -m68020 -mlra
	-fno-pie -ffunction-sections -fdata-sections -Wall -Wextra -Werror)
target_link_options(orthotos PRIVATE -m68020 -nostdlib -static -no-pie
	-Wl,-m,m68kelf,-e,_start,--emit-relocs,--gc-sections,--build-id=none,-z,noexecstack,-z,max-page-size=4096,-Ttext-segment=0x401000)
target_link_libraries(orthotos PRIVATE "${PTOS_LIBC_BUILD_DIR}/libc.a" gcc)
set_target_properties(orthotos PROPERTIES OUTPUT_NAME "ORTHOTOS" SUFFIX ".TOS")
