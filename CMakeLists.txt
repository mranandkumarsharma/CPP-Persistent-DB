cmake_minimum_required(VERSION 3.14)
project(CDB VERSION 1.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CDB_WERROR "Treat compiler warnings as errors" OFF)
option(CDB_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

add_executable(cdb
    src/Catalog.cpp
    src/CommandHandler.cpp
    src/DataType.cpp
    src/Filter.cpp
    src/Index.cpp
    src/Main.cpp
    src/Query.cpp
    src/Storage.cpp
    src/Utility.cpp
)
target_include_directories(cdb PRIVATE include)
target_compile_definitions(cdb PRIVATE CDB_VERSION="${PROJECT_VERSION}")

if(MSVC)
    # Makes arguments and file names UTF-8 (Windows 10 1903 and later).
    target_sources(cdb PRIVATE windows/utf8.manifest)
    target_compile_options(cdb PRIVATE /W4 /utf-8 $<$<BOOL:${CDB_WERROR}>:/WX>)
    target_compile_definitions(cdb PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(cdb PRIVATE -Wall -Wextra -Wpedantic $<$<BOOL:${CDB_WERROR}>:-Werror>)
endif()

if(CDB_SANITIZE AND NOT MSVC)
    target_compile_options(cdb PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(cdb PRIVATE -fsanitize=address,undefined)
endif()

include(GNUInstallDirs)
install(TARGETS cdb RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES LICENSE README.md DESTINATION .)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
        add_test(NAME cli COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.py)
        set_tests_properties(cli PROPERTIES ENVIRONMENT "CDB_BIN=$<TARGET_FILE:cdb>")
        if(APPLE AND NOT CDB_SANITIZE)
            # Stops cdb at every change to a file; the sanitizers do not allow it.
            add_library(crash_points SHARED tests/crash_points.c)
            add_test(NAME crash COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_crash.py)
            set_tests_properties(crash PROPERTIES ENVIRONMENT
                "CDB_BIN=$<TARGET_FILE:cdb>;CRASH_LIB=$<TARGET_FILE:crash_points>")
        endif()
    else()
        message(WARNING "Python 3 not found: tests are disabled")
    endif()
endif()
