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
set(PTOS_AES_LIBRARY "" CACHE FILEPATH "Optional pTOS libaes.so for classic GEM")
option(PTOS_LTO_PIC_WORKAROUND "Keep PIC at the LTO link for older pTOS loaders" ON)
set(PARATOS_NATIVE_AES FALSE)
if(PTOS_AES_LIBRARY)
	set(PARATOS_NATIVE_AES TRUE)
endif()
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
		# Disable the link workaround once LD.SO supports COPY relocations (pTOS #1162).
		if(CMAKE_INTERPROCEDURAL_OPTIMIZATION AND PTOS_LTO_PIC_WORKAROUND)
			target_link_options(${target} PRIVATE -fPIC)
		endif()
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

if(PARATOS_NATIVE_AES)
	if(NOT PTOS_VDI_LIBRARY OR NOT EXISTS "${PTOS_AES_LIBRARY}" OR
	   NOT EXISTS "${PTOS_KERNEL_DIR}/include/libaes_classic.h")
		message(FATAL_ERROR "Classic AES requires matching pTOS libaes.so and libvdi.so")
	endif()
	target_sources(paratos PRIVATE aes_classic.c)
	target_link_libraries(paratos PRIVATE "${PTOS_AES_LIBRARY}")
	target_compile_definitions(paratos PRIVATE PARATOS_NATIVE_AES=1)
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
