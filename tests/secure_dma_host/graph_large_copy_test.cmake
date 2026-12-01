add_executable(graph_large_copy test_graph_large_copy.cc fake_dispatch.cc ${ENGINE_SOURCES}
    ${PAIRED_DEVICE_SOURCES})
target_include_directories(graph_large_copy PRIVATE stub ${AICPU_SOURCE_DIR}/ms_kernels/src
    ${AICPU_SOURCE_DIR}/stub/aicpu_framework)
target_link_libraries(graph_large_copy PRIVATE secure_dma_protocol)
target_compile_options(graph_large_copy PRIVATE -Wall -Wextra -Werror)
if(SECURE_DMA_UBSAN)
    target_compile_options(graph_large_copy PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(graph_large_copy PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME graph_large_copy COMMAND graph_large_copy)
set_tests_properties(graph_large_copy PROPERTIES TIMEOUT 30)
