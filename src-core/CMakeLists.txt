cmake_minimum_required(VERSION 3.12)
include(CheckLibraryExists)
include(CheckIncludeFileCXX)
include(CheckCSourceCompiles)
include(CMakePushCheckState)
include(CheckCCompilerFlag)

# Set the resources path
if(MSVC OR BUILD_MSVC OR MINGW)
    set(RESOURCES_PATH "./")
    set(LIBRARIES_PATH "./")
else()
    set(RESOURCES_PATH "${CMAKE_INSTALL_PREFIX}/share/gobdump/")
    set(LIBRARIES_PATH "${CMAKE_INSTALL_FULL_LIBDIR}/gobdump/")
endif()

# The version translation unit is generated at BUILD time, not at configure time (see
# cmake/version.cmake): a configure-time configure_file() froze the commit into the binary, so
# rebuilding and reinstalling the same build directory after later commits left the banner and
# --help naming an older commit, mislabelling installs handed out for testing. The command re-runs
# only when a git file it depends on changes, and configure_file() leaves the output untouched when
# the string is unchanged, so ordinary builds neither re-run it nor relink for nothing.
set(GOBDUMP_VERSION_CPP ${PROJECT_BINARY_DIR}/satdump_varst.cpp)
add_custom_command(
    OUTPUT ${GOBDUMP_VERSION_CPP}
    COMMAND ${CMAKE_COMMAND}
        -DGOBDUMP_SOURCE_DIR=${PROJECT_SOURCE_DIR}
        -DGOBDUMP_PROJECT_VERSION=${PROJECT_VERSION}
        -DGOBDUMP_VERSION_TYPE=${GOBDUMP_VERSION_TYPE}
        -DGOBDUMP_BUILD_TYPE=${CMAKE_BUILD_TYPE}
        -DGOBDUMP_VERSION_TEMPLATE=${PROJECT_SOURCE_DIR}/src-core/satdump_varst.cxx
        -DGOBDUMP_VERSION_OUTPUT=${GOBDUMP_VERSION_CPP}
        -DRESOURCES_PATH=${RESOURCES_PATH}
        -DLIBRARIES_PATH=${LIBRARIES_PATH}
        -P ${PROJECT_SOURCE_DIR}/cmake/version.cmake
    DEPENDS ${PROJECT_SOURCE_DIR}/src-core/satdump_varst.cxx ${GOBDUMP_VERSION_DEPENDS}
    VERBATIM
)
add_custom_target(gobdump_version ALL DEPENDS ${GOBDUMP_VERSION_CPP})

