set(CAPTURE_GRAPH_HOOKS_INC ${CMAKE_CURRENT_BINARY_DIR}/generated/capture_graph_hooks.generated.inc)
add_custom_command(OUTPUT ${CAPTURE_GRAPH_HOOKS_INC}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/extract_capture_graph_hooks.py
        ${CORE}/../feature/aclgraph/capture_model.cc ${CAPTURE_GRAPH_HOOKS_INC}
    DEPENDS ${CORE}/../feature/aclgraph/capture_model.cc
        ${CMAKE_CURRENT_LIST_DIR}/extract_capture_graph_hooks.py
    VERBATIM)
add_executable(capture_graph_hooks ${CMAKE_CURRENT_LIST_DIR}/test_capture_graph_hooks.cc ${CAPTURE_GRAPH_HOOKS_INC})
target_include_directories(capture_graph_hooks PRIVATE ${CORE}/inc ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(capture_graph_hooks PRIVATE Threads::Threads)
target_compile_options(capture_graph_hooks PRIVATE -Wall -Wextra -Werror)
if(SECURE_DMA_UBSAN)
    target_compile_options(capture_graph_hooks PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
    target_link_options(capture_graph_hooks PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
endif()
add_test(NAME capture_graph_hooks COMMAND capture_graph_hooks)
set_tests_properties(capture_graph_hooks PROPERTIES TIMEOUT 15)
