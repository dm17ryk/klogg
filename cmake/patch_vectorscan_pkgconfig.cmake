if(NOT DEFINED PATCH_ROOT)
  set(PATCH_ROOT "${CMAKE_SOURCE_DIR}")
endif()

set(patch_file "${PATCH_ROOT}/CMakeLists.txt")
if(NOT EXISTS "${patch_file}")
  message(FATAL_ERROR "vectorscan patch: missing ${patch_file}")
endif()

file(READ "${patch_file}" content)
set(updated "${content}")

string(REPLACE "find_package(PkgConfig REQUIRED)" "find_package(PkgConfig QUIET)" updated "${updated}")

# Native Windows arm64 (MSVC): no GCC-style -march/-mtune or -O flags. Short anchors (the opening
# lines of each block) so the patch survives upstream edits inside the blocks. The replacements
# contain their anchors, so they are applied only once.
string(FIND "${updated}" "WIN32 AND MSVC AND ARCH_AARCH64" _klogg_vs_cmake_patched)
if(_klogg_vs_cmake_patched EQUAL -1)
string(REPLACE [=[if (NOT FAT_RUNTIME)
    if (GNUCC_TUNE)]=]
               [=[if (WIN32 AND MSVC AND ARCH_AARCH64)
    set(ARCH_C_FLAGS "")
    set(ARCH_CXX_FLAGS "")
elseif (NOT FAT_RUNTIME)
    if (GNUCC_TUNE)]=]
               updated "${updated}")

string(REPLACE [=[if(RELEASE_BUILD)
    if (NOT CMAKE_BUILD_TYPE MATCHES MINSIZEREL)]=]
               [=[if(WIN32 AND MSVC AND ARCH_AARCH64)
    set(OPT_C_FLAG "")
    set(OPT_CXX_FLAG "")
elseif(RELEASE_BUILD)
    if (NOT CMAKE_BUILD_TYPE MATCHES MINSIZEREL)]=]
               updated "${updated}")

string(REPLACE [=[include (${CMAKE_MODULE_PATH}/cflags-generic.cmake)]=]
               [=[if(WIN32 AND MSVC AND ARCH_AARCH64)
  set(EXTRA_C_FLAGS "")
  set(EXTRA_CXX_FLAGS "")
else()
  include (${CMAKE_MODULE_PATH}/cflags-generic.cmake)
endif()]=]
               updated
               "${updated}")
endif()

# All three guards must be in place: a moved anchor would otherwise leave the native Windows arm64
# build with GCC flags (#260).
string(REGEX MATCHALL "WIN32 AND MSVC AND ARCH_AARCH64" _klogg_vs_guards "${updated}")
list(LENGTH _klogg_vs_guards _klogg_vs_guard_count)
if(NOT _klogg_vs_guard_count EQUAL 3)
  message(FATAL_ERROR "vectorscan patch: expected 3 Windows arm64 guards in CMakeLists.txt, "
                      "found ${_klogg_vs_guard_count}; an upstream anchor moved")
endif()

if(NOT updated STREQUAL content)
  file(WRITE "${patch_file}" "${updated}")
endif()

