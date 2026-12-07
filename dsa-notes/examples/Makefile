# dsa-notes/examples —— 所有示例代码
#
#   make            # 编译全部章节
#   make test       # 编译并依次运行，全部断言通过则打印 ALL PASSED
#   make ch03_list  # 只编译并运行某一章
#   make clean
#
# 每个 .c 都是自包含的（只依赖 ds.h 与标准库），故意不拆成多文件：
# 读者把单个文件复制到 LeetCode / 本地就能跑。

CC      ?= cc
CFLAGS  ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS ?=

SRCS := $(wildcard ch*.c)
BINS := $(SRCS:.c=)

all: $(BINS)

%: %.c ds.h
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

test: $(BINS)
	@set -e; for b in $(BINS); do printf '==> %s\n' "$$b"; ./$$b; done
	@echo "ALL PASSED"

clean:
	rm -f $(BINS)

.PHONY: all test clean