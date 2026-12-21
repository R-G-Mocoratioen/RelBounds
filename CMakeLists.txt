cmake_minimum_required(VERSION 3.20)
project(RelBounds VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Prefer lld when available for fast linking against LLVM/Clang
find_program(LLD_PROGRAM ld.lld)
if(LLD_PROGRAM)
    add_link_options("-fuse-ld=lld")
endif()

find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG)
find_package(GTest REQUIRED CONFIG)

message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION}")
message(STATUS "Using LLVMConfig.cmake in: ${LLVM_DIR}")
message(STATUS "Using ClangConfig.cmake in: ${Clang_DIR}")

# Core library (pure C++, no Clang dependency -> fast unit tests!)
add_library(relbounds_core STATIC
    src/ir/RelIR.cpp
    src/ir/ContainerModel.cpp
    src/frontend/CallGraphBuilder.cpp
    src/domain/IntervalDomain.cpp
    src/domain/CongruenceDomain.cpp
    src/domain/PlanarPoly.cpp
    src/domain/TvpiDomain.cpp
    src/domain/PackedTvpi.cpp
    src/domain/OctagonDBM.cpp
    src/domain/ReducedProduct.cpp
    src/analysis/FixpointEngine.cpp
    src/analysis/SummaryManager.cpp
    src/analysis/TopDownRefiner.cpp
    src/analysis/BoundsAuditor.cpp
    src/report/DiagnosticPrinter.cpp
    src/report/SarifExporter.cpp
    src/report/DotExporter.cpp
)

target_include_directories(relbounds_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(relbounds_core PRIVATE
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)

# Clang frontend library
add_library(relbounds_frontend STATIC
    src/frontend/ClangFrontend.cpp
)

target_include_directories(relbounds_frontend PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(relbounds_frontend SYSTEM PRIVATE
    ${LLVM_INCLUDE_DIRS}
    ${CLANG_INCLUDE_DIRS}
)
target_compile_definitions(relbounds_frontend PRIVATE ${LLVM_DEFINITIONS_LIST})
target_compile_options(relbounds_frontend PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(relbounds_frontend PUBLIC
    relbounds_core
    clang-cpp
    LLVM
)

# Main CLI executable
add_executable(relbounds
    src/main.cpp
)
target_include_directories(relbounds SYSTEM PRIVATE
    ${LLVM_INCLUDE_DIRS}
    ${CLANG_INCLUDE_DIRS}
)
target_compile_definitions(relbounds PRIVATE ${LLVM_DEFINITIONS_LIST})
target_link_libraries(relbounds PRIVATE
    relbounds_frontend
    relbounds_core
    clang-cpp
    LLVM
)

# Unit tests
enable_testing()

add_executable(relbounds_unit_tests
    tests/unit/test_domains.cpp
    tests/unit/test_analysis.cpp
)
target_link_libraries(relbounds_unit_tests PRIVATE
    relbounds_core
    GTest::gtest_main
)
include(GoogleTest)
gtest_discover_tests(relbounds_unit_tests)
