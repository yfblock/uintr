# Intel UINTR 项目构建文件
# 简洁版本 - 只包含核心功能

# 内核模块构建
obj-m += uintr_test_mod.o uintr_v5_mod.o

KDIR ?= /lib/modules/$(shell uname -r)/build

# 默认目标：构建所有程序
all: modules programs

# 构建内核模块
modules:
	make -C $(KDIR) M=$(PWD) modules

# 构建用户态程序
programs: check_uintr_support uintr_user_test comprehensive_uintr_test

check_uintr_support: check_uintr_support.c
	gcc -O2 -Wall -o check_uintr_support check_uintr_support.c

uintr_user_test: uintr_user_test.c
	gcc -O2 -Wall -o uintr_user_test uintr_user_test.c

comprehensive_uintr_test: comprehensive_uintr_test.c
	gcc -O2 -Wall -pthread -o comprehensive_uintr_test comprehensive_uintr_test.c

# 运行完整测试
test: all
	@echo "=== 检查UINTR硬件支持 ==="
	./check_uintr_support
	@echo ""
	@echo "=== 加载内核模块 ==="
	@sudo rmmod uintr_test_mod 2>/dev/null || true
	@sudo insmod uintr_test_mod.ko
	@echo ""
	@echo "=== 运行基础指令测试 ==="
	./uintr_user_test
	@echo ""
	@echo "=== 运行性能测试 ==="
	./comprehensive_uintr_test
	@echo ""
	@echo "=== 卸载内核模块 ==="
	@sudo rmmod uintr_test_mod

# 生成性能图表
charts: comprehensive_uintr_test
	./comprehensive_uintr_test
	python3 create_clean_charts.py

# 安装内核模块
install:
	sudo insmod uintr_test_mod.ko

# 卸载内核模块
uninstall:
	sudo rmmod uintr_test_mod 2>/dev/null || true
	sudo rmmod uintr_v5_mod 2>/dev/null || true

# 清理构建产物
clean:
	make -C $(KDIR) M=$(PWD) clean
	rm -f check_uintr_support uintr_user_test comprehensive_uintr_test
	rm -f *.csv *.png

.PHONY: all modules programs test charts install uninstall clean