idf_component_register(SRCS "app_main.cpp"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES tb_protocol)
target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
