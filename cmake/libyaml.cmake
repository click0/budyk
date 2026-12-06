# SPDX-License-Identifier: BSD-3-Clause
# cmake/libyaml.cmake — libyaml built here from its release source, as the
# static library `budyk_yaml`.
#
# Taken when -DBUNDLED_LIBYAML=ON, or when a static build finds no
# libyaml.a: FreeBSD's package has only the shared library since 0.2.7 (the
# port configures it --disable-static), so every static build there would
# fail. The source is the release tarball, pinned by its SHA-256 (the same
# as FreeBSD's distinfo for the port); the configure step downloads it once
# into the build directory. With no network, point
# -DFETCHCONTENT_SOURCE_DIR_LIBYAML at an unpacked yaml-0.2.7 instead.
#
# libyaml is MIT-licensed (its License file). It is third-party code built
# as it is: none of budyk's warnings (-Wconversion, -Werror) apply to it.

include(FetchContent)
if(POLICY CMP0135)
    # Extracted files take the time of the extraction: a new download
    # rebuilds what was built from the old one.
    cmake_policy(SET CMP0135 NEW)
endif()

set(BUDYK_LIBYAML_VERSION_MAJOR 0)
set(BUDYK_LIBYAML_VERSION_MINOR 2)
set(BUDYK_LIBYAML_VERSION_PATCH 7)
set(BUDYK_LIBYAML_VERSION
    "${BUDYK_LIBYAML_VERSION_MAJOR}.${BUDYK_LIBYAML_VERSION_MINOR}.${BUDYK_LIBYAML_VERSION_PATCH}")

FetchContent_Declare(libyaml
    URL https://github.com/yaml/libyaml/releases/download/${BUDYK_LIBYAML_VERSION}/yaml-${BUDYK_LIBYAML_VERSION}.tar.gz
    URL_HASH SHA256=0c39256b8be0fc689f5c7bfdea1bc9f3fb1fd648468fd3cc6fd375e09ffb6f13
    # Only unpacked: its own CMakeLists.txt (a shared or static `yaml`,
    # tests, install rules) is not added; budyk_yaml below is.
    SOURCE_SUBDIR budyk-unpack-only)
FetchContent_MakeAvailable(libyaml)

set(_budyk_yaml_src "${libyaml_SOURCE_DIR}/src")
if(NOT EXISTS "${_budyk_yaml_src}/api.c" OR NOT EXISTS "${libyaml_SOURCE_DIR}/include/yaml.h")
    message(FATAL_ERROR "libyaml: ${libyaml_SOURCE_DIR} has no src/api.c or include/yaml.h "
                        "(FETCHCONTENT_SOURCE_DIR_LIBYAML must be an unpacked yaml-${BUDYK_LIBYAML_VERSION})")
endif()

add_library(budyk_yaml STATIC
    ${_budyk_yaml_src}/api.c
    ${_budyk_yaml_src}/dumper.c
    ${_budyk_yaml_src}/emitter.c
    ${_budyk_yaml_src}/loader.c
    ${_budyk_yaml_src}/parser.c
    ${_budyk_yaml_src}/reader.c
    ${_budyk_yaml_src}/scanner.c
    ${_budyk_yaml_src}/writer.c
)
target_include_directories(budyk_yaml PUBLIC "${libyaml_SOURCE_DIR}/include")
# What its config.h would say (no HAVE_CONFIG_H: the version comes from
# here). YAML_DECLARE_STATIC only matters on Windows, set for its users too.
target_compile_definitions(budyk_yaml
    PRIVATE
        YAML_VERSION_MAJOR=${BUDYK_LIBYAML_VERSION_MAJOR}
        YAML_VERSION_MINOR=${BUDYK_LIBYAML_VERSION_MINOR}
        YAML_VERSION_PATCH=${BUDYK_LIBYAML_VERSION_PATCH}
        YAML_VERSION_STRING="${BUDYK_LIBYAML_VERSION}"
    PUBLIC
        YAML_DECLARE_STATIC)
target_compile_options(budyk_yaml PRIVATE -w)
set_target_properties(budyk_yaml PROPERTIES
    C_CLANG_TIDY ""
    C_CPPCHECK ""
    POSITION_INDEPENDENT_CODE ON)

message(STATUS "libyaml: ${BUDYK_LIBYAML_VERSION} built from source (${libyaml_SOURCE_DIR})")
