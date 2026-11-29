set(incs .)
set(srcs
    cp_main.c
    reader_ipc_cli.c
    )

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}")
