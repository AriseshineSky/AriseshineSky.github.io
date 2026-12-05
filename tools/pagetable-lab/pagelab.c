// pagelab —— 从用户态观察页表：pagemap / smaps / VmPTE
// 编译：gcc -O1 -Wall -o pagelab pagelab.c
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#define PAGE 4096UL

/* ---- /proc/self/pagemap 项解码 ------------------------------------- */
struct pm {
  uint64_t raw;
  int present, swapped, file, exclusive, uffd_wp, softdirty;
  uint64_t pfn;
};

static int read_pagemap(int fd, const void *addr, struct pm *out) {
  uint64_t e = 0;
  off_t off = (off_t)(((uintptr_t)addr >> 12) * 8);
  if (pread(fd, &e, 8, off) != 8) return -1;
  out->raw       = e;
  out->present   = (e >> 63) & 1;
  out->swapped   = (e >> 62) & 1;
  out->file      = (e >> 61) & 1;
  out->exclusive = (e >> 60) & 1;
  out->uffd_wp   = (e >> 59) & 1;
  out->softdirty = (e >> 55) & 1;
  out->pfn       = e & ((1ULL << 55) - 1);
  return 0;
}

static long proc_kb(const char *path, const char *key) {
  FILE *f = fopen(path, "r");
  char line[512];
  long v = -1;
  if (!f) return -1;
  while (fgets(line, sizeof line, f))
    if (!strncmp(line, key, strlen(key))) { sscanf(line + strlen(key), "%ld", &v); break; }
  fclose(f);
  return v;
}

static long minflt(void) { struct rusage ru; getrusage(RUSAGE_SELF, &ru); return ru.ru_minflt; }

/* ---- 子命令 -------------------------------------------------------- */

/* present [pages] [touch]：映射 pages 页，只碰前 touch 页，逐页看 pagemap */
static int cmd_present(int argc, char **argv) {
  size_t pages = argc > 2 ? strtoul(argv[2], 0, 0) : 8;
  size_t touch = argc > 3 ? strtoul(argv[3], 0, 0) : pages / 2;
  char *base = mmap(NULL, pages * PAGE, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) { perror("mmap"); return 1; }
  for (size_t i = 0; i < touch; i++) base[i * PAGE] = 1;

  int fd = open("/proc/self/pagemap", O_RDONLY);
  if (fd < 0) { perror("pagemap"); return 1; }

  printf("映射 %zu 页，碰了前 %zu 页\n", pages, touch);
  printf("%-4s %-18s %-8s %-8s %-7s %-9s %-6s\n",
         "页", "虚拟地址", "present", "swapped", "file", "softdirty", "pfn");
  size_t present = 0;
  for (size_t i = 0; i < pages; i++) {
    struct pm p;
    if (read_pagemap(fd, base + i * PAGE, &p)) { perror("pread"); return 1; }
    present += p.present;
    printf("%-4zu %-18p %-8d %-8d %-7d %-9d %-6llx\n", i, (void *)(base + i * PAGE),
           p.present, p.swapped, p.file, p.softdirty, (unsigned long long)p.pfn);
  }
  printf("\npresent 页数 %zu / %zu；VmPTE=%ld kB，VmRSS=%ld kB\n", present, pages,
         proc_kb("/proc/self/status", "VmPTE:"), proc_kb("/proc/self/status", "VmRSS:"));
  printf("提示：pfn 恒为 0 说明当前用户没有 CAP_SYS_ADMIN（内核从 4.0 起对非特权清零）\n");
  return 0;
}

/* decode <地址>：把一个 pagemap 项按位摊开 */
static int cmd_decode(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "用法: pagelab decode 0x7ffd00000000\n"); return 2; }
  uintptr_t a = strtoull(argv[2], 0, 0);
  int fd = open("/proc/self/pagemap", O_RDONLY);
  struct pm p;
  printf("地址 %p（页号 %#lx）的 pagemap 项：\n", (void *)a, (unsigned long)(a >> 12));
  if (read_pagemap(fd, (void *)a, &p)) { perror("pread"); return 1; }
  printf("  raw        = 0x%016llx\n", (unsigned long long)p.raw);
  printf("  bit63  present    = %d\n", p.present);
  printf("  bit62  swapped    = %d\n", p.swapped);
  printf("  bit61  file/shared= %d\n", p.file);
  printf("  bit60  exclusive  = %d\n", p.exclusive);
  printf("  bit59  uffd-wp    = %d\n", p.uffd_wp);
  printf("  bit55  soft-dirty = %d\n", p.softdirty);
  printf("  PFN                = 0x%llx\n", (unsigned long long)p.pfn);
  printf("注意：这是内核为了让用户态观测而映射出来的位，不是 PTE 本身；\n"
         "      PTE 的 present/RW/US/A/D/NX 只有内核态（或 kcore）才看得到。\n");
  return 0;
}