set(ue2common_file "${PATCH_ROOT}/src/ue2common.h")
if(EXISTS "${ue2common_file}")
  file(READ "${ue2common_file}" ue2common_content)
  set(ue2common_updated "${ue2common_content}")

  string(REPLACE [=[#define ALIGN_ATTR(x) __attribute__((aligned((x))))

#define ALIGN_DIRECTIVE ALIGN_ATTR(16)
#define ALIGN_AVX_DIRECTIVE ALIGN_ATTR(32)
#define ALIGN_CL_DIRECTIVE ALIGN_ATTR(64)
]=]
                 [=[#if defined(_MSC_VER)
#define ALIGN_ATTR(x) __declspec(align(x))
#else
#define ALIGN_ATTR(x) __attribute__((aligned((x))))
#endif

#define ALIGN_DIRECTIVE ALIGN_ATTR(16)
#define ALIGN_AVX_DIRECTIVE ALIGN_ATTR(32)
#define ALIGN_CL_DIRECTIVE ALIGN_ATTR(64)
]=]
                 ue2common_updated
                 "${ue2common_updated}")

  string(REPLACE [=[typedef unsigned long long ALIGN_ATTR(8) u64a;
typedef signed long long ALIGN_ATTR(8) s64a;
]=]
                 [=[#if defined(_MSC_VER)
typedef __declspec(align(8)) unsigned long long u64a;
typedef __declspec(align(8)) signed long long s64a;
#else
typedef unsigned long long ALIGN_ATTR(8) u64a;
typedef signed long long ALIGN_ATTR(8) s64a;
#endif
]=]
                 ue2common_updated
                 "${ue2common_updated}")

  string(REPLACE [=[#ifndef HS_PUBLIC_API
#define HS_PUBLIC_API     __attribute__((visibility("default")))
#endif

#define ARRAY_LENGTH(a) (sizeof(a)/sizeof((a)[0]))

/** \brief Shorthand for the attribute to shut gcc about unused parameters */
#define UNUSED __attribute__ ((unused))

/* really_inline forces inlining always */
#if defined(HS_OPTIMIZE)
#define really_inline inline __attribute__ ((always_inline, unused))
#else
#define really_inline __attribute__ ((unused))
#endif

/** no, seriously, inline it, even if building in debug mode */
#define really_really_inline inline __attribute__ ((always_inline, unused))
#define never_inline __attribute__ ((noinline))
#define alignof __alignof
#define HAVE_TYPEOF 1
]=]
                 [=[#ifndef HS_PUBLIC_API
#if defined(_MSC_VER)
#define HS_PUBLIC_API
#else
#define HS_PUBLIC_API     __attribute__((visibility("default")))
#endif
#endif

#define ARRAY_LENGTH(a) (sizeof(a)/sizeof((a)[0]))

/** \brief Shorthand for the attribute to shut gcc about unused parameters */
#if defined(_MSC_VER)
#define UNUSED
#else
#define UNUSED __attribute__ ((unused))
#endif

/* really_inline forces inlining always */
#if defined(_MSC_VER)
#if defined(HS_OPTIMIZE)
#define really_inline __forceinline
#else
#define really_inline __inline
#endif
#define really_really_inline __forceinline
#define never_inline __declspec(noinline)
#if !defined(__cplusplus)
#define alignof __alignof
#endif
#if defined(__clang__)
#define HAVE_TYPEOF 1
#endif
#else
#if defined(HS_OPTIMIZE)
#define really_inline inline __attribute__ ((always_inline, unused))
#else
#define really_inline __attribute__ ((unused))
#endif

/** no, seriously, inline it, even if building in debug mode */
#define really_really_inline inline __attribute__ ((always_inline, unused))
#define never_inline __attribute__ ((noinline))
#define alignof __alignof
#define HAVE_TYPEOF 1
#endif
]=]
                 ue2common_updated
                 "${ue2common_updated}")

  if(NOT ue2common_updated STREQUAL ue2common_content)
    file(WRITE "${ue2common_file}" "${ue2common_updated}")
  endif()
endif()

