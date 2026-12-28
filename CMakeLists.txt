cmake_minimum_required(VERSION 3.21)
project(QuirewiseTiff VERSION 0.10.1 LANGUAGES C)

# Quirewise TIFF: standalone TIFF/BigTIFF reader and writer.
#
# The container, directory chain, strips, tiles, predictors, colour mapping and
# writer live here. Compression is delegated to the first-party sibling
# packages quirewise-ccitt, quirewise-deflate and quirewise-jpeg; the shared
# QwStatus taxonomy comes from quirewise-types. Every dependency is declared
# explicitly and can be supplied as an installed package (find_package) or as a
# source tree (QUIREWISE_<NAME>_SOURCE_DIR). No libtiff or third-party code is
# used.

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(CTest)
include(CheckLinkerFlag)

# Reproducible binaries: omit the PE build timestamp when the active linker
# accepts the flag. Probing keeps GCC MinGW/MSVC reproducible and lets
# toolchains whose linkers reject the flag (for example Zig CC) build as-is.
set(QUIREWISE_TIFF_NO_TIMESTAMP_LINK_OPTIONS "")
if(MINGW)
    check_linker_flag(C "-Wl,--no-insert-timestamp"
        QUIREWISE_TIFF_LINKER_NO_INSERT_TIMESTAMP)
    if(QUIREWISE_TIFF_LINKER_NO_INSERT_TIMESTAMP)
        set(QUIREWISE_TIFF_NO_TIMESTAMP_LINK_OPTIONS
            "-Wl,--no-insert-timestamp")
    endif()
elseif(MSVC)
    check_linker_flag(C "/Brepro" QUIREWISE_TIFF_LINKER_BREPRO)
    if(QUIREWISE_TIFF_LINKER_BREPRO)
        set(QUIREWISE_TIFF_NO_TIMESTAMP_LINK_OPTIONS "/Brepro")
    endif()
endif()

option(QUIREWISE_TIFF_BUILD_SHARED "Build as a shared library" OFF)
option(QUIREWISE_TIFF_BUILD_TOOL "Build the tifftool command line tool" ON)

if(QUIREWISE_TIFF_BUILD_SHARED)
    set(QW_LIBRARY_TYPE SHARED)
else()
    set(QW_LIBRARY_TYPE STATIC)
endif()

# ------------------------------------------------------------ dependencies ---

if(NOT TARGET Quirewise::Types)
    if(QUIREWISE_TYPES_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_TYPES_SOURCE_DIR}"
                         "${CMAKE_CURRENT_BINARY_DIR}/quirewise-types")
    else()
        find_package(QuirewiseTypes CONFIG REQUIRED)
    endif()
endif()

if(NOT TARGET Quirewise::Ccitt)
    if(QUIREWISE_CCITT_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_CCITT_SOURCE_DIR}"
                         "${CMAKE_CURRENT_BINARY_DIR}/quirewise-ccitt")
    else()
        find_package(QuirewiseCcitt CONFIG REQUIRED)
    endif()
endif()

if(NOT TARGET Quirewise::Deflate)
    if(QUIREWISE_DEFLATE_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_DEFLATE_SOURCE_DIR}"
                         "${CMAKE_CURRENT_BINARY_DIR}/quirewise-deflate")
    else()
        find_package(QuirewiseDeflate CONFIG REQUIRED)
    endif()
endif()

if(NOT TARGET Quirewise::Jpeg)
    if(QUIREWISE_JPEG_SOURCE_DIR)
        add_subdirectory("${QUIREWISE_JPEG_SOURCE_DIR}"
                         "${CMAKE_CURRENT_BINARY_DIR}/quirewise-jpeg")
    else()
        find_package(QuirewiseJpeg CONFIG REQUIRED)
    endif()
endif()

# --------------------------------------------------------------- library ----

add_library(quirewise_tiff ${QW_LIBRARY_TYPE}
    src/tiff_api.c
    src/tiff_parse.c
    src/tiff_decode.c
    src/tiff_encode.c
    src/tiff_stream.c)
