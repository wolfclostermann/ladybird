cmake_minimum_required(VERSION 3.25)

include("Meta/CMake/environment.cmake")

# vcpkg flags depend on what linker we are using
include("Meta/CMake/use_linker.cmake")

if (APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 14.4)
endif()

# Pass additional information to vcpkg if we are using it.
if (CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg.cmake$")
    set(CMAKE_PROJECT_ladybird_INCLUDE_BEFORE "Meta/CMake/vcpkg/generate_vcpkg_toolchain_variables.cmake")
endif()

if (APPLE AND NOT CMAKE_OSX_SYSROOT)
    set(CMAKE_OSX_SYSROOT macosx)
endif()

project(ladybird
    VERSION 0.1.0
    LANGUAGES C CXX
    DESCRIPTION "Ladybird Web Browser"
    HOMEPAGE_URL "https://ladybird.org"
)

if (ANDROID OR IOS)
    set(BUILD_SHARED_LIBS OFF)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Ensure that when single-value arguments are passed to `cmake_parse_arguments()`
# with no or empty string arguments, they are still defined.
if (POLICY CMP0174)
    cmake_policy(SET CMP0174 NEW)
endif()

set(LADYBIRD_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# This fork's identity, kept apart from Ladybird's so that the two can be installed and run side by side.
# - LADYBIRD_DISPLAY_NAME: the name that the UI shows. macOS names the app bundle and its executable after it.
# - LADYBIRD_PACKAGE_NAME: a command-line friendly form of it, which names the executable elsewhere and the packages.
# - LADYBIRD_APP_ID: the reverse-DNS ID that the system knows the app by: the macOS bundle identifier, the Flatpak app
#   ID, and the names of the desktop entry, icon, D-Bus service and AppStream metadata.
# - LADYBIRD_DATA_DIRECTORY_NAME: the directory in the user's config, data and cache directories that holds the profiles
#   and the rest of the browser's state.
# - LADYBIRD_REPOSITORY_URL: the fork's source repository, which the default bookmarks and the AppStream metadata link to.
set(LADYBIRD_DISPLAY_NAME "Unofficial Ladybird with Extensions")
set(LADYBIRD_PACKAGE_NAME "unofficial-ladybird-with-extensions")
set(LADYBIRD_APP_ID "io.github.wolfclostermann.UnofficialLadybirdWithExtensions")
set(LADYBIRD_REPOSITORY_URL "https://github.com/wolfclostermann/unofficial-ladybird-with-extensions")
# The fork has no report server, so crash and website reports are not offered unless the build or the environment sets
# one. Ladybird's server would receive reports about a browser that its developers didn't build.
set(LADYBIRD_REPORTS_ENDPOINT "" CACHE STRING "The server that crash and website reports are sent to, if any")
if (APPLE)
    set(LADYBIRD_EXECUTABLE_NAME "${LADYBIRD_DISPLAY_NAME}")
    set(LADYBIRD_DATA_DIRECTORY_NAME "${LADYBIRD_DISPLAY_NAME}")
else()
    set(LADYBIRD_EXECUTABLE_NAME "${LADYBIRD_PACKAGE_NAME}")
    set(LADYBIRD_DATA_DIRECTORY_NAME "${LADYBIRD_PACKAGE_NAME}")
endif()
list(APPEND CMAKE_MODULE_PATH "${LADYBIRD_SOURCE_DIR}/Meta/CMake")

include(cmake_options)
include(compile_options)
include(check_for_dependencies)
include(ladybird_helper_processes)
include(revision)

if(ENABLE_ALL_THE_DEBUG_MACROS)
    include(all_the_debug_macros)
endif()

include(setup_ccache)

if (ENABLE_FUZZERS_LIBFUZZER OR ENABLE_FUZZERS_OSSFUZZ)
    set(ENABLE_FUZZERS ON)
endif()

if (ENABLE_COMPILETIME_FORMAT_CHECK)
    add_compile_definitions(ENABLE_COMPILETIME_FORMAT_CHECK)
endif()

add_library(JSClangPlugin INTERFACE)
add_library(GenericClangPlugin INTERFACE)

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang$")
    if (ENABLE_FUZZERS_LIBFUZZER)
        add_cxx_compile_options(-fsanitize=fuzzer)
        set(LINKER_FLAGS "${LINKER_FLAGS} -fsanitize=fuzzer")
    endif()

    # Vanilla host builds only for building the clang plugins
    if (ENABLE_CLANG_PLUGINS AND NOT CROSS_COMPILING AND NOT ENABLE_FUZZERS AND NOT ENABLE_COMPILER_EXPLORER_BUILD)
        add_subdirectory(Meta/ClangPlugins)
        depend_on_clang_plugin(JSClangPlugin LibJSGCClangPlugin)
        depend_on_clang_plugin(GenericClangPlugin LambdaCaptureClangPlugin)
        depend_on_clang_plugin(GenericClangPlugin KmallocAllocationClangPlugin)
        depend_on_clang_plugin(GenericClangPlugin MathFunctionsClangPlugin)
    endif()
elseif (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    if (ENABLE_FUZZERS_LIBFUZZER)
        message(FATAL_ERROR
            "Fuzzer Sanitizer (-fsanitize=fuzzer) is only supported for Fuzzer targets with LLVM. "
            "Reconfigure CMake with -DCMAKE_C_COMPILER and -DCMAKE_CXX_COMPILER pointing to a clang-based toolchain "
     "or build binaries without built-in fuzzing support by setting -DENABLE_FUZZERS instead."
        )
    endif()
endif()

# These are here to support Fuzzili builds further down the directory stack
set(ORIGINAL_CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS}")
set(ORIGINAL_CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS}")
set(ORIGINAL_CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS}")

set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${LINKER_FLAGS}")
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} ${LINKER_FLAGS}")
set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} ${LINKER_FLAGS}")

include_directories(${LADYBIRD_SOURCE_DIR})
include_directories(Libraries)
include_directories(Services)
include_directories(${CMAKE_BINARY_DIR})
include_directories(${CMAKE_BINARY_DIR}/Libraries)
include_directories(${CMAKE_BINARY_DIR}/Services)

include(lagom_install)

include(rust_crate)
include(licenses)
include(targets)

# Plugins need to be installed in order to be used by non-lagom builds
add_lagom_library_install_rules(GenericClangPlugin)
add_lagom_library_install_rules(JSClangPlugin)

add_subdirectory(AK)
add_subdirectory(Libraries)

if (ENABLE_FUZZERS)
    add_subdirectory(Meta/Fuzzers)
endif()

# No utilities or tests in these configs
if (NOT (ENABLE_FUZZERS OR ENABLE_COMPILER_EXPLORER_BUILD OR ANDROID OR IOS))
    add_subdirectory(Utilities)

    include(CTest)
    if (BUILD_TESTING)
        add_subdirectory(Tests)
    endif()
endif()

if (ENABLE_GUI_TARGETS)
    add_subdirectory(Services)
    add_subdirectory(UI)

    include(check_skia_confinement)
    set(processes_without_skia ${ladybird_helper_processes} ladybird WebDriver)
    list(REMOVE_ITEM processes_without_skia Compositor)
    ladybird_check_skia_confinement(${processes_without_skia})
endif()

include(packaging)

add_custom_target(lint-shell-scripts
    COMMAND "${ladybird_SOURCE_DIR}/Meta/Linters/lint_shell_scripts.sh"
    USES_TERMINAL
)

add_custom_target(check-style
    COMMAND ${Python3_EXECUTABLE} "${ladybird_SOURCE_DIR}/Meta/Linters/check_style.py"
    USES_TERMINAL
)
