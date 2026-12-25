# gopp_system_library(<target>
#     LIBS <name>... [HEADER <file>]
#     [PACKAGE <name> TARGETS <imported target>...]
#     [PKG_CONFIG <module>]
#     [REQUIRED])
#
# Defines the interface library <target> for a library installed on the
# machine: go++'s CMake build builds none of its dependencies. The library
# is taken from the first of these that has it:
#
#   LIBS        the compiler's own search paths: <target> links -l<name>...
#               This is how go++'s Jolt builds link them
#               (rules/system.rules), and what finds the libraries of a Nix
#               shell, which the compiler's wrapper knows and CMake doesn't.
#   PACKAGE     find_package(<name>), and its imported targets
#   PKG_CONFIG  the pkg-config module, with what a static link needs
#               (Libs.private) when GOPP_STATIC is on
#
# One "has it" when a program that includes <file> links with what it gives,
# statically with GOPP_STATIC. The compiler is asked first, because what it
# finds by itself is built for its target and its C library: a CMake package
# or a pkg-config module can be another compiler's, as the machine's
# pkg-config is in a Nix shell for musl, and is asked only for a library
# that is installed where the compiler doesn't look (name the prefix in
# CMAKE_PREFIX_PATH).
#
# Sets <target>_FOUND in the caller's scope. With REQUIRED, configuring
# fails when none of them has the library.
include_guard(GLOBAL)

include(CheckCXXSourceCompiles)
include(CMakePushCheckState)

# Whether a program that includes `header` links with the libraries, include
# directories and compile options a candidate gives; the result is cached in
# `result`.
function(_gopp_links result header libraries includes options)
  cmake_push_check_state(RESET)
  set(CMAKE_REQUIRED_QUIET ON)
  set(CMAKE_REQUIRED_LIBRARIES ${libraries})
  set(CMAKE_REQUIRED_INCLUDES ${includes})
  list(JOIN options " " CMAKE_REQUIRED_FLAGS)
  if(GOPP_STATIC)
    set(CMAKE_REQUIRED_LINK_OPTIONS -static)
  endif()
  set(source "int main() { return 0; }")
  if(header)
    string(PREPEND source "#include <${header}>\n")
  endif()
  check_cxx_source_compiles("${source}" ${result})
  cmake_pop_check_state()
endfunction()

function(gopp_system_library target)
  cmake_parse_arguments(PARSE_ARGV 1 L "REQUIRED" "PACKAGE;PKG_CONFIG;HEADER" "TARGETS;LIBS")
  if(TARGET ${target})
    set(${target}_FOUND TRUE PARENT_SCOPE)
    return()
  endif()
  set(found "")
  set(includes "")
  set(options "")

  if(L_LIBS)
    _gopp_links(${target}_LINKS "${L_HEADER}" "${L_LIBS}" "" "")
    if(${target}_LINKS)
      list(JOIN L_LIBS " -l" names)
      set(found "the compiler's search paths (-l${names})")
      set(libraries ${L_LIBS})
    endif()
  endif()

  if(NOT found AND L_PACKAGE)
    find_package(${L_PACKAGE} QUIET GLOBAL)
    if(${L_PACKAGE}_FOUND)
      _gopp_links(${target}_LINKS_PACKAGE "${L_HEADER}" "${L_TARGETS}" "" "")
      if(${target}_LINKS_PACKAGE)
        set(found "find_package(${L_PACKAGE})")
        set(libraries ${L_TARGETS})
      endif()
    endif()
  endif()

  if(NOT found AND L_PKG_CONFIG)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(${target}_PC QUIET ${L_PKG_CONFIG})
      if(${target}_PC_FOUND)
        # <prefix>_STATIC_* are the module's flags with --static.
        set(pc ${target}_PC)
        if(GOPP_STATIC)
          set(pc ${target}_PC_STATIC)
        endif()
        _gopp_links(${target}_LINKS_PKG_CONFIG "${L_HEADER}"
          "${${pc}_LDFLAGS}" "${${pc}_INCLUDE_DIRS}" "${${pc}_CFLAGS_OTHER}")
        if(${target}_LINKS_PKG_CONFIG)
          set(found "pkg-config ${L_PKG_CONFIG}")
          set(libraries ${${pc}_LDFLAGS})
          set(includes ${${pc}_INCLUDE_DIRS})
          set(options ${${pc}_CFLAGS_OTHER})
        endif()
      endif()
    endif()
  endif()

  if(found)
    add_library(${target} INTERFACE)
    target_link_libraries(${target} INTERFACE ${libraries})
    target_include_directories(${target} SYSTEM INTERFACE ${includes})
    target_compile_options(${target} INTERFACE ${options})
    message(STATUS "go++: ${target}: ${found}")
  elseif(L_REQUIRED)
    list(JOIN L_LIBS ", " names)
    message(FATAL_ERROR
      "The library ${names} (${target}) wasn't found: not as a CMake "
      "package, not by pkg-config and not on the compiler's search paths. "
      "Install it, or name its prefix in CMAKE_PREFIX_PATH.")
  endif()
  set(${target}_FOUND "${found}" PARENT_SCOPE)
endfunction()
