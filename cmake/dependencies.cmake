# Third-party libraries, grouped by the parts of the chartplotter that use them:
#
#   deps::chart-data   GDAL, GEOS, PROJ, libcurl, libarchive, libxml2, cairo, libpng
#   deps::sdl          SDL2
#   deps::catalogue    librsvg, Lua 5.4 and FriBidi (and FreeType on Windows)
#   deps::screen-text  Pango with cairo
#   deps::pdf          cairo PDF surfaces
#   deps::zstd         Zstandard
#
# Linux uses pkg-config metadata throughout. The native Windows build uses
# MSVC with conda-forge libraries (tools/windows-environment.yml): their CMake
# packages where they exist, and pkg-config for the GNOME libraries.

function(bbn_dependency_group name)
    add_library(deps::${name} INTERFACE IMPORTED)
    set_property(TARGET deps::${name} PROPERTY INTERFACE_LINK_LIBRARIES ${ARGN})
endfunction()

# Without it, S-101 charts need a system GDAL of 3.14 or later.
set(BBN_GDAL_ROOT "" CACHE PATH "GDAL built by tools/build_gdal.sh, to link and to ship in the package")

if(MSVC)
    if(BBN_GDAL_ROOT)
        find_package(GDAL 3.14 CONFIG REQUIRED PATHS "${BBN_GDAL_ROOT}" NO_DEFAULT_PATH)
    else()
        find_package(GDAL 3.10 CONFIG REQUIRED)
    endif()
    find_package(GEOS 3.10 CONFIG REQUIRED)
    find_package(PROJ CONFIG REQUIRED)
    find_package(CURL 7.68 REQUIRED)
    find_package(LibArchive REQUIRED)
    find_package(LibXml2 REQUIRED)
    find_package(PNG REQUIRED)
    find_package(SDL2 2.0.18 CONFIG REQUIRED)
    find_package(Lua 5.4 REQUIRED)
    if(NOT LUA_VERSION_MAJOR EQUAL 5 OR NOT LUA_VERSION_MINOR EQUAL 4)
        message(FATAL_ERROR "The S-101 portrayal catalogue requires Lua 5.4, found ${LUA_VERSION_STRING}")
    endif()
    add_library(deps::lua INTERFACE IMPORTED)
    set_target_properties(deps::lua PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${LUA_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${LUA_LIBRARIES}")

    # conda-forge's pkg-config treats its own prefix as a system path.
    # MSVC does not search it implicitly, so keep those flags.
    set(ENV{PKG_CONFIG_ALLOW_SYSTEM_CFLAGS} 1)
    set(ENV{PKG_CONFIG_ALLOW_SYSTEM_LIBS} 1)
    pkg_check_modules(WINDOWS_CAIRO REQUIRED IMPORTED_TARGET cairo)
    pkg_check_modules(WINDOWS_CATALOGUE REQUIRED IMPORTED_TARGET librsvg-2.0 fribidi>=1.0 freetype2)
    pkg_check_modules(WINDOWS_SCREEN_TEXT REQUIRED IMPORTED_TARGET pangocairo)
    pkg_check_modules(WINDOWS_PDF REQUIRED IMPORTED_TARGET cairo-pdf)
    pkg_check_modules(WINDOWS_ZSTD REQUIRED IMPORTED_TARGET libzstd)
    # A few packaged .pc files still name an include directory on the machine
    # that built them, and conda-forge's Windows pkg-config also lists private
    # libraries, as absolute paths that may not exist (fontconfig's expat.lib).
    # CMake rejects missing include paths of imported targets, and the linker
    # rejects missing libraries.
    foreach(module WINDOWS_CAIRO WINDOWS_CATALOGUE WINDOWS_SCREEN_TEXT WINDOWS_PDF WINDOWS_ZSTD)
        get_target_property(directories PkgConfig::${module} INTERFACE_INCLUDE_DIRECTORIES)
        if(directories)
            set(existing)
            foreach(directory IN LISTS directories)
                if(IS_DIRECTORY "${directory}")
                    list(APPEND existing "${directory}")
                endif()
            endforeach()
            set_property(TARGET PkgConfig::${module} PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${existing}")
        endif()
        get_target_property(options PkgConfig::${module} INTERFACE_LINK_OPTIONS)
        if(options)
            set(kept)
            foreach(option IN LISTS options)
                if(option MATCHES "\\.[Ll][Ii][Bb]$" AND IS_ABSOLUTE "${option}" AND NOT EXISTS "${option}")
                    message(STATUS "Ignoring missing library ${option} from ${module}")
                else()
                    list(APPEND kept "${option}")
                endif()
            endforeach()
            set_property(TARGET PkgConfig::${module} PROPERTY INTERFACE_LINK_OPTIONS "${kept}")
        endif()
    endforeach()

    bbn_dependency_group(chart-data GDAL::GDAL GEOS::geos_c PROJ::proj CURL::libcurl LibArchive::LibArchive
        LibXml2::LibXml2 PkgConfig::WINDOWS_CAIRO PNG::PNG)
    bbn_dependency_group(sdl SDL2::SDL2)
    bbn_dependency_group(catalogue PkgConfig::WINDOWS_CATALOGUE deps::lua)
    bbn_dependency_group(screen-text PkgConfig::WINDOWS_SCREEN_TEXT)
    bbn_dependency_group(pdf PkgConfig::WINDOWS_PDF)
    bbn_dependency_group(zstd PkgConfig::WINDOWS_ZSTD)
else()
    if(WIN32)
        message(WARNING "Native Windows builds use MSVC. See docs/development.md.")
    endif()
    if(BBN_GDAL_ROOT)
        list(PREPEND CMAKE_PREFIX_PATH "${BBN_GDAL_ROOT}")
        pkg_check_modules(PRIVATE_GDAL REQUIRED gdal>=3.14)
        file(REAL_PATH "${BBN_GDAL_ROOT}" gdal_root)
        file(REAL_PATH "${PRIVATE_GDAL_PREFIX}" gdal_found)
        if(NOT gdal_root STREQUAL gdal_found)
            message(FATAL_ERROR "${BBN_GDAL_ROOT} has no GDAL. pkg-config found ${gdal_found}")
        endif()
    endif()
    pkg_check_modules(CHART_DATA REQUIRED IMPORTED_TARGET
        gdal>=3.10 geos>=3.10 proj libcurl>=7.68 libarchive libxml-2.0 cairo libpng)
    pkg_check_modules(SDL REQUIRED IMPORTED_TARGET sdl2>=2.0.18)
    pkg_check_modules(CATALOGUE REQUIRED IMPORTED_TARGET librsvg-2.0 lua5.4 fribidi>=1.0)
    pkg_check_modules(SCREEN_TEXT REQUIRED IMPORTED_TARGET pangocairo)
    pkg_check_modules(PDF REQUIRED IMPORTED_TARGET cairo-pdf)
    pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)

    bbn_dependency_group(chart-data PkgConfig::CHART_DATA)
    bbn_dependency_group(sdl PkgConfig::SDL)
    bbn_dependency_group(catalogue PkgConfig::CATALOGUE)
    bbn_dependency_group(screen-text PkgConfig::SCREEN_TEXT)
    bbn_dependency_group(pdf PkgConfig::PDF)
    bbn_dependency_group(zstd PkgConfig::ZSTD)
endif()

pkg_get_variable(PROJ_DATA_DIR proj datadir)
if(NOT PROJ_DATA_DIR)
    set(PROJ_DATA_DIR "/usr/share/proj")
endif()
# Compiled into a C++ string literal: no backslashes.
file(TO_CMAKE_PATH "${PROJ_DATA_DIR}" PROJ_DATA_DIR)
