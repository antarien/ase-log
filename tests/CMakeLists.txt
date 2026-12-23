cmake_minimum_required(VERSION 3.20)

#[[
ASE CORE TEST CONFIGURATION

@file        CMakeLists.txt
@brief       Test targets of ase-log: the acceptance program of the log sinks
@description ase-log-acceptance-test reads every criterion of core/ase-log/acceptance/, drives the real logger of
             init_tui_standalone over a log file that stands still (register P0867) and writes
             core/ase-log/acceptance/verdict/verdict.json for the gate. The folder and the build reach the program as
             compile definitions, the form of ase-ecs-acceptance-test.

@module      ase-log
@layer       1 (Core)
@usecase     usecase:101687 - write the log file aside
@created     2026-12-14
@modified    2026-12-14
@version     00.00.01.00001 [feat]

Copyright (c) Jan Ohlmann. All rights reserved.
Licensed to ANTARES SIMULACAO LTDA. Use is governed by LICENSE.md and PJV.md in this repository.
SPDX-License-Identifier: LicenseRef-ASE-LIC
]]
find_package(doctest QUIET)
if(NOT doctest_FOUND AND NOT TARGET doctest::doctest)
    include(FetchContent)
    FetchContent_Declare(
        doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG v2.4.12
    )
    FetchContent_MakeAvailable(doctest)
endif()

add_executable(ase-log-acceptance-test
    test_log_acceptance.cpp
)

target_compile_definitions(ase-log-acceptance-test
    PRIVATE
        DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
        ASE_LOG_ACCEPTANCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../acceptance"
        ASE_ACCEPTANCE_BUILD="${CMAKE_BINARY_DIR}"   # the build the verdict came from (acceptance_verdict.hpp)
)

target_compile_features(ase-log-acceptance-test PRIVATE cxx_std_20)

target_link_libraries(ase-log-acceptance-test
    PRIVATE
        ase::log
        ase::tests-acceptance   # the criterion loader, the measures, RapidCheck
        doctest::doctest
)

# THE UNIT HOOK RUNS THIS PROGRAM, NEVER CTEST (operator 2026-12-06: acceptance criteria run through the hooks
# at the write and are no step of the app build). tools/ase-forge/ase-harness/lib/unit_acceptance.py builds this
# target alone after a write into its unit or its closure, runs it within ASE_ACCEPTANCE_DEADLINE_S and keeps the
# run record of its verdict (ARCH_ASE_AUT, section Der Hook-Lauf).
set_target_properties(ase-log-acceptance-test PROPERTIES EXCLUDE_FROM_ALL ON ASE_ACCEPTANCE_DEADLINE_S 300)

set_target_properties(ase-log-acceptance-test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
