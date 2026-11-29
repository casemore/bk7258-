# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

include($ENV{ARMINO_TOOLS_PATH}/build_tools/cmake/project.cmake)

# ---------------------------------------------------------------------------
# 触摸驱动引脚覆盖（必须在 project() 之前）
#
# ap/middleware/driver/tp/tp_driver.c:51-56 把复位和中断脚写成了宏默认值：
#     TP_RST_GPIO_ID = GPIO_9      (bk7258_ap 上 GPIO9 已分配给 I2S1_DOUT)
#     TP_INT_GPIO_ID = GPIO_6      (GPIO6 已分配给 QSPI1_IO2)
# 这两处既不是 Kconfig，也没有任何工程级配置入口，只能用 -D 覆盖。
#
# 本板的实际接法（见 ap/board_pins.h）：
#     TP_RST = GPIO40   TP_INT = GPIO41
#
# 放在工程级而不是改 SDK 的原因：
#   1. 不改 ap/middleware/driver/CMakeLists.txt —— 那是所有工程共用的组件，
#      在里面加 -D 会污染 app / doorbell / lvgl 等其它工程。
#   2. 工程级 COMPILE_DEFINITIONS 由 build.cmake:158 注入全局编译选项
#      （add_compile_options），对所有组件生效，效果一致且只影响本工程。
# ---------------------------------------------------------------------------
armino_build_set_property(COMPILE_DEFINITIONS "-DTP_RST_GPIO_ID=GPIO_40" APPEND)
armino_build_set_property(COMPILE_DEFINITIONS "-DTP_INT_GPIO_ID=GPIO_41" APPEND)

project(reader)
