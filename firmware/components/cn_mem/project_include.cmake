# malloc and friends in a component that calls this mean the big memory (cn_mem.h). For CANary's own code, and nothing
# of ESP-IDF's.
function(cn_use_big_memory lib)
    target_compile_options(${lib} PRIVATE "SHELL:-include ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/include/cn_mem.h")
endfunction()
