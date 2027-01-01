cmake_minimum_required(VERSION 2.8.7)

project(org.webosports.service.ipkg C)

include(webOS/webOS)
webos_modules_init(1 0 0 QUALIFIER RC2)
webos_component(2 0 0)

include(FindPkgConfig)

pkg_check_modules(GLIB2 REQUIRED glib-2.0)
include_directories(${GLIB2_INCLUDE_DIRS})
webos_add_compiler_flags(ALL ${GLIB2_CFLAGS})

pkg_check_modules(LUNASERVICE2 REQUIRED luna-service2)
include_directories(${LUNASERVICE2_INCLUDE_DIRS})
webos_add_compiler_flags(ALL ${LUNASERVICE2_CFLAGS})

pkg_check_modules(MJSON REQUIRED json-c)
include_directories(${MJSON_INCLUDE_DIRS})
webos_add_compiler_flags(ALL ${MJSON_CFLAGS})

# ipk_check.c reads the packages' gzip'd control and data archives itself,
# fetch.c unpacks the gzip'd feed indexes.
pkg_check_modules(ZLIB REQUIRED zlib)
include_directories(${ZLIB_INCLUDE_DIRS})
webos_add_compiler_flags(ALL ${ZLIB_CFLAGS})

webos_add_compiler_flags(ALL -Wall)
webos_add_linker_options(ALL --no-undefined)

add_definitions(-DVERSION=\"2.0.0\")

file(GLOB SOURCE_FILES src/*.c)

add_executable(org.webosports.service.ipkg ${SOURCE_FILES})
target_link_libraries(org.webosports.service.ipkg
    ${GLIB2_LDFLAGS} ${LUNASERVICE2_LDFLAGS} ${MJSON_LDFLAGS} ${ZLIB_LDFLAGS}
    rt pthread)

# Unit tests for the package checks: -DBUILD_TESTS=ON, then ctest (or run
# test_ipk_check, also on the device).
option(BUILD_TESTS "Build the unit tests" OFF)
if(BUILD_TESTS)
    enable_testing()
    add_executable(test_ipk_check tests/test_ipk_check.c src/ipk_check.c)
    target_include_directories(test_ipk_check PRIVATE src)
    target_link_libraries(test_ipk_check ${ZLIB_LDFLAGS})
    add_test(NAME ipk-check COMMAND test_ipk_check)
    add_executable(test_fetch tests/test_fetch.c src/fetch.c)
    target_include_directories(test_fetch PRIVATE src)
    target_link_libraries(test_fetch ${ZLIB_LDFLAGS} pthread)
    add_test(NAME fetch COMMAND test_fetch)
    # Includes luna_methods.c: the service's own process runner.
    add_executable(test_run_argv tests/test_run_argv.c src/ipk_check.c src/fetch.c src/luna_service.c)
    target_include_directories(test_run_argv PRIVATE src)
    target_compile_options(test_run_argv PRIVATE -fcommon)
    target_link_libraries(test_run_argv
        ${GLIB2_LDFLAGS} ${LUNASERVICE2_LDFLAGS} ${MJSON_LDFLAGS} ${ZLIB_LDFLAGS} rt pthread)
    add_test(NAME run-argv COMMAND test_run_argv)
    # Includes luna_methods.c too; needs root for /media/cryptofs (see the file).
    add_executable(test_remove_replies tests/test_remove_replies.c src/ipk_check.c src/fetch.c src/luna_service.c)
    target_include_directories(test_remove_replies PRIVATE src)
    target_compile_options(test_remove_replies PRIVATE -fcommon)
    target_link_libraries(test_remove_replies
        ${GLIB2_LDFLAGS} ${LUNASERVICE2_LDFLAGS} ${MJSON_LDFLAGS} ${ZLIB_LDFLAGS} rt pthread)
    add_test(NAME remove-replies COMMAND test_remove_replies)
    set_tests_properties(remove-replies PROPERTIES SKIP_RETURN_CODE 77)
    # How a failed install is taken back; like remove-replies.
    add_executable(test_install_revert tests/test_install_revert.c src/ipk_check.c src/fetch.c src/luna_service.c)
    target_include_directories(test_install_revert PRIVATE src)
    target_compile_options(test_install_revert PRIVATE -fcommon)
    target_link_libraries(test_install_revert
        ${GLIB2_LDFLAGS} ${LUNASERVICE2_LDFLAGS} ${MJSON_LDFLAGS} ${ZLIB_LDFLAGS} rt pthread)
    add_test(NAME install-revert COMMAND test_install_revert)
    set_tests_properties(install-revert PROPERTIES SKIP_RETURN_CODE 77)
    # The confirm token and maintainer scripts; like remove-replies.
    add_executable(test_confirm_scripts tests/test_confirm_scripts.c src/ipk_check.c src/fetch.c src/luna_service.c)
    target_include_directories(test_confirm_scripts PRIVATE src)
    target_compile_options(test_confirm_scripts PRIVATE -fcommon)
    target_link_libraries(test_confirm_scripts
        ${GLIB2_LDFLAGS} ${LUNASERVICE2_LDFLAGS} ${MJSON_LDFLAGS} ${ZLIB_LDFLAGS} rt pthread)
    add_test(NAME confirm-scripts COMMAND test_confirm_scripts)
    set_tests_properties(confirm-scripts PROPERTIES SKIP_RETURN_CODE 77)
endif()

webos_build_daemon()
webos_build_system_bus_files()
