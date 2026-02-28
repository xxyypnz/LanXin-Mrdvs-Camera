# ===== 基本变量 =====
APP     := main
TARGET  := ver-hv
PREFIX  := /opt/Lanxin-MRDVS
# 如果 libhv 安装在其他位置，请修改此处，例如 /usr/local 或你的第三方库目录
HV_PREFIX := /usr/local

SRC     := $(APP).cpp
OBJDIR  := obj
BINDIR  := bin
OBJ     := $(OBJDIR)/$(APP).o
BIN     := $(BINDIR)/$(TARGET)

CXX     := g++

# 获取 pkg-config 信息
PKGS       := libjpeg opencv4
PKG_CFLAGS := $(shell pkg-config --cflags $(PKGS))
PKG_LIBS   := $(shell pkg-config --libs $(PKGS))

# 编译参数
# 添加了 libhv 的头文件路径 (通常 libhv 的头文件在 include/hv 下)
CXXFLAGS := -std=c++17 -g -Og \
            -I./ \
            -I$(PREFIX)/include \
            -I$(HV_PREFIX)/include/hv \
            $(PKG_CFLAGS)

# 链接参数
# 1. 添加了 -lhv
# 2. 这里的 -Wl,-rpath 确保了运行时能找到 LxCamera 和 libhv 的动态库
LIBS := -L$(PREFIX)/lib \
        -L$(HV_PREFIX)/lib \
        -lLxCameraApi \
        -lhv \
        $(PKG_LIBS) \
        -lpng \
        -ljpeg \
        -lpthread \
        -Wl,-rpath=$(PREFIX)/lib:$(HV_PREFIX)/lib

# ===== 默认目标 =====
all: $(BIN)

# ===== 生成可执行文件 =====
$(BIN): $(OBJ)
	@mkdir -p $(BINDIR)
	$(CXX) $(OBJ) -o $@ $(LIBS)

# ===== 生成目标文件 =====
$(OBJ): $(SRC)
	@mkdir -p $(OBJDIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# ===== 清理 =====
clean:
	rm -rf $(OBJDIR) $(BINDIR)

.PHONY: all clean