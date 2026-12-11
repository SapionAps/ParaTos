if(NOT PTOS_LIBCMINI_ROOT OR NOT PTOS_LIBCMINI_ARCHIVE OR NOT EXISTS "${PTOS_ELF_CRT0}")
	message(FATAL_ERROR "Set PTOS_LIBCMINI_ROOT, PTOS_LIBCMINI_ARCHIVE and PTOS_ELF_CRT0; see host/ptos/README.txt")
endif()

if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
	set(PTOS_ARCH_SOURCE x32/call.c)
	set(PTOS_GUEST_ARCH X32)
elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "arm")
	set(PTOS_ARCH_SOURCE arm/call.c)
	set(PTOS_GUEST_ARCH ARM)
else()
	message(FATAL_ERROR "Unsupported pTOS architecture: ${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(PTOS_KERNEL_DIR "" CACHE PATH "Built pTOS checkout for the graphics ABI and optional real-kernel tests")
set(PTOS_VDI_LIBRARY "" CACHE FILEPATH "Optional pTOS libvdi.so")
set(PTOS_SHARED_LIBC "" CACHE FILEPATH "pTOS libc.so matching libvdi.so")
set(PTOS_AES_LIBRARY "" CACHE FILEPATH "Optional native libaes.so for classic OBJECT tree operations")
option(PARATOS_NATIVE_AES "Use the experimental image-free native AES runtime" OFF)
option(PARATOS_GUEST_AES "Embed the fixed-address m68000 libaes image" OFF)
function(ptos_executable target image_base)
	target_compile_features(${target} PRIVATE c_std_11)
	target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
	target_link_options(${target} PRIVATE -nostdlib -no-pie
		-Wl,--build-id=none,-z,noexecstack,-z,max-page-size=0x1000
		${PTOS_ELF_CRT0})
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${PTOS_ELF_CRT0}")
	if(ARGV2 STREQUAL "SHARED_VDI")
		set(loader "${PTOS_KERNEL_DIR}/obj/ldso/ld.so")
		set(compat "${PTOS_KERNEL_DIR}/obj/ldso/runtime/GEMSYS/LIB/${PTOS_GUEST_ARCH}/LIBCMPT.SO")
		foreach(file "${PTOS_VDI_LIBRARY}" "${PTOS_SHARED_LIBC}" "${loader}" "${compat}" "${PTOS_KERNEL_DIR}/include/libvdi_driver.h")
			if(NOT EXISTS "${file}")
				message(FATAL_ERROR "Missing native pTOS graphics build input: ${file}")
			endif()
		endforeach()
		get_filename_component(vdi_dir "${PTOS_VDI_LIBRARY}" DIRECTORY)
		if(CMAKE_SYSTEM_PROCESSOR STREQUAL "arm")
			# GNU ld places the load/ELF headers a page below ARM's text.
			math(EXPR image_base "${image_base} + 4096" OUTPUT_FORMAT HEXADECIMAL)
		endif()
		set_property(TARGET ${target} mushashi PROPERTY POSITION_INDEPENDENT_CODE ON)
		target_compile_definitions(${target} PRIVATE PARATOS_PTOS_VDI=1)
		target_include_directories(${target} PRIVATE "${PTOS_KERNEL_DIR}/lib/gemlib" "${PTOS_KERNEL_DIR}/lib/vdi/include")
		# Use GOT references for shared data, even when linking a fixed ELF image.
		target_compile_options(${target} PRIVATE -fPIC "-iquote${PTOS_KERNEL_DIR}/include")
		target_link_libraries(${target} PRIVATE "${PTOS_VDI_LIBRARY}" "${PTOS_SHARED_LIBC}" "${compat}" "${loader}")
		target_link_options(${target} PRIVATE -Wl,--hash-style=sysv,-z,now,-rpath-link,${vdi_dir},--dynamic-linker,/GEMSYS/LIB/${PTOS_GUEST_ARCH}/LD.SO)
	else()
		target_link_libraries(${target} PRIVATE ${PTOS_LIBCMINI_ARCHIVE})
		target_link_options(${target} PRIVATE -static -Wl,--emit-relocs,-z,noseparate-code)
	endif()
	target_link_options(${target} PRIVATE -Wl,-Ttext-segment=${image_base})
	if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
		target_link_options(${target} PRIVATE -Wl,-m,elf32_x86_64)
	else()
		target_link_libraries(${target} PRIVATE gcc)
	endif()
	set_target_properties(${target} PROPERTIES SUFFIX ".prg")
endfunction()

add_executable(paratos main.c native.c ${PTOS_ARCH_SOURCE} vdi_native.c
	${PROJECT_SOURCE_DIR}/guest_launch.c ${PROJECT_SOURCE_DIR}/guest_launch_options.c
	memory.c ${PROJECT_SOURCE_DIR}/prg_image.c loader.c process.c files.c sockets.c filesystem.c native_search.c vdi.c signals.c
	${PROJECT_SOURCE_DIR}/guest_signals.c
	${PROJECT_SOURCE_DIR}/guest_keytbl.c ${PROJECT_SOURCE_DIR}/keytbl.c
	${PROJECT_SOURCE_DIR}/vdi/vdi.c dispatch.c runtime.c)
target_include_directories(paratos PRIVATE ${PROJECT_SOURCE_DIR}/mushashi)
target_link_libraries(paratos PRIVATE mushashi)
if(PTOS_VDI_LIBRARY)
	target_sources(paratos PRIVATE linea.c)
	ptos_executable(paratos 0x41000000 SHARED_VDI)
else()
	ptos_executable(paratos 0x41000000)
endif()
set_target_properties(paratos PROPERTIES OUTPUT_NAME "para" SUFFIX ".tos")

if(PARATOS_GUEST_AES)
	if(NOT PTOS_VDI_LIBRARY OR NOT EXISTS "${PTOS_KERNEL_DIR}/include/aes_prg.h")
		message(FATAL_ERROR "The guest AES image requires the native VDI and pTOS classic AES ABI")
	endif()
	find_program(PARATOS_M68K_CC NAMES m68k-unknown-ptos-prgelf-gcc m68k-atari-mintelf-gcc)
	find_program(PARATOS_GNU_MAKE NAMES gmake make)
	if(NOT PARATOS_M68K_CC OR NOT PARATOS_GNU_MAKE)
		message(FATAL_ERROR "The guest AES image requires GNU Make and a pTOS SDK or MiNT ELF m68k compiler")
	endif()
	enable_language(ASM)
	set(aes_source "${PROJECT_SOURCE_DIR}/guest/aes")
	set(aes_build "${CMAKE_CURRENT_BINARY_DIR}/guest-aes")
	set(PARATOS_AES_IMAGE "${aes_build}/libaes.img")
	add_custom_target(guest-aes-image
		COMMAND "${CMAKE_COMMAND}" -E make_directory "${aes_build}"
		COMMAND "${PARATOS_GNU_MAKE}" -C "${PTOS_KERNEL_DIR}" -f "${aes_source}/build.mk"
			"BUILD=${aes_build}" "GUEST_CC=${PARATOS_M68K_CC}" image
		BYPRODUCTS "${PARATOS_AES_IMAGE}"
		VERBATIM)
	configure_file(aes_embed.S.in aes_embed.S @ONLY)
	set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/aes_embed.S"
		PROPERTIES OBJECT_DEPENDS "${PARATOS_AES_IMAGE}")
	add_dependencies(paratos guest-aes-image)
	target_include_directories(paratos PRIVATE "${PTOS_KERNEL_DIR}/lib/aes")
	target_sources(paratos PRIVATE aes_image.c aes_host.c aes_vdi.c
		"${PTOS_KERNEL_DIR}/lib/aes/vdi_binding.c"
		"${CMAKE_CURRENT_BINARY_DIR}/aes_embed.S")
	target_link_options(paratos PRIVATE -Wl,-z,separate-code)
	target_compile_definitions(paratos PRIVATE PARATOS_GUEST_AES=1)
	target_compile_definitions(mushashi PRIVATE PARATOS_GUEST_AES=1)
