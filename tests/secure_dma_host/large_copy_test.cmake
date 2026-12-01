add_executable(large_copy test_large_copy.cc fake_dispatch.cc
    ${SDMA}/secure_dma_large_copy.cc ${SDMA}/secure_dma_wait_dispatch.cc
    ${SDMA}/secure_dma_memory.cc ${SDMA}/secure_dma_completion.cc ${SDMA}/secure_dma_executor.cc
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(large_copy PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src
    ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(large_copy PRIVATE secure_dma_protocol)
target_compile_options(large_copy PRIVATE -Wall -Wextra -Werror)
if(SECURE_DMA_UBSAN)
    target_compile_options(large_copy PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(large_copy PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME large_copy COMMAND large_copy)
set_tests_properties(large_copy PROPERTIES TIMEOUT 30)
