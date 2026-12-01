cmake_minimum_required(VERSION 3.16)
project(secure_dma_host_checks LANGUAGES CXX)
enable_testing()
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
option(SECURE_DMA_UBSAN "Enable undefined behavior checks" OFF)
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CORE ${CMAKE_CURRENT_LIST_DIR}/../../src/runtime/core)
set(SDMA ${CORE}/src/memory/secure_dma)
set(SLICE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(SLICE_BODY ${SLICE_DIR}/copy_slicing.generated.inc)
set(SLICE_SIZE ${SLICE_DIR}/copy_slice_size.generated.inc)
add_custom_command(OUTPUT ${SLICE_BODY} ${SLICE_SIZE}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/extract_copy_slicing.py
        ${CMAKE_CURRENT_LIST_DIR}/../.. ${SLICE_DIR}
    DEPENDS ${CMAKE_CURRENT_LIST_DIR}/extract_copy_slicing.py ${SDMA}/secure_dma_engine.cc ${SDMA}/secure_dma_route.cc
        ${CORE}/src/api_impl/api_impl.cc ${CORE}/src/api_impl/api_impl_david.cc
        ${CORE}/../api/api.hpp ${CORE}/inc/spec/base_info.hpp ${CORE}/inc/task/task_base.hpp
    VERBATIM)
add_custom_target(copy_slice_bodies DEPENDS ${SLICE_BODY} ${SLICE_SIZE})

add_library(secure_dma_protocol STATIC
    ${SDMA}/secure_dma_aes_ctr.cc ${SDMA}/secure_dma_crypto.cc
    ${SDMA}/secure_dma_transfer.cc ${SDMA}/secure_dma_log.cc)
target_include_directories(secure_dma_protocol PUBLIC ${CORE}/inc ${SLICE_DIR})
add_dependencies(secure_dma_protocol copy_slice_bodies)
target_link_libraries(secure_dma_protocol PUBLIC OpenSSL::Crypto Threads::Threads)

set(ENGINE_SOURCES
    ${SDMA}/secure_dma_wait_dispatch.cc ${SDMA}/secure_dma_small_graph.cc ${SDMA}/secure_dma_small_eager.cc
    ${SDMA}/secure_dma_completion.cc ${SDMA}/secure_dma_engine.cc ${SDMA}/secure_dma_large_copy.cc
    ${SDMA}/secure_dma_memory.cc ${SDMA}/secure_dma_executor.cc ${SDMA}/secure_dma_key.cc)
add_executable(executor test_executor.cc ${SDMA}/secure_dma_executor.cc)
target_link_libraries(executor PRIVATE secure_dma_protocol)
add_test(NAME executor COMMAND executor)

add_executable(copy_slicing test_copy_slicing.cc ${SLICE_BODY} ${SLICE_SIZE})
target_include_directories(copy_slicing PRIVATE stub)
target_link_libraries(copy_slicing PRIVATE secure_dma_protocol)
add_test(NAME copy_slicing COMMAND copy_slicing)

# Generic Runtime callback/notify regression coverage.
add_executable(callback_notify test_callback_notify.cc ${CORE}/src/utils/subscribe_notify.cc)
target_include_directories(callback_notify PRIVATE notify_stub ${CORE}/inc/utils)
target_link_libraries(callback_notify PRIVATE Threads::Threads)
add_test(NAME callback_notify COMMAND callback_notify)

add_executable(host_completion test_host_completion.cc ${SDMA}/secure_dma_completion.cc)
target_include_directories(host_completion PRIVATE stub ${CORE}/inc)
target_link_libraries(host_completion PRIVATE Threads::Threads)
add_test(NAME host_completion COMMAND host_completion)

# Checkout-pair coverage uses the real independent Device readers without linking it into production Runtime.
set(AICPU_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../aicpu" CACHE PATH "Sibling AICPU checkout for protocol pairing")
set(PAIRED_DEVICE_SOURCES
    ${AICPU_SOURCE_DIR}/ms_kernels/src/secure_dma/secure_dma_small_graph_device.cc
    ${AICPU_SOURCE_DIR}/ms_kernels/src/secure_dma/secure_dma_large_device.cc
    ${AICPU_SOURCE_DIR}/ms_kernels/src/secure_dma/secure_dma_small_eager_device.cc)
add_executable(copy_pair test_copy_pair.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(copy_pair PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(copy_pair PRIVATE secure_dma_protocol)
add_test(NAME copy_pair COMMAND copy_pair)
set_tests_properties(copy_pair PROPERTIES TIMEOUT 30)

add_executable(copy_limits test_copy_limits.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${SDMA}/secure_dma_route.cc
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(copy_limits PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(copy_limits PRIVATE secure_dma_protocol)
add_test(NAME copy_limits COMMAND copy_limits)
set_tests_properties(copy_limits PROPERTIES TIMEOUT 30)

add_executable(secure_routes test_secure_routes.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${SDMA}/secure_dma_route.cc
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(secure_routes PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(secure_routes PRIVATE secure_dma_protocol)
add_test(NAME secure_routes COMMAND secure_routes)
set_tests_properties(secure_routes PROPERTIES TIMEOUT 30)

add_executable(copy_logging test_copy_logging.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${SDMA}/secure_dma_route.cc
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(copy_logging PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_compile_definitions(copy_logging PRIVATE SECURE_DMA_TEST_RUNTIME_LOG=1)
target_link_libraries(copy_logging PRIVATE secure_dma_protocol)
add_test(NAME copy_logging_default COMMAND copy_logging default)
add_test(NAME copy_logging_info COMMAND copy_logging info)
set_tests_properties(copy_logging_default copy_logging_info PROPERTIES TIMEOUT 15)

# Exercise the production API bodies, with only their Runtime dependencies stubbed.
set(API_ENTRIES_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(API_ENTRIES_INC ${API_ENTRIES_DIR}/api_entries.generated.inc)
add_custom_command(OUTPUT ${API_ENTRIES_INC}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/extract_api_entries.py
        ${CORE}/src/api_impl/api_impl.cc ${API_ENTRIES_INC}
    DEPENDS ${CORE}/src/api_impl/api_impl.cc ${CMAKE_CURRENT_LIST_DIR}/extract_api_entries.py
    VERBATIM)
add_executable(api_entries test_api_entries.cc ${API_ENTRIES_INC} fake_dispatch.cc ${ENGINE_SOURCES}
    ${SDMA}/secure_dma_route.cc
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(api_entries PRIVATE ${API_ENTRIES_DIR} stub
    ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(api_entries PRIVATE secure_dma_protocol)
add_test(NAME api_entries COMMAND api_entries)
set_tests_properties(api_entries PROPERTIES TIMEOUT 30)

# Exercise the real Context policy and acquisition bodies without device dependencies.
set(CONTEXT_POLICY_INC ${CMAKE_CURRENT_BINARY_DIR}/generated/context_policy.generated.inc)
add_custom_command(OUTPUT ${CONTEXT_POLICY_INC}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/extract_context_policy.py
        ${CORE}/src/context/context.cc ${CONTEXT_POLICY_INC}
    DEPENDS ${CORE}/src/context/context.cc ${CMAKE_CURRENT_LIST_DIR}/extract_context_policy.py
    VERBATIM)
add_executable(context_policy test_context_policy.cc ${CONTEXT_POLICY_INC})
target_include_directories(context_policy PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(context_policy PRIVATE Threads::Threads)
add_test(NAME context_policy COMMAND context_policy)

# Compile the production batch loop to catch error propagation and failIdx regressions.
set(BATCH_LOOP_INC ${CMAKE_CURRENT_BINARY_DIR}/generated/batch_loop.generated.inc)
add_custom_command(OUTPUT ${BATCH_LOOP_INC}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/extract_batch_loop.py
        ${CORE}/src/api_impl/api_impl.cc ${BATCH_LOOP_INC}
    DEPENDS ${CORE}/src/api_impl/api_impl.cc ${CMAKE_CURRENT_LIST_DIR}/extract_batch_loop.py
    VERBATIM)
add_executable(batch_loop test_batch_loop.cc ${BATCH_LOOP_INC})
target_include_directories(batch_loop PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
add_test(NAME batch_loop COMMAND batch_loop)

add_executable(host_completion_api test_host_completion_api.cc ${SDMA}/secure_dma_completion.cc)
target_include_directories(host_completion_api PRIVATE ${CORE}/inc ${CMAKE_CURRENT_LIST_DIR}/../../pkg_inc/runtime ${CMAKE_CURRENT_LIST_DIR}/../../pkg_inc)
target_link_libraries(host_completion_api PRIVATE Threads::Threads)
add_test(NAME host_completion_api COMMAND host_completion_api)

# Compile the real dispatch with production ABI types and a fake device/loader boundary.
add_executable(operator_dispatch test_operator_dispatch.cc ${SDMA}/secure_dma_runtime.cc)
target_include_directories(operator_dispatch PRIVATE dispatch_stub
    ${CMAKE_CURRENT_LIST_DIR}/../../pkg_inc/runtime
    ${CMAKE_CURRENT_LIST_DIR}/../../pkg_inc/runtime/runtime
    ${CMAKE_CURRENT_LIST_DIR}/../../pkg_inc ${CORE}/inc/args)
target_link_libraries(operator_dispatch PRIVATE secure_dma_protocol)
add_test(NAME operator_dispatch COMMAND operator_dispatch)
add_test(NAME operator_dispatch_info COMMAND operator_dispatch info)

foreach(target secure_dma_protocol executor copy_slicing
               callback_notify host_completion copy_pair copy_limits secure_routes copy_logging api_entries context_policy batch_loop host_completion_api operator_dispatch)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    if(SECURE_DMA_UBSAN)
        target_compile_options(${target} PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
        target_link_options(${target} PUBLIC -fsanitize=undefined -fno-sanitize-recover=all)
    endif()
endforeach()

include(${CMAKE_CURRENT_LIST_DIR}/large_copy_test.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/graph_large_copy_test.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/capture_graph_hooks_test.cmake)

# Run actual large-copy scheduling with a gate only around its Host crypto boundary. The
# gate delegates to production crypto; small-copy and paired Device crypto are untouched.
set(WORKER_ENGINE_SOURCES ${ENGINE_SOURCES})
list(REMOVE_ITEM WORKER_ENGINE_SOURCES ${SDMA}/secure_dma_large_copy.cc)
add_executable(device_workers test_device_workers.cc worker_large_copy.cc fake_dispatch.cc
    ${WORKER_ENGINE_SOURCES}
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(device_workers PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src
    ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(device_workers PRIVATE secure_dma_protocol)
target_compile_options(device_workers PRIVATE -Wall -Wextra -Werror)
if(SECURE_DMA_UBSAN)
    target_compile_options(device_workers PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(device_workers PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME device_workers_config COMMAND device_workers config)
add_test(NAME device_workers_pipeline COMMAND device_workers pipeline)
set_tests_properties(device_workers_config device_workers_pipeline PROPERTIES TIMEOUT 30)

# Per-path frame contract: real Runtime queues, CTR crypto and the paired Device consumer.
add_executable(framed_paths test_framed_paths.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(framed_paths PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src
    ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(framed_paths PRIVATE secure_dma_protocol)
target_compile_options(framed_paths PRIVATE -Wall -Wextra -Werror)
if(SECURE_DMA_UBSAN)
    target_compile_options(framed_paths PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(framed_paths PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME framed_paths COMMAND framed_paths)
set_tests_properties(framed_paths PROPERTIES TIMEOUT 30)

add_executable(small_eager_contract test_small_eager_contract.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(small_eager_contract PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_compile_options(small_eager_contract PRIVATE -Wall -Wextra -Werror)
target_link_libraries(small_eager_contract PRIVATE secure_dma_protocol)
if(SECURE_DMA_UBSAN)
    target_compile_options(small_eager_contract PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(small_eager_contract PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME small_eager_contract_wire COMMAND small_eager_contract wire)
add_test(NAME small_eager_contract_d2h_start COMMAND small_eager_contract d2h-start)
set_tests_properties(small_eager_contract_wire small_eager_contract_d2h_start PROPERTIES TIMEOUT 15)

add_executable(small_eager_pair test_small_eager_pair.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(small_eager_pair PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_compile_options(small_eager_pair PRIVATE -Wall -Wextra -Werror)
target_link_libraries(small_eager_pair PRIVATE secure_dma_protocol)
if(SECURE_DMA_UBSAN)
    target_compile_options(small_eager_pair PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(small_eager_pair PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME small_eager_pair COMMAND small_eager_pair)
set_tests_properties(small_eager_pair PROPERTIES TIMEOUT 15)

add_executable(protocol_separation test_protocol_separation.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(protocol_separation PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_compile_options(protocol_separation PRIVATE -Wall -Wextra -Werror)
target_link_libraries(protocol_separation PRIVATE secure_dma_protocol)
if(SECURE_DMA_UBSAN)
    target_compile_options(protocol_separation PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(protocol_separation PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME protocol_separation COMMAND protocol_separation)
set_tests_properties(protocol_separation PROPERTIES TIMEOUT 15)

add_executable(mode_geometry test_mode_geometry.cc fake_dispatch.cc ${ENGINE_SOURCES} ${SDMA}/secure_dma_route.cc
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(mode_geometry PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_compile_options(mode_geometry PRIVATE -Wall -Wextra -Werror)
target_link_libraries(mode_geometry PRIVATE secure_dma_protocol)
if(SECURE_DMA_UBSAN)
    target_compile_options(mode_geometry PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(mode_geometry PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME mode_geometry COMMAND mode_geometry)
set_tests_properties(mode_geometry PROPERTIES TIMEOUT 15)
