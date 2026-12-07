# Experimental Linux -> Windows Store x64 toolchain using the official SDK and
# Store CRT sysroot prepared from the Windows SDK and UWP toolchain.
if(NOT DEFINED METROID_UWP_SYSROOT)
    message(FATAL_ERROR "Pass -DMETROID_UWP_SYSROOT=/path/to/sysroot22621")
endif()
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES METROID_UWP_SYSROOT)

set(_sysroot "${METROID_UWP_SYSROOT}")
set(CMAKE_SYSTEM_NAME WindowsStore)
set(CMAKE_SYSTEM_VERSION 10.0)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_C_COMPILER clang-cl-18 CACHE FILEPATH "clang-cl C compiler")
set(CMAKE_CXX_COMPILER clang-cl-18 CACHE FILEPATH "clang-cl C++ compiler")
set(CMAKE_LINKER lld-link CACHE FILEPATH "COFF linker")
set(CMAKE_AR llvm-lib-18 CACHE FILEPATH "COFF librarian")
set(CMAKE_RANLIB llvm-ranlib-18 CACHE FILEPATH "COFF ranlib")
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(_includes
    "${_sysroot}/crt/include"
    "${_sysroot}/sdk/include/ucrt"
    "${_sysroot}/sdk/include/shared"
    "${_sysroot}/sdk/include/um"
    "${_sysroot}/sdk/include/winrt"
    "${_sysroot}/sdk/include/cppwinrt")
set(_include_flags "")
foreach(_include IN LISTS _includes)
    if(NOT IS_DIRECTORY "${_include}")
        message(FATAL_ERROR "Missing UWP SDK include directory: ${_include}")
    endif()
    string(APPEND _include_flags " -imsvc\"${_include}\"")
endforeach()

set(_common_flags
    "--target=x86_64-pc-windows-msvc /MD /DWINAPI_FAMILY=WINAPI_FAMILY_APP /DUNICODE /D_UNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00${_include_flags}")
set(CMAKE_C_FLAGS_INIT "${_common_flags} /std:c11")
set(CMAKE_CXX_FLAGS_INIT "${_common_flags} /std:c++20 /EHsc /Zc:__cplusplus")

set(_libraries
    "${_sysroot}/crt/lib/store-x64"
    "${_sysroot}/sdk/lib/ucrt/x86_64"
    "${_sysroot}/sdk/lib/um/x86_64")
foreach(_library IN LISTS _libraries)
    if(NOT IS_DIRECTORY "${_library}")
        message(FATAL_ERROR "Missing UWP SDK/Store CRT library directory: ${_library}")
    endif()
endforeach()
set(_library_flags "")
foreach(_library IN LISTS _libraries)
    string(APPEND _library_flags " /LIBPATH:\"${_library}\"")
endforeach()
set(CMAKE_EXE_LINKER_FLAGS_INIT
    "/SUBSYSTEM:WINDOWS,10.00 /APPCONTAINER /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /INCREMENTAL:NO /OPT:REF /OPT:ICF /MACHINE:X64${_library_flags}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${CMAKE_EXE_LINKER_FLAGS_INIT}")

set(CMAKE_FIND_ROOT_PATH "${_sysroot}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