# NOTE: the generated satdump_varst.cpp is added explicitly below. Do NOT pass its absolute
# path to GLOB_RECURSE: an absolute path makes CMake walk the whole binary tree, so any nested
# CMake build under build/ (scratch/repro dirs) contributes a second copy and the link fails
# with "multiple definition of satdump::SATDUMP_VERSION".
file(GLOB_RECURSE GobDump_core_CPPS *.cpp
    libs/aec/*.c
    libs/predict/*.c
    libs/bzlib/*.c
    libs/miniz/*.c
    libs/libtom/*.c
    libs/jpeg/*.c
    libs/jpeg12/*.c
    libs/dlfcn/dlfcn.c
    common/map/maidenhead.c
    libs/correct/*.c
    libs/openjp2/*.c
    libs/deepspace-turbo/*.c
    libs/bzlib/*.c
    libs/tiny-regex-c/*.c
    libs/supernovas/*.c
    libs/calceph/*.c
    libs/bpe/*.c
    libs/mqttc/*.c
)

list(REMOVE_ITEM SatDump_core_CPPS ${PROJECT_SOURCE_DIR}/src-core/satdump_varst.cpp)
list(REMOVE_ITEM SatDump_core_CPPS ${PROJECT_BINARY_DIR}/src-core/satdump_varst.cpp)

# The configured version TU must be listed explicitly, and only once. It cannot go through
# GLOB_RECURSE (see above) and it cannot be left to the *.cpp glob, which runs in src-core/.
list(APPEND GobDump_core_CPPS ${PROJECT_BINARY_DIR}/satdump_varst.cpp)

################################################################
####### AngelScript START
################################################################
# Exclude AngelScript library files
# file(GLOB_RECURSE SatDump_core_angelscript_CPPS angelscript/lib/*.cpp)
#foreach(ii IN ITEMS ${SatDump_core_angelscript_CPPS})
#    list(REMOVE_ITEM SatDump_core_CPPS ${ii})
#endforeach()

set(ARCHFLAGS "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND NOT IOS)
    if(${CMAKE_SYSTEM_PROCESSOR} MATCHES "arm")
        set(ARCHFLAGS "aarch64")
    endif()
endif()

if(MSVC)
    if(${CMAKE_SYSTEM_PROCESSOR} MATCHES "ARM64")
        enable_language(ASM_MARMASM)
        if(CMAKE_ASM_MARMASM_COMPILER_WORKS)
            set(ANGELSCRIPT_SOURCE ${ANGELSCRIPT_SOURCE} angelscript/lib/as_callfunc_arm64_msvc.asm)
        else()
            message(FATAL ERROR "MSVC arm64 target requires a working assembler")
        endif()
    elseif(CMAKE_CL_64)
        enable_language(ASM_MASM)
        if(CMAKE_ASM_MASM_COMPILER_WORKS)
            set(ANGELSCRIPT_SOURCE ${ANGELSCRIPT_SOURCE} angelscript/lib/as_callfunc_x64_msvc_asm.asm)
        else()
            message(FATAL ERROR "MSVC x86_64 target requires a working assembler")
        endif()
    endif()
endif()

if(${ARCHFLAGS} MATCHES "^arm")
    enable_language(ASM)
    if(CMAKE_ASM_COMPILER_WORKS)
        set(ANGELSCRIPT_SOURCE ${ANGELSCRIPT_SOURCE} angelscript/lib/as_callfunc_arm.cpp angelscript/lib/as_callfunc_arm_gcc.S)
        set_property(SOURCE as_callfunc_arm_gcc.S APPEND PROPERTY COMPILE_FLAGS " -Wa,-mimplicit-it=always")
    else()
        message(FATAL ERROR "ARM target requires a working assembler")
    endif()
endif()

if(${ARCHFLAGS} MATCHES "^aarch64")
    enable_language(ASM)
    if(CMAKE_ASM_COMPILER_WORKS)
        if(NOT APPLE)
            set(ANGELSCRIPT_SOURCE ${ANGELSCRIPT_SOURCE} angelscript/lib/as_callfunc_arm64.cpp angelscript/lib/as_callfunc_arm64_gcc.S)
        else()
            set(ANGELSCRIPT_SOURCE ${ANGELSCRIPT_SOURCE} angelscript/lib/as_callfunc_arm64.cpp angelscript/lib/as_callfunc_arm64_xcode.S)
        endif()
    else()
        message(FATAL ERROR "ARM target requires a working assembler")
    endif()
endif()

if(${ARCHFLAGS} MATCHES "riscv64")
    enable_language(ASM)
    if(CMAKE_ASM_COMPILER_WORKS)
        set(ANGELSCRIPT_SOURCE ${ANGELSCRIPT_SOURCE} angelscript/lib/as_callfunc_riscv64.cpp angelscript/lib/as_callfunc_riscv64_gcc.S)
    else()
        message(FATAL ERROR "RISC-V 64 target requires a working assembler")
    endif()
endif()

if(${ARCHFLAGS} MATCHES "^e2k")
    enable_language(ASM)
    if(CMAKE_ASM_COMPILER_WORKS)
        set(ANGELSCRIPT_SOURCE ${ANGELSCRIPT_SOURCE} angelscript/lib/as_callfunc_e2k.cpp angelscript/lib/as_callfunc_e2k.S)
    else()
        message(FATAL ERROR "E2K target requires a working assembler")
    endif()
endif()

set(GobDump_core_CPPS ${GobDump_core_CPPS} ${ANGELSCRIPT_SOURCE})
unset(ANGELSCRIPT_SOURCE)
################################################################
####### AngelScript STOP
################################################################

find_package(PkgConfig)

# Third-party trees: not ours to fix, and they drown out our own warnings
file(GLOB_RECURSE GobDump_core_VENDORED
    libs/*.c libs/*.cpp
    angelscript/lib/*.cpp
    angelscript/scriptarray/*.cpp
    angelscript/scriptbuilder/*.cpp
    angelscript/scriptdictionary/*.cpp
    angelscript/scriptstdstring/*.cpp
    imgui/*.cpp
    handlers/dataset/TextEditor.cpp
)
gobdump_mark_vendored_sources(${GobDump_core_VENDORED})

if(UNIX OR MINGW)
    file(GLOB_RECURSE GobDump_core_AS_BINDINGS angelscript/scriptsatdump/*.cpp)
    foreach(_f IN LISTS GobDump_core_AS_BINDINGS)
        set_property(SOURCE "${_f}" APPEND_STRING PROPERTY COMPILE_FLAGS " -Wno-cast-function-type")
    endforeach()
endif()

add_library(gobdump_core SHARED ${GobDump_core_CPPS})

# Probe, don't hardcode: "-mavx2" is invalid off x86, and MSVC wants "/arch:AVX2".
# fir.cpp dispatches to its AVX2 kernel at run time (target attribute), so only the M&M kernel
# needs the build-time gate - it is inlined once per symbol.
include(FindAVX)
if(CXX_AVX2_FOUND)
    set_source_files_properties(common/dsp/clock_recovery/clock_recovery_mm.cpp
        PROPERTIES COMPILE_FLAGS "${CXX_AVX2_FLAGS} -funroll-loops -ffast-math"
                   COMPILE_DEFINITIONS "DSP_HAVE_AVX2_ISA=1")
    if(MSVC AND NOT(CMAKE_CXX_COMPILER_ID MATCHES "Clang"))
        set_source_files_properties(common/dsp/filter/fir.cpp
            PROPERTIES COMPILE_FLAGS "${CXX_AVX2_FLAGS}"
                       COMPILE_DEFINITIONS "DSP_HAVE_AVX2_ISA=1")
    endif()
endif()

# NEON twin of the two kernels above. FindNEON fails cleanly on x86, so this is inert there.
# Deliberately no -ffast-math on the M&M TU: FMA contraction is already a rounding change and
# that loop is a feedback loop.
include(FindNEON)
if(NEON_FOUND)
    set_source_files_properties(common/dsp/filter/fir.cpp
        PROPERTIES COMPILE_FLAGS "${NEON_C_FLAGS}"
                   COMPILE_DEFINITIONS "DSP_HAVE_NEON_ISA=1")
    set_source_files_properties(common/dsp/clock_recovery/clock_recovery_mm.cpp
        PROPERTIES COMPILE_FLAGS "${NEON_C_FLAGS}"
                   COMPILE_DEFINITIONS "DSP_HAVE_NEON_ISA=1")
endif()
target_include_directories(gobdump_core PUBLIC .)
#target_precompile_headers(gobdump_core PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/nlohmann/json.hpp>")

if(MINGW)

    target_compile_definitions(gobdump_core PRIVATE OPJ_STATIC=1)
endif()

# We have to... For MSVC
if(BUILD_OPENCL)
    target_compile_definitions(gobdump_core PUBLIC USE_OPENCL=1)
endif()

# Threads
find_package(Threads REQUIRED)
target_link_libraries(gobdump_core PUBLIC Threads::Threads)

# OS credential store used by core/credentials.cpp
if(WIN32)
    target_link_libraries(gobdump_core PUBLIC advapi32)
elseif(APPLE)
    find_library(CREDS_SECURITY Security)
    find_library(CREDS_COREFOUNDATION CoreFoundation)
    # Security does not re-export CF* symbols in recent SDKs; SecItem* needs them
    if(CREDS_SECURITY AND CREDS_COREFOUNDATION)
        target_link_libraries(gobdump_core PUBLIC ${CREDS_SECURITY} ${CREDS_COREFOUNDATION})
        target_compile_definitions(gobdump_core PUBLIC CREDS_HAVE_SECURITY=1)
    endif()
elseif(UNIX AND NOT ANDROID)
    # Required: with no backend secrets are written to settings.json in plaintext.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBSECRET REQUIRED libsecret-1)
    target_link_libraries(gobdump_core PUBLIC ${LIBSECRET_LIBRARIES})
    target_include_directories(gobdump_core PUBLIC ${LIBSECRET_INCLUDE_DIRS})
    target_compile_definitions(gobdump_core PUBLIC CREDS_HAVE_LIBSECRET=1)
    message(STATUS "Building with libsecret credential storage")
endif()

# Armadillo
find_package(Armadillo)

if(ARMADILLO_FOUND)
    target_compile_definitions(gobdump_core PUBLIC HAVE_ARMADILLO="1")
    target_link_libraries(gobdump_core PUBLIC ${ARMADILLO_LIBRARIES})
    target_include_directories(gobdump_core PUBLIC ${ARMADILLO_INCLUDE_DIRS})
    message("-- Building with Armadillo!")
endif()

# OpenCL if we found it
if(BUILD_OPENCL AND NOT ANDROID)
    target_link_libraries(gobdump_core PUBLIC ${OpenCL_LIBRARIES})
endif()

# OpenMP Linking for macOS
if(APPLE AND BUILD_OPENMP)
    target_link_libraries(gobdump_core PUBLIC omp)
endif()

# CrashDump
find_path(CPPTRACE_INCLUDE_DIR cpptrace/cpptrace.hpp)
find_library(CPPTRACE_LIBRARY cpptrace)
find_path(BACKTRACE_INCLUDE_DIR backtrace.h)
find_library(BACKTRACE_LIBRARY backtrace)
if(ENABLE_CRASHDUMP AND CPPTRACE_LIBRARY AND CPPTRACE_INCLUDE_DIR)
    message("-- Building CrashDump with libcpptrace!")
    target_link_libraries(gobdump_core PUBLIC ${CPPTRACE_LIBRARY})
    target_include_directories(gobdump_core PUBLIC ${CPPTRACE_INCLUDE_DIR})
    target_compile_definitions(gobdump_core PUBLIC SATDUMP_CRASHDUMP=1 SATDUMP_CRASHDUMP_CPPTRACE=1)
elseif(ENABLE_CRASHDUMP AND WIN32 AND NOT MINGW)
    message("-- Building CrashDump with Windows dbghelp!")
    target_link_libraries(gobdump_core PUBLIC dbghelp)
    target_compile_definitions(gobdump_core PUBLIC SATDUMP_CRASHDUMP=1 SATDUMP_CRASHDUMP_WINDOWS=1)
elseif(ENABLE_CRASHDUMP AND BACKTRACE_LIBRARY AND BACKTRACE_INCLUDE_DIR)
    message("-- Building CrashDump with libbacktrace!")
    target_link_libraries(gobdump_core PUBLIC ${BACKTRACE_LIBRARY})
    target_include_directories(gobdump_core PUBLIC ${BACKTRACE_INCLUDE_DIR})
    target_compile_definitions(gobdump_core PUBLIC SATDUMP_CRASHDUMP=1)
elseif(ENABLE_CRASHDUMP AND WIN32)
    message("-- Building CrashDump with Windows dbghelp!")
    target_link_libraries(gobdump_core PUBLIC dbghelp)
    target_compile_definitions(gobdump_core PUBLIC SATDUMP_CRASHDUMP=1 SATDUMP_CRASHDUMP_WINDOWS=1)
endif()

if(BUILD_ZIQ2)
    target_compile_definitions(gobdump_core PUBLIC BUILD_ZIQ2="1")
endif()

if(MSVC)
    # Jemalloc: TODO
    target_link_libraries(gobdump_core PUBLIC shlwapi)
    target_link_libraries(gobdump_core PUBLIC volk.dll)
    target_link_libraries(gobdump_core PUBLIC libpng16.dll)
    target_link_libraries(gobdump_core PUBLIC fftw3f.dll)
    target_link_libraries(gobdump_core PUBLIC nng.dll)
    target_link_libraries(gobdump_core PUBLIC tiff.dll)
    target_link_libraries(gobdump_core PUBLIC libcurl_imp.dll)
    target_link_libraries(gobdump_core PUBLIC sqlite3.dll)

    if(BUILD_ZIQ)
        target_link_libraries(gobdump_core PUBLIC zstd.dll)
        target_compile_definitions(gobdump_core PUBLIC BUILD_ZIQ="1")
    endif()

    target_include_directories(gobdump_core PUBLIC libs/lua)
    target_link_libraries(gobdump_core PUBLIC ws2_32 pthreadVC3)
elseif(ANDROID)
    # Jemalloc
    # TODO

    # VOLK
    target_link_libraries(gobdump_core PUBLIC volk cpufeatures m log dl)
    target_include_directories(gobdump_core PUBLIC ../volk_includes)

    # LibPNG
    target_link_libraries(gobdump_core PUBLIC png zlib)

    # FFTW3
    target_link_libraries(gobdump_core PUBLIC fftw)

    # NNG
    target_link_libraries(gobdump_core PUBLIC nng)

    # cURL
    target_link_libraries(gobdump_core PUBLIC curl wolfssl)

    # SQLite3
    target_link_libraries(gobdump_core PUBLIC sqlite3)

    # Libzstd
    target_link_libraries(gobdump_core PUBLIC zstd)
    target_compile_definitions(gobdump_core PUBLIC BUILD_ZIQ="1")

    # Tiff
    target_link_libraries(gobdump_core PUBLIC tiff)

    target_include_directories(gobdump_core PUBLIC libs/lua)
else()
    if(NOT APPLE AND NOT MINGW)
        target_link_libraries(gobdump_core PUBLIC stdc++fs)

        # Jemalloc
        find_package(Jemalloc REQUIRED)
        target_include_directories(gobdump_core PUBLIC ${JEMALLOC_INCLUDE_DIR})
        target_link_libraries(gobdump_core PUBLIC ${JEMALLOC_LIBRARY})
    endif()

    if(MINGW)
        target_link_libraries(gobdump_core PUBLIC ws2_32 shlwapi)
    endif()

    # VOLK
    pkg_check_modules(VOLK REQUIRED volk)
    check_cxx_source_compiles("#include <volk/volk_alloc.hh>\n int main() { return 0; }" VOLK_HAS_ALLOC)

    if(NOT VOLK_HAS_ALLOC)
        message(STATUS "VOLK does not have volk_alloc.hh, including volk_includes")
        target_include_directories(gobdump_core PUBLIC ../volk_includes) # If we're running VOLK 1.0, include our own volk_alloc
    endif()

    target_include_directories(gobdump_core PUBLIC ${volk_INCLUDE_DIRS})
    target_link_libraries(gobdump_core PUBLIC volk)
    set(CMAKE_REQUIRED_LIBRARIES ${CMAKE_REQUIRED_LIBRARIES} volk) # We need to test stuff in volk later
    set(CMAKE_REQUIRED_INCLUDES ${CMAKE_REQUIRED_INCLUDES} ${volk_INCLUDE_DIRS}) # We need to test stuff in volk later

    # LibPNG
    if(WIN32 AND NOT MINGW)
        find_package(PNG CONFIG REQUIRED)
    else()
        find_package(PNG REQUIRED)
    endif()

    target_link_libraries(gobdump_core PUBLIC PNG::PNG)

    # FFTW3
    pkg_check_modules(FFTW3 REQUIRED fftw3f)
    target_link_libraries(gobdump_core PUBLIC ${FFTW3_LIBRARIES})

    if(APPLE)
        find_library(NNG_LIBRARY nng PATHS ${CMAKE_SOURCE_DIR}/deps/lib NO_DEFAULT_PATH)
    endif()
    if(NOT NNG_LIBRARY)
        find_library(NNG_LIBRARY nng REQUIRED)
    endif()
    target_link_libraries(gobdump_core PUBLIC ${NNG_LIBRARY})

    if(BUILD_ZIQ)
        # zstd
        find_library(ZSTD_LIBRARY zstd REQUIRED)
        target_link_libraries(gobdump_core PUBLIC ${ZSTD_LIBRARY})
        target_compile_definitions(gobdump_core PUBLIC BUILD_ZIQ="1")
    endif()

    # Lua
    target_include_directories(gobdump_core PUBLIC libs/lua)

    # Curl
    find_package(CURL REQUIRED)

    if(CURL_FOUND)
        target_link_libraries(gobdump_core PUBLIC ${CURL_LIBRARIES})
        target_include_directories(gobdump_core PUBLIC ${CURL_INCLUDE_DIRS})
        message("-- Building with curl!")
    endif()

    # SQLite3
    find_package(SQLite3 REQUIRED)

    if(SQLite3_FOUND)
        target_link_libraries(gobdump_core PUBLIC ${SQLite3_LIBRARIES})
        target_include_directories(gobdump_core PUBLIC ${SQLite3_INCLUDE_DIRS})
        message("-- Building with SQLite3!")
    endif()

    # Dynamic linking. Windows uses the bundled libs/dlfcn shim instead of libdl.
    if(NOT MINGW)
        target_link_libraries(gobdump_core PUBLIC dl)
    endif()

    # Tiff
    find_library(TIFF_LIBRARY tiff REQUIRED)
    target_link_libraries(gobdump_core PUBLIC ${TIFF_LIBRARY})

    include(CheckCXXSourceCompiles)

    # Check system has volk_32fc_x2_add_32fc
    check_cxx_source_compiles("#include <volk/volk.h>\n int main() { volk_32fc_x2_add_32fc(nullptr,nullptr,nullptr,0); return 0; }" VOLK_HAS_volk_32fc_x2_add_32fc)

    if(NOT VOLK_HAS_volk_32fc_x2_add_32fc)
        target_compile_definitions(gobdump_core PUBLIC VOLK_NO_volk_32fc_x2_add_32fc="1")
    endif()
endif()

if(APPLE)
    target_link_libraries(gobdump_core PUBLIC "-framework CoreGraphics")
endif()

# Install
if(MSVC OR BUILD_MSVC)
    install(TARGETS gobdump_core DESTINATION ${CMAKE_INSTALL_BINDIR} RUNTIME_DEPENDENCY_SET gobdump_deps)
elseif(MINGW)
    install(TARGETS gobdump_core RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
else()
    install(TARGETS gobdump_core DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()

install(DIRECTORY . DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/gobdump FILES_MATCHING PATTERN "*.h")
install(DIRECTORY . DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/gobdump FILES_MATCHING PATTERN "*.hpp")

# Scratch perf tools (build/perf): built by the real build system so they can never drift from
# gobdump_core's class layout. Off by default; -DBUILD_PERF_SCRATCH=1 to enable.
option(BUILD_PERF_SCRATCH "Build scratch perf tools from build/perf" OFF)
if(BUILD_PERF_SCRATCH)
    add_subdirectory(${CMAKE_SOURCE_DIR}/build/perf ${CMAKE_BINARY_DIR}/scratch-perf)
endif()
