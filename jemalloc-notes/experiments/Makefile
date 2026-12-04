# 第 8-10 章实验：一条命令跑完
#
#   make            # 编译全部 C 实验
#   make run-all    # 按章节顺序跑一遍（部分实验会吃几 GB 内存）
#   make clean
#
# 注意：e15 必须用 -O0 编译，否则 100 万次 malloc/free 会被优化掉。

CC      ?= cc
CFLAGS  ?= -O0 -g -Wall -Wextra
LDLIBS  ?= -lpthread

BINS := e01_mmap_rss e02_cow_pss e03_brk_vs_mmap e04_fault_counts e05_page_tables \
        e06_thp_faults e07_madv_free_dontneed e08_buddyinfo e10_userspace_slab \
        e11_trim e12_arena e13_zero_copy e14_maps_vma e15_syscall_cost \
        e16_vma_explode e17_fault_cost

all: $(BINS)

%: %.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

run-all: all
	@echo "== 第 8 章 =="
	./e01_mmap_rss
	./e02_cow_pss
	./e14_maps_vma | tail -2
	./e16_vma_explode
	./e06_thp_faults
	./e07_madv_free_dontneed
	./e15_syscall_cost
	./e17_fault_cost
	@echo "== 第 9 章 =="
	./e08_buddyinfo
	bash e09_slab_churn.sh
	@echo "== 第 10 章 =="
	./e10_userspace_slab
	./e11_trim
	./e12_arena 8 0
	./e12_arena 8 1

clean:
	rm -f $(BINS)

.PHONY: all run-all clean