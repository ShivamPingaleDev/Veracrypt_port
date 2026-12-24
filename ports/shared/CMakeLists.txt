cmake_minimum_required(VERSION 3.18)
project(vc_mobile C CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_C_STANDARD 11)

# OFF on master later: keep File.cpp OTG dispatch inert and skip the USB sim test.
option(VC_PORT_OTG "Whole-disk USB File slots (/vcport-otg-dev)" ON)

if(NOT VC_SRC)
	foreach(_candidate
		"${CMAKE_CURRENT_SOURCE_DIR}/../../src"
		"${CMAKE_CURRENT_SOURCE_DIR}/../veracrypt/src"
		"${CMAKE_CURRENT_SOURCE_DIR}/veracrypt/src")
		if(EXISTS "${_candidate}/Volume/Volume.h")
			set(VC_SRC "${_candidate}")
			break()
		endif()
	endforeach()
endif()
if(NOT VC_SRC)
	message(FATAL_ERROR "Set VC_SRC to the VeraCrypt src tree (clone ShivamPingaleDev/Veracrypt_port).")
endif()

add_definitions(
	-DTC_UNIX
	-D_FILE_OFFSET_BITS=64
	-D_LARGEFILE_SOURCE
	-DARGON2_NO_THREADS
	-DTC_PORT_NO_TOKEN
)
if(ANDROID)
	add_definitions(-DTC_LINUX -DTC_ANDROID)
	# NDK never assembles Aes_hw_cpu.asm (CRYPTOPP_DISABLE_X86ASM). Without
	# these, Cipher.cpp and cpu.c still demand AES-NI / SHA-NI objects on
	# x86 and x86_64 emulator slices.
	if(ANDROID_ABI MATCHES "^x86")
		add_definitions(-DCRYPTOPP_DISABLE_AESNI -DCRYPTOPP_DISABLE_SHANI)
	endif()
	# C11 inline in cpu.c does not emit CPU_QueryAES/SHA2 at -O0 (Android
	# Studio / connectedDebug). GNU89 inline keeps ARM crypto detection.
	# arm64 also needs +crypto so DetectArmFeatures / Aes_hw_armv8 agree.
	if(ANDROID_ABI STREQUAL "arm64-v8a")
		set_source_files_properties("${VC_SRC}/Crypto/cpu.c"
			PROPERTIES COMPILE_FLAGS "-fgnu89-inline -march=armv8-a+crypto")
	else()
		set_source_files_properties("${VC_SRC}/Crypto/cpu.c"
			PROPERTIES COMPILE_FLAGS "-fgnu89-inline")
	endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
	add_definitions(-DTC_MACOSX -DTC_IOS)
elseif(APPLE)
	add_definitions(-DTC_MACOSX)
else()
	add_definitions(-DTC_LINUX)
	# Host Linux CI is x86_64. cpu.c wants TrySHA256 from Sha2Intel.c unless SHANI is off.
	if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64|i.86")
		add_definitions(-DCRYPTOPP_DISABLE_AESNI -DCRYPTOPP_DISABLE_SHANI)
	endif()
endif()

include_directories(
	${CMAKE_CURRENT_SOURCE_DIR}
	${VC_SRC}
	${VC_SRC}/Crypto
	${VC_SRC}/Crypto/Argon2/include
	${VC_SRC}/PKCS11
)

include("${CMAKE_CURRENT_SOURCE_DIR}/upstream-sources.cmake")
# CRYPTOPP_DISABLE_X86ASM also defines CRYPTOPP_DISABLE_ASM, which makes Sha2.c
# compile out every optimized SHA-256 path, including the ARMv8 SHA-256 one.
# Keep it off on arm64 (as upstream's src/Makefile does) so sha256_armv8.c is
# actually used. Other uses of the macro are x86_64-only, so arm64 only gains
# the SHA-256 hardware path. x86 and x86_64 slices still need it: the NDK and
# host CI never assemble upstream's x86 .asm files.
if(NOT _vc_arm64)
	add_definitions(-DCRYPTOPP_DISABLE_X86ASM)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/overlay.cmake")

