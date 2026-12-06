# Vendored evmone v0.9.1 + evmc v10.0.0 + intx v0.9.3 + keccak256 shim.
# Built directly from sources to avoid evmone's Hunter/cmake dependency chain.

add_library(evmone STATIC
    evmc/lib/instruction_names.c
    evmc/lib/instruction_metrics.c
    evmone/lib/evmone/advanced_analysis.cpp
    evmone/lib/evmone/advanced_execution.cpp
    evmone/lib/evmone/advanced_instructions.cpp
    evmone/lib/evmone/baseline.cpp
    evmone/lib/evmone/baseline_instruction_table.cpp
    evmone/lib/evmone/eof.cpp
    evmone/lib/evmone/instructions_calls.cpp
    evmone/lib/evmone/instructions_storage.cpp
    evmone/lib/evmone/tracing.cpp
    evmone/lib/evmone/vm.cpp
)

target_include_directories(evmone PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/evmone/include
    ${CMAKE_CURRENT_SOURCE_DIR}/evmone/lib
    ${CMAKE_CURRENT_SOURCE_DIR}/evmc
    ${CMAKE_CURRENT_SOURCE_DIR}/intx
    ${CMAKE_CURRENT_SOURCE_DIR}/keccak
)

target_compile_features(evmone PUBLIC cxx_std_17)
target_compile_definitions(evmone PRIVATE PROJECT_VERSION="0.9.1")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(evmone PRIVATE -fno-exceptions -fno-rtti)
endif()