endif()

if(PARATOS_NATIVE_AES AND (PARATOS_GUEST_AES OR NOT PTOS_AES_LIBRARY))
	message(FATAL_ERROR "PARATOS_NATIVE_AES requires PTOS_AES_LIBRARY and PARATOS_GUEST_AES=OFF")
endif()
if(PTOS_AES_LIBRARY)
	if((NOT PARATOS_GUEST_AES AND NOT PARATOS_NATIVE_AES) OR
	   NOT PTOS_VDI_LIBRARY OR NOT EXISTS "${PTOS_AES_LIBRARY}" OR
	   NOT EXISTS "${PTOS_KERNEL_DIR}/include/libaes_classic.h")
		message(FATAL_ERROR "Native classic AES requires matching pTOS libaes.so and libvdi.so")
	endif()
	target_sources(paratos PRIVATE aes_classic.c)
	target_link_libraries(paratos PRIVATE "${PTOS_AES_LIBRARY}")
	target_compile_definitions(paratos PRIVATE PARATOS_NATIVE_AES_TREE=1)
	if(PARATOS_NATIVE_AES)
		target_compile_definitions(paratos PRIVATE PARATOS_NATIVE_AES=1)
	endif()
endif()

if(CMAKE_SYSTEM_PROCESSOR STREQUAL "arm")
	if(BUILD_TESTING)
		enable_language(ASM)
		add_executable(ptos_arm_abi native.c ${PTOS_ARCH_SOURCE}
			${PROJECT_SOURCE_DIR}/tests/ptos/arm_abi.c
			${PROJECT_SOURCE_DIR}/tests/ptos/arm_abi.S)
		target_include_directories(ptos_arm_abi PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
		target_compile_options(ptos_arm_abi PRIVATE -Wall -Wextra -Werror)
		target_link_options(ptos_arm_abi PRIVATE -nostdlib -static
			-Wl,--build-id=none,-z,noexecstack
			-T${PROJECT_SOURCE_DIR}/tests/ptos/arm_abi.ld)
		set_property(TARGET ptos_arm_abi APPEND PROPERTY LINK_DEPENDS
			${PROJECT_SOURCE_DIR}/tests/ptos/arm_abi.ld)
		find_program(PTOS_QEMU_ARM qemu-system-arm)
		if(PTOS_QEMU_ARM)
			add_test(NAME ptos_arm_abi COMMAND ${PTOS_QEMU_ARM}
				-M virt -cpu cortex-a7 -m 128 -nic none
				-display none -serial none -monitor none
				-semihosting-config enable=on,target=native
				-kernel $<TARGET_FILE:ptos_arm_abi>)
			set_tests_properties(ptos_arm_abi PROPERTIES TIMEOUT 15
				PASS_REGULAR_EXPRESSION "ARM pTOS SVC ABI: PASS"
				FAIL_REGULAR_EXPRESSION "FAIL")
		endif()
	endif()
endif()

if(BUILD_TESTING AND PTOS_KERNEL_DIR)
	include(${PROJECT_SOURCE_DIR}/tests/ptos/kernel.cmake)
endif()
