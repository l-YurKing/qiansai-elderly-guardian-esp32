# 测试入口说明：
# 1. 正式编译时不包含本目录
# 2. 独立测试时，把 test_main.cc 和目标测试文件临时接入主组件
# 3. 一次只打开一个主测试宏
# 4. 摄像头/电机若无硬件，保持 HAS_CAMERA / HAS_MOTOR 注释状态即可

# add_definitions(-DTEST_DISPLAY)
# add_definitions(-DTEST_CAMERA)
# add_definitions(-DTEST_MOTOR)
# add_definitions(-DTEST_TF_STORAGE)
# add_definitions(-DTEST_CRON)

# add_definitions(-DHAS_CAMERA)
# add_definitions(-DHAS_MOTOR)
