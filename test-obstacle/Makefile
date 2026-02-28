# ===== 1. 基本变量定义 =====
# 目标可执行文件名
TARGET   := obstacle_demo

# SDK 安装路径 (根据您之前的描述是 /opt/Lanxin-MRDVS)
PREFIX   := /opt/Lanxin-MRDVS

# 编译器
CXX      := g++

# 源码文件
SRC      := application_obstacle.cpp

# ===== 2. 编译选项 =====
# -std=c++11: 支持 nullptr, auto, thread 等
# -O2: 开启二级优化
# -Wall: 开启所有警告
CXXFLAGS := -std=c++11 -O2 -Wall

# 头文件包含路径
INCLUDES := -I$(PREFIX)/include -I.

# ===== 3. 链接选项 =====
# -L: 库文件搜索路径
# -l: 链接的具体库名 (LxCameraApi)
# -lpthread: 链接 POSIX 线程库 (std::thread 依赖)
# -Wl,-rpath: 指定程序运行时去哪里找 .so 共享库，避免手动设置 LD_LIBRARY_PATH
LDFLAGS  := -L$(PREFIX)/lib -Wl,-rpath,$(PREFIX)/lib
LIBS     := -lLxCameraApi -lpthread

# ===== 4. 编译规则 =====

# 默认目标
all: $(TARGET)

# 生成目标程序
$(TARGET): $(SRC)
	@echo "正在编译 $(SRC)..."
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(SRC) -o $(TARGET) $(LDFLAGS) $(LIBS)
	@echo "编译完成！可执行文件为: ./${TARGET}"

# 清理生成的文件
clean:
	rm -f $(TARGET)
	@echo "清理完成。"

.PHONY: all clean