add_library(vc_mobile STATIC
	vc_mobile.cpp
	vc_exfat.cpp
	vc_wrap.cpp
	vc_progress.cpp
	vc_inplace.cpp
	vc_memtag.cpp
	${VC_CRYPTO}
	${VC_VOLUME}
	${VC_PLATFORM}
	${VC_COMMON}
)

# Whole-disk USB slots are Android-only. iOS always uses the stub.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
	set(VC_PORT_OTG OFF)
endif()
if(VC_PORT_OTG)
	target_sources(vc_mobile PRIVATE vc_otg_dev.cpp)
	target_compile_definitions(vc_mobile PUBLIC VC_PORT_OTG=1)
else()
	target_sources(vc_mobile PRIVATE vc_otg_stub.cpp)
endif()
target_compile_options(vc_mobile PRIVATE -fPIC -fno-strict-aliasing -fstack-protector-strong -fno-common -ftrivial-auto-var-init=zero)
if(APPLE)
	# Same libc++ checks Apple's Enhanced Security turns on for Xcode targets.
	target_compile_definitions(vc_mobile PRIVATE _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST)
endif()
# FORTIFY needs -O1+. Host Debug stays -O0; Android arm Debug already forces -O2.
if(CMAKE_BUILD_TYPE MATCHES "Release|RelWithDebInfo|MinSizeRel")
	target_compile_definitions(vc_mobile PRIVATE _FORTIFY_SOURCE=2)
endif()
if(ANDROID AND ANDROID_ABI MATCHES "arm")
	target_compile_definitions(vc_mobile PRIVATE _FORTIFY_SOURCE=2)
endif()

# ARM: ARMv8 AES/SHA (+crypto) and NEON. Debug NDK is otherwise -O0, which
# leaves CPU_QueryAES uninlined and skips auto-vectorized Twofish/Serpent/SHA-512.
# HMAC-SHA-512 stays sequential; the pool parallelizes XTS and auto-detect KDF.
# PAC/BTI stays on Aes_hw_armv8 / sha256_armv8 only — whole-library
# -mbranch-protection aborted host volume tests (C++ PasswordIncorrect).
if(ANDROID AND ANDROID_ABI STREQUAL "arm64-v8a")
	target_compile_options(vc_mobile PRIVATE -ftree-vectorize -march=armv8-a+crypto)
	if(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "Debug")
		target_compile_options(vc_mobile PRIVATE -O2)
	endif()
	set_source_files_properties(
		${VC_SRC}/Crypto/Aescrypt.c
		${VC_SRC}/Crypto/Aeskey.c
		${VC_SRC}/Crypto/Aestab.c
		PROPERTIES COMPILE_FLAGS "-O3 -ftree-vectorize")
