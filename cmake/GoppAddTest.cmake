# gopp_add_test(<name> <target> [<argument>...])
#
# Registers the googletest program <target> with CTest as the test <name>,
# started as a terminal or Jolt starts it. CTest starts a test with its own
# log file open on a descriptor and with the PWD of whoever ran ctest, not
# the directory it starts the test in. The tests of os/exec count the first
# as a descriptor leaked to a child (GoOsExec.ExtraFiles) and compare the
# second with the working directory (GoOsExec.ImplicitPWD). So, except on
# Windows, the test is started through sh, which closes the descriptors 3
# to 9, and without PWD.
include_guard(GLOBAL)

function(gopp_add_test name target)
  if(WIN32)
    add_test(NAME ${name} COMMAND ${target} ${ARGN})
  else()
    add_test(NAME ${name}
      COMMAND sh -c [[exec "$0" "$@" 3>&- 4>&- 5>&- 6>&- 7>&- 8>&- 9>&-]]
        $<TARGET_FILE:${target}> ${ARGN})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT_MODIFICATION "PWD=unset:")
  endif()
endfunction()
