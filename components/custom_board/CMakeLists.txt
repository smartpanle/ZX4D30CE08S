# 仅提供 custom_board.h（板级引脚宏，无 .c）
idf_component_register(
    INCLUDE_DIRS "include"
    REQUIRES hal
)