set(unaligned_file "${PATCH_ROOT}/src/util/unaligned.h")
if(EXISTS "${unaligned_file}")
  file(READ "${unaligned_file}" unaligned_content)
  set(unaligned_updated "${unaligned_content}")

  # MSVC has no packed/may_alias attributes: wrap upstream's GCC section (from its
  # "#define PACKED__MAY_ALIAS" to its "#undef PACKED__MAY_ALIAS") and add memcpy-based versions.
  # Only the two delimiter lines are anchors, so edits inside the section do not matter (#260).
  set(_klogg_vs_packed_begin "#define PACKED__MAY_ALIAS __attribute__((packed, may_alias))")
  set(_klogg_vs_packed_end "#undef PACKED__MAY_ALIAS\n")
  string(FIND "${unaligned_updated}" "KLOGG_MSVC_UNALIGNED" _klogg_vs_unaligned_patched)
  string(FIND "${unaligned_updated}" "${_klogg_vs_packed_begin}" _klogg_vs_begin)
  string(FIND "${unaligned_updated}" "${_klogg_vs_packed_end}" _klogg_vs_end)
  if(_klogg_vs_unaligned_patched EQUAL -1)
    if(_klogg_vs_begin EQUAL -1 OR _klogg_vs_end EQUAL -1 OR _klogg_vs_end LESS _klogg_vs_begin)
      message(FATAL_ERROR "vectorscan patch: PACKED__MAY_ALIAS section not found in ${unaligned_file}")
    endif()
    string(LENGTH "${_klogg_vs_packed_end}" _klogg_vs_end_length)
    math(EXPR _klogg_vs_after "${_klogg_vs_end} + ${_klogg_vs_end_length}")
    string(SUBSTRING "${unaligned_updated}" 0 ${_klogg_vs_begin} _klogg_vs_head)
    math(EXPR _klogg_vs_section_length "${_klogg_vs_after} - ${_klogg_vs_begin}")
    string(SUBSTRING "${unaligned_updated}" ${_klogg_vs_begin} ${_klogg_vs_section_length}
           _klogg_vs_section)
    string(SUBSTRING "${unaligned_updated}" ${_klogg_vs_after} -1 _klogg_vs_tail)
    set(_klogg_vs_msvc_unaligned [=[#if defined(_MSC_VER) /* KLOGG_MSVC_UNALIGNED */
#include <string.h>

/// Perform an unaligned 16-bit load
static really_inline
u16 unaligned_load_u16(const void *ptr) {
    u16 value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

/// Perform an unaligned 32-bit load
static really_inline
u32 unaligned_load_u32(const void *ptr) {
    u32 value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

/// Perform an unaligned 64-bit load
static really_inline
u64a unaligned_load_u64a(const void *ptr) {
    u64a value;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

/// Perform an unaligned 16-bit store
static really_inline
void unaligned_store_u16(void *ptr, u16 val) {
    memcpy(ptr, &val, sizeof(val));
}

/// Perform an unaligned 32-bit store
static really_inline
void unaligned_store_u32(void *ptr, u32 val) {
    memcpy(ptr, &val, sizeof(val));
}

/// Perform an unaligned 64-bit store
static really_inline
void unaligned_store_u64a(void *ptr, u64a val) {
    memcpy(ptr, &val, sizeof(val));
}
#else
]=])
    set(unaligned_updated
        "${_klogg_vs_head}${_klogg_vs_msvc_unaligned}${_klogg_vs_section}#endif\n${_klogg_vs_tail}")
  endif()

  if(NOT unaligned_updated STREQUAL unaligned_content)
    file(WRITE "${unaligned_file}" "${unaligned_updated}")
  endif()
endif()

set(alloc_file "${PATCH_ROOT}/src/util/alloc.cpp")
if(EXISTS "${alloc_file}")
  file(READ "${alloc_file}" alloc_content)
  set(alloc_updated "${alloc_content}")

  string(REPLACE [=[# elif defined(HAVE__ALIGNED_MALLOC)
    /* on Windows */
    #include <malloc.h>
    #define posix_memalign(A, B, C) ((*A = (void *)_aligned_malloc(C, B)) == nullptr)
]=]
                 [=[# elif defined(HAVE__ALIGNED_MALLOC) || defined(_MSC_VER)
    /* on Windows */
    #include <malloc.h>
    #define posix_memalign(A, B, C) ((*A = (void *)_aligned_malloc(C, B)) == nullptr)
]=]
                 alloc_updated
                 "${alloc_updated}")

  string(REPLACE [=[#if defined(__MINGW32__) || defined(__MINGW64__)
    __mingw_aligned_free(ptr);
#else
    free(ptr);
#endif
]=]
                 [=[#if defined(__MINGW32__) || defined(__MINGW64__)
    __mingw_aligned_free(ptr);
#elif defined(_MSC_VER)
    _aligned_free(ptr);
#else
    free(ptr);
#endif
]=]
                 alloc_updated
                 "${alloc_updated}")

  if(NOT alloc_updated STREQUAL alloc_content)
    file(WRITE "${alloc_file}" "${alloc_updated}")
  endif()
endif()

# Every MSVC replacement must have landed (#260): string(REPLACE) does nothing when an upstream
# anchor moved, which would only show up later as a broken native Windows arm64 build.
function(_klogg_vs_require file marker what)
  if(EXISTS "${file}")
    file(READ "${file}" _klogg_vs_text)
    string(FIND "${_klogg_vs_text}" "${marker}" _klogg_vs_found)
    if(_klogg_vs_found EQUAL -1)
      message(FATAL_ERROR "vectorscan patch: ${what} was not applied to ${file}; an upstream anchor moved")
    endif()
  endif()
endfunction()
_klogg_vs_require("${ue2common_file}" "__declspec(align(x))" "the MSVC alignment macro")
_klogg_vs_require("${ue2common_file}" "#define really_inline __forceinline" "the MSVC inline macros")
_klogg_vs_require("${unaligned_file}" "KLOGG_MSVC_UNALIGNED" "the MSVC unaligned access")
_klogg_vs_require("${alloc_file}" "_aligned_free(ptr)" "the MSVC aligned free")