/* vma：打印自己几个 VMA 的映射粒度与标志 */
static int cmd_vma(void) {
  char *anon = mmap(NULL, 4UL << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  madvise(anon, 4UL << 20, MADV_HUGEPAGE);
  memset(anon, 1, 4UL << 20);
  char *small = mmap(NULL, 64UL << 10, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  memset(small, 1, 64UL << 10);
  int lfd = open("/bin/ls", O_RDONLY);
  char *file = mmap(NULL, 64UL << 10, PROT_READ, MAP_PRIVATE, lfd, 0);

  FILE *f = fopen("/proc/self/smaps", "r");
  char line[512], mmu[32] = "", ahp[32] = "", rss[32] = "", fl[256] = "";
  const char *label = NULL;
  uintptr_t lo = 0, hi = 0;
  printf("%-28s %-12s %-14s %-10s %s\n", "VMA", "MMUPageSize", "AnonHugePages", "Rss", "VmFlags");
  while (fgets(line, sizeof line, f)) {
    if (sscanf(line, "%lx-%lx", &lo, &hi) == 2) {
      if (label) printf("%-28s %-12s %-14s %-10s %s\n", label, mmu, ahp, rss, fl);
      label = ((void *)lo == anon) ? "4MB anon (MADV_HUGEPAGE)"
            : ((void *)lo == small) ? "64KB anon (plain)"
            : ((void *)lo == file) ? "/bin/ls (file, ro)" : NULL;
      mmu[0] = ahp[0] = rss[0] = fl[0] = 0;
      continue;
    }
    if (!label) continue;
    if (!strncmp(line, "MMUPageSize:", 12))        sscanf(line + 12, " %31[^\n]", mmu);
    else if (!strncmp(line, "AnonHugePages:", 14)) sscanf(line + 14, " %31[^\n]", ahp);
    else if (!strncmp(line, "Rss:", 4))            sscanf(line + 4, " %31[^\n]", rss);
    else if (!strncmp(line, "VmFlags:", 8)) {
      line[strcspn(line, "\n")] = 0;
      snprintf(fl, sizeof fl, "%.200s", line + 8);
    }
  }
  if (label) printf("%-28s %-12s %-14s %-10s %s\n", label, mmu, ahp, rss, fl);
  fclose(f);
  close(lfd);
  printf("\nMMUPageSize 2 MB = PMD 级映射的大页；4 kB + AnonHugePages 非零 = PTE 级映射的大 folio（6.18 的 mTHP）。\n");
  return 0;
}

/* thp [MB]：4K 页 vs 大页的缺页次数与页表开销 */
static int cmd_thp(int argc, char **argv) {
  size_t mb = argc > 2 ? strtoul(argv[2], 0, 0) : 256;
  for (int huge = 0; huge < 2; huge++) {
    size_t total = mb << 20;
    char *raw = mmap(NULL, total + (2UL << 20), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    char *base = (char *)(((uintptr_t)raw + (2UL << 20) - 1) & ~((2UL << 20) - 1));
    madvise(base, total, huge ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
    long f0 = minflt();
    for (size_t off = 0; off < total; off += PAGE) base[off] = 1;
    long faults = minflt() - f0;
    printf("%-5s %4zu MB: minor faults=%-8ld VmPTE=%5ld kB  AnonHugePages=%ld kB\n",
           huge ? "大页" : "4K页", mb, faults,
           proc_kb("/proc/self/status", "VmPTE:"),
           proc_kb("/proc/self/smaps_rollup", "AnonHugePages:"));
    munmap(raw, total + (2UL << 20));
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr,
            "用法:\n"
            "  pagelab present [页数] [触碰页数]   逐页看 pagemap 的 present/PFN\n"
            "  pagelab decode <地址>               把一个 pagemap 项按位摊开\n"
            "  pagelab vma                         看自己 VMA 的 MMUPageSize/大页\n"
            "  pagelab thp [MB]                    4K 页 vs 大页的缺页与 VmPTE\n");
    return 2;
  }
  if (!strcmp(argv[1], "present")) return cmd_present(argc, argv);
  if (!strcmp(argv[1], "decode"))  return cmd_decode(argc, argv);
  if (!strcmp(argv[1], "vma"))     return cmd_vma();
  if (!strcmp(argv[1], "thp"))     return cmd_thp(argc, argv);
  fprintf(stderr, "未知子命令: %s\n", argv[1]);
  return 2;
}
