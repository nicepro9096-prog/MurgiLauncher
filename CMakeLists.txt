cmake_minimum_required(VERSION 3.20)
project(CreatorSS VERSION 1.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Don't force -O2/-march=native globally: optimization is chosen by
# CMAKE_BUILD_TYPE=Release, and -march=native pins the binary to a specific CPU
# and breaks portability of the built launcher.
# ========== FIND PACKAGES ==========
find_package(PkgConfig REQUIRED)

# [CreatorSS] DEPENDENCY RESOLUTION — two modes:
#   * dynamic (default): CONFIG packages + pkg-config for libcurl; link the
#     shared libraries (CI zips the DLLs next to the exe);
#   * static exe (CREATORSS_STATIC_EXE): NO CONFIG packages may be used — they
#     only reference the shared DLLs. pkg-config --static resolves the full
#     static link closure and the `-static` flag (see the standalone block
#     below) forces ld to pick the .a archives instead of .dll.a.
if(CREATORSS_STATIC_EXE AND WIN32)
    set(OPENSSL_USE_STATIC_LIBS ON CACHE BOOL "" FORCE)
    # -lglfw3 → libglfw3.a (the imported `glfw` target would point at
    # libglfw3.dll.a, which is useless for a static link).
    set(CREATORSS_GLFW_LIB glfw3)
    execute_process(
        COMMAND ${PKG_CONFIG_EXECUTABLE} --static --libs libcurl
        OUTPUT_VARIABLE _creatorss_curl_libs
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _creatorss_curl_rc)
    if(NOT _creatorss_curl_rc EQUAL 0 OR _creatorss_curl_libs STREQUAL "")
        message(FATAL_ERROR "pkg-config --static --libs libcurl failed (rc=${_creatorss_curl_rc})")
    endif()
    string(REPLACE " " ";" _creatorss_curl_list "${_creatorss_curl_libs}")
    set(CREATORSS_CURL_LIB "")
    foreach(_creatorss_l IN LISTS _creatorss_curl_list)
        if(_creatorss_l MATCHES "^-")
            list(APPEND CREATORSS_CURL_LIB "${_creatorss_l}")
        endif()
    endforeach()
    if(CREATORSS_CURL_LIB STREQUAL "")
        message(FATAL_ERROR "no link flags from pkg-config libcurl: '${_creatorss_curl_libs}'")
    endif()
    message(STATUS "Static curl link flags: ${CREATORSS_CURL_LIB}")
elseif(CREATORSS_STATIC_EXE)
    # Non-Windows static-ish build (dev convenience): same names the original
    # build used; -static resolves them to archives where available.
    set(CREATORSS_GLFW_LIB glfw)
    find_package(CURL REQUIRED)
    set(CREATORSS_CURL_LIB CURL::libcurl)
else()
    find_package(glfw3 REQUIRED)
    set(CREATORSS_GLFW_LIB glfw)
    # pkg-config gives the plain -l/-L flags for the shared libcurl; fall back
    # to CMake's CURL::libcurl when pkg-config can't answer.
    execute_process(
        COMMAND ${PKG_CONFIG_EXECUTABLE} --libs libcurl
        OUTPUT_VARIABLE _creatorss_curl_libs
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _creatorss_curl_rc)
    set(CREATORSS_CURL_LIB "")
    if(_creatorss_curl_rc EQUAL 0 AND NOT _creatorss_curl_libs STREQUAL "")
        string(REPLACE " " ";" _creatorss_curl_list "${_creatorss_curl_libs}")
        foreach(_creatorss_l IN LISTS _creatorss_curl_list)
            if(_creatorss_l MATCHES "^-")
                list(APPEND CREATORSS_CURL_LIB "${_creatorss_l}")
            endif()
        endforeach()
    endif()
    if(CREATORSS_CURL_LIB STREQUAL "")
        find_package(CURL REQUIRED)
        set(CREATORSS_CURL_LIB CURL::libcurl)
    endif()
endif()

find_package(OpenGL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json 3.2.0 QUIET)
pkg_check_modules(IMGUI imgui)

# ========== FETCH CONTENT (MINIZ) ==========
include(FetchContent)
FetchContent_Declare(
    miniz
    GIT_REPOSITORY https://github.com/richgel999/miniz.git
    GIT_TAG master
)
set(MINIZ_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(MINIZ_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(miniz)

# ========== NLOHMANN JSON SETUP ==========
if(NOT nlohmann_json_FOUND)
    message(STATUS "nlohmann_json not found via CMake, expecting system headers (apt: libnlohmann-json3-dev)")
endif()

# ========== IMGUI SETUP ==========
if(NOT IMGUI_FOUND)
    message(STATUS "ImGui not found via pkg-config, using vendored headers")
    set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/extern/imgui")
    set(IMGUI_INCLUDE_DIRS "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
else()
    set(IMGUI_DIR "${IMGUI_INCLUDEDIR}")
    set(IMGUI_INCLUDE_DIRS ${IMGUI_INCLUDE_DIRS} "${IMGUI_DIR}/backends")
endif()
include_directories(${IMGUI_INCLUDE_DIRS})

# ========== SOURCE FILES ==========
set(SOURCES
    src/main.cpp
    src/launcher.cpp
    src/microsoft_auth.cpp
    src/version_scanner.cpp
    src/version_manager.cpp
    src/java_launcher.cpp
    src/MinecraftInstaller.cpp
    src/Downloader.cpp
    src/ModLoaders.cpp
    src/JavaManager.cpp
    src/ProcessRunner.cpp
    src/logger.cpp
    src/curl_tls.cpp
    src/single_instance.cpp
    src/instance.cpp
    src/instance_manager.cpp
    src/wallpaper.cpp
    src/updater.cpp
)

# ImGui sources (if vendored)
if(NOT IMGUI_FOUND)
    list(APPEND SOURCES
        ${IMGUI_DIR}/imgui.cpp
        ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
        ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
    )
endif()

# ========== BUILD EXECUTABLE ==========
# WIN32 = GUI subsystem: double-clicking CreatorSS.exe opens ONLY the
# launcher window — never a black Command Prompt. The entry point is
# WinMain (src/main.cpp), which forwards to the regular main().
add_executable(CreatorSS WIN32 ${SOURCES})

# .exe icon (Windows): embed the emerald/voxel creatorss.ico via resource
# file. windres processes .rc automatically when file is added to sources.
if(WIN32)
    target_sources(CreatorSS PRIVATE app.rc)
    if(MINGW)
        # Explicit windows subsystem for MinGW/MSYS2 toolchains (belt and
        # braces with the WIN32 keyword above): no console is allocated.
        target_link_options(CreatorSS PRIVATE -mwindows)
    endif()
endif()

# ========== [CreatorSS] STANDALONE STATIC LINK ==========
if(CREATORSS_STATIC_EXE AND WIN32)
    # curl.h must not decorate symbols as dllimport when linking libcurl.a.
    target_compile_definitions(CreatorSS PRIVATE CURL_STATICLIB)
    # -static makes every -l resolve to .a archives (libglfw3.a, libcurl.a, ...).
    target_link_options(CreatorSS PRIVATE -static)
    # GLFW's own Windows system dependencies — once glfw3.dll is out of the
    # picture they are no longer pulled in transitively.
    target_link_libraries(CreatorSS PRIVATE ole32 winmm cfgmgr32 hid)
endif()

# ========== [CreatorSS] EMBEDDED TLS CA ==========
# When cacert.pem sits next to CMakeLists.txt it is embedded into the binary
# (src/cacert_embedded.h.in). curl_tls.cpp materializes it into the data
# directory at runtime when no cacert.pem is found next to the exe — this is
# what lets the standalone single-file build verify HTTPS on its own.
if(EXISTS "${CMAKE_SOURCE_DIR}/cacert.pem")
    file(READ "${CMAKE_SOURCE_DIR}/cacert.pem" CREATORSS_CA_PEM)
    configure_file(
        "${CMAKE_SOURCE_DIR}/src/cacert_embedded.h.in"
        "${CMAKE_BINARY_DIR}/generated/cacert_embedded.h" @ONLY)
    target_include_directories(CreatorSS PRIVATE "${CMAKE_BINARY_DIR}/generated")
    target_compile_definitions(CreatorSS PRIVATE CREATORSS_HAVE_EMBEDDED_CACERT=1)
else()
    message(STATUS "cacert.pem not found next to sources — TLS CA not embedded")
endif()

# ========== LINK LIBRARIES ==========
if(WIN32)
    target_link_libraries(CreatorSS PRIVATE
        ${CREATORSS_GLFW_LIB}
        OpenGL::GL
        ${CREATORSS_CURL_LIB}
        Threads::Threads
        miniz
        # winmm: procedural UI sounds (PlaySoundA) — the only new lib, and
        # it is a Windows system DLL, so it adds no packaging requirements.
        shell32 user32 gdi32 advapi32 winmm
        # Live .mp4 wallpaper: Media Foundation + open-file dialog
        mfplat mfreadwrite mfuuid comdlg32 ole32
    )

    # Statically link ONLY the GCC/MinGW runtime (libstdc++-6.dll, libgcc_s_seh-1.dll,
    # libwinpthread-1.dll end up inside the exe). glfw3.dll and libcurl-4.dll
    # remain DYNAMIC: CI (build.yml) copies them and transitive mingw-DLLs
    # next to the exe in CreatorSS-Windows-x64.zip, otherwise the program won't start.
    target_link_options(CreatorSS PRIVATE
        -static-libgcc
        -static-libstdc++
    )
else()
    target_link_libraries(CreatorSS PRIVATE
        ${CREATORSS_GLFW_LIB}
        OpenGL::GL
        ${CREATORSS_CURL_LIB}
        Threads::Threads
        miniz
    )
endif()

target_link_libraries(CreatorSS PRIVATE OpenSSL::Crypto)

# ========== TLS CAs ON WINDOWS ==========
# CI packaging script (build.yml) finds ca-certificates in MSYS2 and copies
# cacert.pem next to the exe. Here we duplicate that at CMake level: if
# cacert.pem is present next to the sources — put it next to the binary
# at build time (including local builds outside CI).
if(WIN32)
    if(EXISTS "${CMAKE_SOURCE_DIR}/cacert.pem")
        add_custom_command(TARGET CreatorSS POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_SOURCE_DIR}/cacert.pem"
                "$<TARGET_FILE_DIR:CreatorSS>/cacert.pem"
            COMMENT "Copying cacert.pem next to CreatorSS.exe"
        )
    else()
        message(WARNING
            "cacert.pem not found next to CMakeLists.txt. "
            "On Windows, libcurl (MinGW/OpenSSL) cannot find system CAs: "
            "either place cacert.pem next to the .exe, or use a libcurl build "
            "with Schannel (CURLSSLOPT_NATIVE_CA). CI does this automatically."
        )
    endif()
endif()

# ========== INSTALL & RELEASE SIZE OPTIMIZATION ==========
install(TARGETS CreatorSS RUNTIME DESTINATION bin)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    if(WIN32)
        # >>> CHANGED: Windows/GCC path.
        #
        # Bug: GCC 16 on MinGW with C++20 + -Os auto-enables -fdeclone-ctor-dtor,
        # which drops the out-of-line definition of the std::string move
        # constructor. Result: link fails with
        #   undefined reference to
        #   std::__cxx11::basic_string<...>::basic_string(basic_string&&)
        # Fix: explicitly disable that sub-optimization. -Os itself stays ON,
        # so the binary remains size-optimized.
        #
        # Also added -ffunction-sections/-fdata-sections + --gc-sections
        # (safe on MinGW, further trims dead code) and LTO, which MinGW
        # supports for size reduction.
        target_compile_options(CreatorSS PRIVATE
            $<$<CONFIG:Release>:-Os>
            $<$<CONFIG:Release>:-ffunction-sections>
            $<$<CONFIG:Release>:-fdata-sections>
            $<$<CONFIG:Release>:-flto=auto>
        )
        target_link_options(CreatorSS PRIVATE
            $<$<CONFIG:Release>:-s>
            $<$<CONFIG:Release>:-flto=auto>
            $<$<CONFIG:Release>:-Wl,--gc-sections>
        )

        # >>> FIX: permanent workaround for GCC 16 MinGW bug (Bug 125359).
        # Applies to ALL configs so nobody can accidentally reintroduce the
        # broken std::string move-ctor by flipping CMAKE_BUILD_TYPE.
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 16)
            target_compile_options(CreatorSS PRIVATE -fno-declone-ctor-dtor)
        endif()
    else()
        target_compile_options(CreatorSS PRIVATE
            $<$<CONFIG:Release>:-Os -flto=auto -ffunction-sections -fdata-sections>
        )
        target_link_options(CreatorSS PRIVATE
            $<$<CONFIG:Release>:-s -flto=auto -Wl,--gc-sections>
        )
    endif()
endif()