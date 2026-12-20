# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
cmake_minimum_required(VERSION 3.21)
project(vcursor VERSION 0.1.0 LANGUAGES C CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "vcursor targets 64-bit Windows processes and must be built with MSVC x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")   # the DLL runs inside the target: dynamic UCRT like every other module there
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8> $<$<COMPILE_LANGUAGE:C,CXX>:/W3>
                    $<$<COMPILE_LANGUAGE:CXX>:/permissive-> $<$<COMPILE_LANGUAGE:C,CXX>:/Z7>)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _ITERATOR_DEBUG_LEVEL=0
                        _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000C _CRT_SECURE_NO_WARNINGS)
add_link_options(/DEBUG /OPT:REF /OPT:ICF "/PDBALTPATH:%_PDB%")   # the binaries name their .pdb without the build folder

# All three artifacts land next to each other: vcursor.exe finds vcursor.dll beside itself.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# MinHook 1.3.4 (BSD 2-clause, third_party/minhook/LICENSE.txt), vendored: the four sources the x64 build needs.
set(MINHOOK ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook)
add_library(minhook STATIC
  ${MINHOOK}/src/buffer.c ${MINHOOK}/src/hook.c ${MINHOOK}/src/trampoline.c ${MINHOOK}/src/hde/hde64.c)
target_include_directories(minhook PUBLIC ${MINHOOK}/include)

# --- vcursor.dll: injected into the target ----------------------------------
add_library(vcursor_dll SHARED
  src/dll/dllmain.cpp src/dll/hooks.cpp src/dll/input.cpp src/dll/server.cpp src/dll/session.cpp src/dll/guard.cpp src/dll/dpi.cpp src/dll/park.cpp src/dll/clip.cpp)
set_target_properties(vcursor_dll PROPERTIES OUTPUT_NAME vcursor)
target_include_directories(vcursor_dll PRIVATE src/common src/dll)
target_link_libraries(vcursor_dll PRIVATE minhook user32 shcore shell32 ole32)
# Static CRT for the injected DLL only: with the dynamic one, std::mutex pulls _Mtx_lock & co from the host's msvcp140.dll
# (whatever version, or none, the target loaded); the target's own runtime must not matter to us. The controller stays dynamic.
set_target_properties(vcursor_dll minhook PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")

# --- vcursor.exe: controller CLI + overlay daemon ----------------------------
add_executable(vcursor
  src/exe/main.cpp src/exe/inject.cpp src/exe/overlay.cpp src/exe/sprite.cpp src/exe/shot.cpp src/exe/menu.cpp)
target_include_directories(vcursor PRIVATE src/common src/exe)
target_link_libraries(vcursor PRIVATE user32 gdi32 gdiplus shcore d3d11 dxgi windowsapp ole32 oleaut32 oleacc shlwapi shell32 cabinet)

# --- vcursor-testtarget.exe: tiny Win32 app that logs what it receives ------
# MinHook compiled in (dynamic CRT like the rest of the test target; the `minhook` library above is static-CRT for the DLL): --prehook
add_executable(vcursor-testtarget WIN32 src/testtarget/testtarget.cpp
  ${MINHOOK}/src/buffer.c ${MINHOOK}/src/hook.c ${MINHOOK}/src/trampoline.c ${MINHOOK}/src/hde/hde64.c)
target_include_directories(vcursor-testtarget PRIVATE src/common ${MINHOOK}/include)
target_link_libraries(vcursor-testtarget PRIVATE user32 gdi32 comctl32 shcore shell32 ole32 uuid)