add_library(Quirewise::Tiff ALIAS quirewise_tiff)
set_target_properties(quirewise_tiff PROPERTIES
    EXPORT_NAME Tiff
    OUTPUT_NAME quirewise_tiff
    POSITION_INDEPENDENT_CODE ON
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_VISIBILITY_PRESET hidden)
if(QUIREWISE_TIFF_BUILD_SHARED)
    target_compile_definitions(quirewise_tiff
        PRIVATE QW_TIFF_EXPORTS
        PUBLIC QW_TIFF_BUILD_SHARED)
    if(QUIREWISE_TIFF_NO_TIMESTAMP_LINK_OPTIONS)
        target_link_options(quirewise_tiff PRIVATE
            ${QUIREWISE_TIFF_NO_TIMESTAMP_LINK_OPTIONS})
    endif()
endif()
target_link_libraries(quirewise_tiff
    PUBLIC Quirewise::Types
    PRIVATE Quirewise::Ccitt Quirewise::Deflate Quirewise::Jpeg)
target_compile_features(quirewise_tiff PUBLIC c_std_11)
target_include_directories(quirewise_tiff
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(MSVC)
    target_compile_options(quirewise_tiff PRIVATE /W4)
else()
    target_compile_options(quirewise_tiff PRIVATE -Wall -Wextra -Wpedantic
        -Wshadow -Wstrict-prototypes -Wmissing-prototypes)
endif()

# ---------------------------------------------------------------- tools -----

if(QUIREWISE_TIFF_BUILD_TOOL)
    add_executable(tifftool tools/tifftool.c)
    target_compile_features(tifftool PRIVATE c_std_11)
    target_link_libraries(tifftool PRIVATE Quirewise::Tiff)
    if(MSVC)
        target_compile_options(tifftool PRIVATE /W4)
    else()
        target_compile_options(tifftool PRIVATE -Wall -Wextra -Wpedantic
            -Wshadow -Wstrict-prototypes -Wmissing-prototypes)
    endif()
    if(QUIREWISE_TIFF_NO_TIMESTAMP_LINK_OPTIONS)
        target_link_options(tifftool PRIVATE
            ${QUIREWISE_TIFF_NO_TIMESTAMP_LINK_OPTIONS})
    endif()
    install(TARGETS tifftool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# --------------------------------------------------------------- install ----

install(TARGETS quirewise_tiff EXPORT QuirewiseTiffTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES README.md LICENSE
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/quirewise-tiff)
install(DIRECTORY docs/
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/quirewise-tiff/docs)
install(EXPORT QuirewiseTiffTargets
    NAMESPACE Quirewise::
    FILE QuirewiseTiffTargets.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseTiff)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/QuirewiseTiffConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseTiffConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseTiff)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseTiffConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseTiffConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/QuirewiseTiffConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/QuirewiseTiff)

# ---------------------------------------------------------------- tests -----

if(BUILD_TESTING)
    function(qw_tiff_test name source)
        add_executable(${name} ${source} ${ARGN})
        target_compile_features(${name} PRIVATE c_std_11)
        target_link_libraries(${name} PRIVATE Quirewise::Tiff)
        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT "QW_TIFF_DATA_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    endfunction()

    qw_tiff_test(quirewise_tiff_test tests/tiff_test.c)
    qw_tiff_test(quirewise_tiff_stream_test tests/tiff_stream_test.c)
    qw_tiff_test(quirewise_tiff_encode_test tests/tiff_encode_test.c)
    qw_tiff_test(quirewise_tiff_fuzz_smoke tests/tiff_fuzz_smoke.c)

    if(TARGET tifftool)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME quirewise_tiff_tool
                COMMAND "${Python3_EXECUTABLE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/tiff_tool_test.py"
                        "$<TARGET_FILE:tifftool>"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
        else()
            message(STATUS "Python3 not found; quirewise_tiff_tool is skipped")
        endif()
    endif()
endif()
