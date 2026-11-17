add_executable(fuzz_board fuzz_board.cpp)
target_link_libraries(fuzz_board PRIVATE hd_core)
target_compile_options(fuzz_board PRIVATE -fsanitize=fuzzer,address,undefined)
target_link_options(fuzz_board PRIVATE -fsanitize=fuzzer,address,undefined)
