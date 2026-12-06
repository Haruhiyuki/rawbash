add_library(bashwin_builtins STATIC bw_builtins.c bw_navigation.c bw_io.c bw_variables.c bw_control.c bw_options.c bw_test.c)
target_link_libraries(bashwin_builtins PUBLIC bashwin_runtime bashwin_warnings)
