# Prefer ports/overlay/src/<rel> over ${VC_SRC}/<rel>.
# src/ stays official VeraCrypt. Phone hunks live in the overlay.
set(_VC_OVERLAY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../overlay/src")

# Re-run configure when an overlay file is added or removed. The choice
# below is made at configure time, so without this an incremental build
# (Android .cxx) keeps compiling the src/ copy of a newly overlaid file.
file(GLOB_RECURSE _VC_OVERLAY_FILES CONFIGURE_DEPENDS
	"${_VC_OVERLAY_ROOT}/*.c" "${_VC_OVERLAY_ROOT}/*.cpp" "${_VC_OVERLAY_ROOT}/*.h")

# Overlay headers (Common/SecurityToken.h, EMVToken.h) win over src/.
include_directories(BEFORE "${_VC_OVERLAY_ROOT}")

macro(vc_prefer_overlay listname)
	set(_vc_new "")
	foreach(_vc_f ${${listname}})
		file(RELATIVE_PATH _vc_rel "${VC_SRC}" "${_vc_f}")
		if(EXISTS "${_VC_OVERLAY_ROOT}/${_vc_rel}")
			list(APPEND _vc_new "${_VC_OVERLAY_ROOT}/${_vc_rel}")
			# A copied file keeps its upstream "sibling.h" includes, so let it
			# see the folder it came from (core.h next to ref.c, and so on).
			# Quote includes only (-iquote): as a -I dir, src/Common would let
			# <endian.h> pick up VeraCrypt's Endian.h on case-insensitive
			# macOS, which broke the Android NDK build of Common/Pkcs5.c.
			get_filename_component(_vc_dir "${_vc_f}" DIRECTORY)
			set_property(SOURCE "${_VC_OVERLAY_ROOT}/${_vc_rel}" APPEND
				PROPERTY COMPILE_OPTIONS "-iquote${_vc_dir}")
		else()
			list(APPEND _vc_new "${_vc_f}")
		endif()
	endforeach()
	set(${listname} "${_vc_new}")
	unset(_vc_new)
	unset(_vc_f)
	unset(_vc_rel)
	unset(_vc_dir)
endmacro()

vc_prefer_overlay(VC_CRYPTO)
vc_prefer_overlay(VC_VOLUME)
vc_prefer_overlay(VC_PLATFORM)
vc_prefer_overlay(VC_COMMON)
