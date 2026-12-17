#pragma once
#include <stdlib.h>
#define MALLOC_CAP_DMA 0
static inline void *heap_caps_malloc(size_t n, int c) { (void)c; return malloc(n); }
static inline void *heap_caps_calloc(size_t n, size_t m, int c) { (void)c; return calloc(n, m); }
