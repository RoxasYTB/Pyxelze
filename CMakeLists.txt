cmake_minimum_required(VERSION 3.20)
project(Pyxelze VERSION 1.4.8 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# Match the minimum macOS version of the bundled Roxify release.
if(APPLE)
    if(NOT CMAKE_OSX_ARCHITECTURES)
        set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "macOS architectures")
    endif()
    set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS version")
endif()

option(PYXELZE_BUILD_TESTS "Build unit tests (and Roxify integration tests when the binary is available)" OFF)
option(PYXELZE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(PYXELZE_SANITIZERS "Build with AddressSanitizer + UndefinedBehaviorSanitizer (GCC/Clang)" OFF)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network Svg Concurrent)
if(PYXELZE_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
endif()

# Shared compile options for every Pyxelze target. Warnings are on by
# default (they were previously whatever the compiler defaulted to);
# -Werror stays opt-in so a new compiler warning never breaks releases.
function(pyxelze_apply_compile_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
        if(PYXELZE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual)
        if(PYXELZE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
        if(PYXELZE_SANITIZERS)
            target_compile_options(${target} PRIVATE
                -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
endfunction()

set(SOURCES
    src/main.cpp
    src/core/AppConstants.h
    src/core/VirtualFile.h
    src/core/Logger.h
    src/core/Logger.cpp
    src/core/RoxRunner.h
    src/core/RoxRunner.cpp
    src/core/ProcessHelper.h
    src/core/ProcessHelper.cpp
    src/archive/ArchiveParser.h
    src/archive/ArchiveParser.cpp
    src/archive/CompressionService.h
    src/archive/CompressionService.cpp
    src/archive/ExtractionService.h
    src/archive/ExtractionService.cpp
    src/helpers/SizeFormatter.h
    src/helpers/SizeFormatter.cpp
    src/helpers/TempHelper.h
    src/helpers/TempHelper.cpp
    src/helpers/UpdateChecker.h
    src/helpers/UpdateChecker.cpp
    src/localization/Localization.h
    src/localization/Localization.cpp
    src/security/PassphraseManager.h
    src/security/PassphraseManager.cpp
    src/security/LicenseAlgorithm.h
    src/security/LicenseAlgorithm.cpp
    src/security/LicenseManager.h
    src/security/LicenseManager.cpp
    src/security/HardwareId.h
    src/security/HardwareId.cpp
    src/platform/PlatformService.h
    src/platform/PlatformService.cpp
    src/ui/ThemeManager.h
    src/ui/ThemeManager.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
    src/ui/AboutDialog.h
    src/ui/AboutDialog.cpp
    src/ui/ArchiveInfoDialog.h
    src/ui/ArchiveInfoDialog.cpp
    src/ui/ErrorDialog.h
    src/ui/ErrorDialog.cpp
    src/ui/ProgressDialog.h
    src/ui/ProgressDialog.cpp
    src/ui/PassphraseDialog.h
    src/ui/PassphraseDialog.cpp
    src/ui/IconProvider.h
    src/ui/IconProvider.cpp
    resources/resources.qrc
)

if(WIN32)
    set(WIN_RC_FILE "${CMAKE_SOURCE_DIR}/resources/pyxelze.rc")
    list(APPEND SOURCES ${WIN_RC_FILE})
endif()

qt_add_executable(pyxelze ${SOURCES})

target_include_directories(pyxelze PRIVATE src)
target_link_libraries(pyxelze PRIVATE Qt6::Widgets Qt6::Network Qt6::Svg Qt6::Concurrent)
pyxelze_apply_compile_options(pyxelze)

if(WIN32)
    set_target_properties(pyxelze PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

if(APPLE)
    set(MACOSX_ICON "${CMAKE_SOURCE_DIR}/resources/icons/pyxelze.icns")
    set_source_files_properties(${MACOSX_ICON} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(pyxelze PRIVATE ${MACOSX_ICON})
    set_target_properties(pyxelze PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "Pyxelze"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.roxasytb.pyxelze"
        MACOSX_BUNDLE_ICON_FILE "pyxelze.icns"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    )
endif()

if(WIN32)
    set(_rox_bin "roxify_native.exe")
else()
    set(_rox_bin "roxify_native")
endif()

set(ROXIFY_NATIVE "" CACHE FILEPATH "Path to roxify_native binary")
if(NOT ROXIFY_NATIVE)
    set(_sibling_repo "${CMAKE_SOURCE_DIR}/../roxify/target/release/${_rox_bin}")
    if(EXISTS "${_sibling_repo}")
        set(ROXIFY_NATIVE "${_sibling_repo}")
    endif()
endif()
if(NOT ROXIFY_NATIVE)
    # Search sibling build directories (e.g. build-debug/roxify/)
    file(GLOB _build_dirs LIST_DIRECTORIES true "${CMAKE_SOURCE_DIR}/build-*/roxify/${_rox_bin}")
    foreach(_c IN LISTS _build_dirs)
        if(EXISTS "${_c}")
            set(ROXIFY_NATIVE "${_c}")
            break()
        endif()
    endforeach()
endif()
if(NOT ROXIFY_NATIVE)
    execute_process(
        COMMAND npm root -g
        OUTPUT_VARIABLE NPM_ROOT OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NPM_ROOT)
        set(_candidates
            "${NPM_ROOT}/roxify/dist/${_rox_bin}"
            "${NPM_ROOT}/roxify/target/release/${_rox_bin}"
        )
        foreach(_c IN LISTS _candidates)
            if(EXISTS "${_c}")
                set(ROXIFY_NATIVE "${_c}")
                break()
            endif()
        endforeach()
    endif()
endif()

if(ROXIFY_NATIVE AND EXISTS "${ROXIFY_NATIVE}")
    message(STATUS "roxify_native: ${ROXIFY_NATIVE}")
    add_custom_command(TARGET pyxelze POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:pyxelze>/roxify"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ROXIFY_NATIVE}" "$<TARGET_FILE_DIR:pyxelze>/roxify/${_rox_bin}"
    )
    if(WIN32)
        install(PROGRAMS "${ROXIFY_NATIVE}" DESTINATION bin/roxify RENAME ${_rox_bin})
    else()
        install(PROGRAMS "${ROXIFY_NATIVE}" DESTINATION lib/pyxelze RENAME roxify_native)
    endif()
else()
    message(WARNING "roxify_native not found — set ROXIFY_NATIVE to the binary path")
endif()

install(TARGETS pyxelze
    RUNTIME DESTINATION bin
    BUNDLE DESTINATION .
)

if(PYXELZE_BUILD_TESTS)
    enable_testing()

    # Unit tests: no roxify_native required, so they can run on every
    # push/PR (see .github/workflows/ci.yml).
    qt_add_executable(pyxelze_unit_tests
        tests/UnitTests.cpp
        src/core/ProcessHelper.cpp
        src/core/RoxRunner.cpp
        src/core/Logger.cpp
        src/archive/ArchiveParser.cpp
        src/archive/ExtractionService.cpp
        src/helpers/TempHelper.cpp
        src/security/PassphraseManager.cpp
        src/localization/Localization.cpp
        src/platform/PlatformService.cpp
        src/ui/ProgressDialog.cpp
        src/ui/PassphraseDialog.cpp
        src/ui/ThemeManager.cpp
        resources/resources.qrc
    )
    target_include_directories(pyxelze_unit_tests PRIVATE src)
    target_link_libraries(pyxelze_unit_tests PRIVATE
        Qt6::Widgets Qt6::Network Qt6::Svg Qt6::Concurrent Qt6::Test)
    pyxelze_apply_compile_options(pyxelze_unit_tests)
    add_test(NAME unit_tests COMMAND pyxelze_unit_tests)
    set_tests_properties(unit_tests PROPERTIES
        TIMEOUT 120
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # Integration tests against the real roxify_native binary. They used
    # to be a hard configure error when the binary was missing, which made
    # PYXELZE_BUILD_TESTS unusable for plain unit-test runs.
    if(ROXIFY_NATIVE AND EXISTS "${ROXIFY_NATIVE}")
        file(STRINGS "${CMAKE_SOURCE_DIR}/roxify-version.txt" ROXIFY_VERSION LIMIT_COUNT 1)
        qt_add_executable(roxify_integration
            tests/RoxifyIntegration.cpp
            src/core/RoxRunner.cpp
            src/core/ProcessHelper.cpp
            src/core/Logger.cpp
            src/archive/ArchiveParser.cpp
        )
        target_include_directories(roxify_integration PRIVATE src)
        target_link_libraries(roxify_integration PRIVATE Qt6::Widgets)
        pyxelze_apply_compile_options(roxify_integration)
        target_compile_definitions(roxify_integration PRIVATE ROXIFY_EXPECTED_VERSION="${ROXIFY_VERSION}")
        add_custom_command(TARGET roxify_integration POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:roxify_integration>/roxify"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ROXIFY_NATIVE}" "$<TARGET_FILE_DIR:roxify_integration>/roxify/${_rox_bin}"
        )
        add_test(NAME roxify_roundtrip COMMAND roxify_integration)
        set_tests_properties(roxify_roundtrip PROPERTIES TIMEOUT 120)
    else()
        message(STATUS "roxify_native not available: skipping integration tests, unit tests only")
    endif()
endif()