elseif(ANDROID AND ANDROID_ABI STREQUAL "armeabi-v7a")
	target_compile_options(vc_mobile PRIVATE -ftree-vectorize -mfpu=neon)
	if(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "Debug")
		target_compile_options(vc_mobile PRIVATE -O2)
	endif()
	# No AES crypto-extension on ARMv7. Table AES + NEON vectorize/unroll.
	set_source_files_properties(
		${VC_SRC}/Crypto/Aescrypt.c
		${VC_SRC}/Crypto/Aeskey.c
		${VC_SRC}/Crypto/Aestab.c
		PROPERTIES COMPILE_FLAGS "-O3 -mfpu=neon -ftree-vectorize -funroll-loops")
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
	if(CMAKE_OSX_ARCHITECTURES MATCHES "arm64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
		target_compile_options(vc_mobile PRIVATE -O2 -ftree-vectorize -march=armv8-a+crypto)
		set_source_files_properties(
			${VC_SRC}/Crypto/Aescrypt.c
			${VC_SRC}/Crypto/Aeskey.c
			${VC_SRC}/Crypto/Aestab.c
			PROPERTIES COMPILE_FLAGS "-O3 -ftree-vectorize")
	endif()
elseif(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
	target_compile_options(vc_mobile PRIVATE -ftree-vectorize -march=armv8-a+crypto)
	set_source_files_properties(
		${VC_SRC}/Crypto/Aescrypt.c
		${VC_SRC}/Crypto/Aeskey.c
		${VC_SRC}/Crypto/Aestab.c
		PROPERTIES COMPILE_FLAGS "-O3 -ftree-vectorize")
endif()

if(NOT APPLE)
	target_link_libraries(vc_mobile PRIVATE dl)
endif()

if(ANDROID)
	add_library(vcport SHARED android_jni.cpp)
	target_link_libraries(vcport PRIVATE vc_mobile log)
	target_compile_options(vcport PRIVATE -fstack-protector-strong -fno-common -ftrivial-auto-var-init=zero)
	target_compile_options(vc_mobile PRIVATE -ffunction-sections -fdata-sections)
	target_compile_options(vcport PRIVATE -ffunction-sections -fdata-sections)
	target_link_options(vcport PRIVATE -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -Wl,--gc-sections)
	# 16 KB page phones: NDK r27 and older still link for 4 KB pages, which
	# makes Android warn on launch or refuse to load the library.
	target_link_options(vcport PRIVATE -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384)
	if(ANDROID_ABI MATCHES "arm")
		target_compile_definitions(vcport PRIVATE _FORTIFY_SOURCE=2)
	endif()
	if(ANDROID_ABI STREQUAL "arm64-v8a")
		target_compile_options(vcport PRIVATE -ftree-vectorize -march=armv8-a+crypto)
		if(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "Debug")
			target_compile_options(vcport PRIVATE -O2)
		endif()
	elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
		target_compile_options(vcport PRIVATE -ftree-vectorize -mfpu=neon)
		if(NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "Debug")
			target_compile_options(vcport PRIVATE -O2)
		endif()
	endif()
	# Arm MTE stack + heap instrumentation, per the NDK "Arm Memory Tagging
	# Extension" guide (ports/docs/mte/android-ndk-arm-mte.md). Debug only:
	# the resulting library runs only on MTE hardware, so it never ships.
	# -march must keep +crypto, or the ARMv8 AES/SHA paths are lost (the
	# last -march on the command line wins).
	option(VC_PORT_MEMTAG_STACK "Debug-only Arm MTE stack tagging build (MTE phones only)" OFF)
	if(VC_PORT_MEMTAG_STACK AND ANDROID_ABI STREQUAL "arm64-v8a")
		set(_vc_memtag_cflags -fsanitize=memtag -fno-omit-frame-pointer -march=armv8-a+crypto+memtag)
		target_compile_options(vc_mobile PRIVATE ${_vc_memtag_cflags})
		target_compile_options(vcport PRIVATE ${_vc_memtag_cflags})
		target_compile_definitions(vc_mobile PRIVATE VC_PORT_MEMTAG_STACK=1)
		# Per-file COMPILE_FLAGS (cpu.c, ARMv8 AES/SHA asm) carry their own
		# -march, which comes after the target options and would drop +memtag.
		get_target_property(_vc_srcs vc_mobile SOURCES)
		foreach(_s ${_vc_srcs})
			get_source_file_property(_f "${_s}" COMPILE_FLAGS)
			if(_f AND _f MATCHES "-march=armv8-a\\+crypto")
				string(REPLACE "-march=armv8-a+crypto" "-march=armv8-a+crypto+memtag" _f "${_f}")
				set_source_files_properties("${_s}" PROPERTIES COMPILE_FLAGS "${_f}")
			endif()
		endforeach()
		target_link_options(vcport PRIVATE -fsanitize=memtag -fsanitize-memtag-mode=sync -march=armv8-a+crypto+memtag)
	elseif(VC_PORT_MEMTAG_STACK)
		message(STATUS "VC_PORT_MEMTAG_STACK: skipped for ${ANDROID_ABI} (arm64-v8a only)")
	endif()
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
	find_package(Threads REQUIRED)
	target_link_libraries(vc_mobile PRIVATE Threads::Threads)
	# Host builds are test builds: enable header fault injection (issue #41).
	# Phone builds (Android, iOS) never reach this branch.
	target_compile_definitions(vc_mobile PUBLIC VC_TEST_FAULTS=1)
	add_executable(vc_volume_test test_volume_main.cpp)
	target_link_libraries(vc_volume_test PRIVATE vc_mobile Threads::Threads)
	add_executable(vc_header_commit_test test_header_commit_main.cpp)
	target_link_libraries(vc_header_commit_test PRIVATE vc_mobile Threads::Threads)
	# Every cipher through every header change, and changes killed part-way
	add_executable(vc_header_matrix_test test_header_matrix_main.cpp)
	target_link_libraries(vc_header_matrix_test PRIVATE vc_mobile Threads::Threads)
	add_executable(vc_fs_faults_test test_fs_faults_main.cpp)
	target_link_libraries(vc_fs_faults_test PRIVATE vc_mobile Threads::Threads)
	if(VC_PORT_OTG)
		add_executable(vc_otg_usb_test test_otg_usb_main.cpp)
		target_link_libraries(vc_otg_usb_test PRIVATE vc_mobile Threads::Threads)
	endif()
	add_executable(vc_lifecycle_test test_lifecycle_main.cpp)
	target_link_libraries(vc_lifecycle_test PRIVATE vc_mobile Threads::Threads)
	add_executable(vc_memtag_test test_memtag_main.cpp)
	target_link_libraries(vc_memtag_test PRIVATE vc_mobile Threads::Threads)
	add_executable(vc_memtag_canary test_memtag_canary.cpp)
	target_link_libraries(vc_memtag_canary PRIVATE vc_mobile Threads::Threads)
	add_executable(vc_close_race_test test_close_race_main.cpp)
	target_link_libraries(vc_close_race_test PRIVATE vc_mobile Threads::Threads)
	add_executable(vc_crypto_safety_test test_crypto_safety_main.cpp mobile_mocks.cpp)
	target_link_libraries(vc_crypto_safety_test PRIVATE vc_mobile Threads::Threads)
	# Strict fail-closed security tests (tamper, bounds, header tools, wrap)
	add_executable(vc_security_test test_security_main.cpp)
	target_link_libraries(vc_security_test PRIVATE vc_mobile Threads::Threads)
	# Hostile filesystem metadata and PIM range (#18 #52 #58 #59)
	add_executable(vc_hostile_meta_test test_hostile_meta_main.cpp)
	target_link_libraries(vc_hostile_meta_test PRIVATE vc_mobile Threads::Threads)
	# Native peer for the independent Python oracle (test_oracle.py)
	add_executable(vc_oracle_peer test_oracle_peer_main.cpp)
	target_link_libraries(vc_oracle_peer PRIVATE vc_mobile Threads::Threads)
	# FAT/exFAT and header integrity regressions (issues #14 #57 #69 #72 #76)
	add_executable(vc_fs_integrity_test test_fs_integrity_main.cpp)
	target_link_libraries(vc_fs_integrity_test PRIVATE vc_mobile Threads::Threads)
	# Containers read where they are, without a copy (vc_inplace.h).
	add_executable(vc_inplace_test test_inplace_main.cpp)
	target_link_libraries(vc_inplace_test PRIVATE vc_mobile Threads::Threads)
	# Dumps decrypted FAT/exFAT images for the OS checkers (run_fs_fsck_check.sh)
	add_executable(vc_fs_dump test_fs_dump_main.cpp)
	target_link_libraries(vc_fs_dump PRIVATE vc_mobile Threads::Threads)
	# Full-format throughput (prints MiB/s; not part of the test suite)
	add_executable(vc_format_bench bench_format_main.cpp)
	target_link_libraries(vc_format_bench PRIVATE vc_mobile Threads::Threads)
	option(VC_ENABLE_ASAN "ASan+UBSan on vc_crypto_safety_test (do not mix with Valgrind)" OFF)
	if(VC_ENABLE_ASAN)
		target_compile_options(vc_crypto_safety_test PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
		target_link_options(vc_crypto_safety_test PRIVATE -fsanitize=address,undefined)
	endif()
	# Sanitizers for the close-race test cover the library too, since the
	# use-after-free it guards against happens inside vc_mobile.
	option(VC_ENABLE_TSAN "TSan on vc_mobile + vc_close_race_test" OFF)
	if(VC_ENABLE_ASAN)
		target_compile_options(vc_mobile PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
		target_compile_options(vc_close_race_test PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
		target_link_options(vc_close_race_test PRIVATE -fsanitize=address,undefined)
	elseif(VC_ENABLE_TSAN)
		target_compile_options(vc_mobile PRIVATE -fsanitize=thread)
		target_compile_options(vc_close_race_test PRIVATE -fsanitize=thread)
		target_link_options(vc_close_race_test PRIVATE -fsanitize=thread)
	endif()
endif()
