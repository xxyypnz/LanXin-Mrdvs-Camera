# ===== 基本变量 =====
APP     := main
TARGET  := ver-C++
PREFIX  := /opt/Lanxin-MRDVS

SRC     := $(APP).cpp
OBJDIR  := obj
BINDIR  := bin
OBJ     := $(OBJDIR)/$(APP).o
BIN     := $(BINDIR)/$(TARGET)

CXX     := g++

# 获取 pkg-config 信息 (修正语法)
PKGS     := libjpeg opencv4
PKG_CFLAGS := $(shell pkg-config --cflags $(PKGS))
PKG_LIBS   := $(shell pkg-config --libs $(PKGS))

# 编译参数
CXXFLAGS := -std=c++17 -g -Og \
            -I./ \
            -I$(PREFIX)/include \
            $(PKG_CFLAGS)

# 链接参数 (注意顺序：先自定义库，后系统库，末尾加 -lpthread)
LIBS := -L$(PREFIX)/lib \
        -lLxCameraApi \
        $(PKG_LIBS) \
        -lpng \
        -ljpeg \
        -lpthread \
        -Wl,-rpath=$(PREFIX)/lib  # 添加运行时搜索路径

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