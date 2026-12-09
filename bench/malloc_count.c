#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Atomic long g_count = 0;
static _Atomic long long g_bytes = 0;
static _Atomic long g_active = 0;
static _Atomic long long g_active_bytes = 0;
static _Atomic long g_peak_active = 0;

static void *(*real_malloc)(size_t) = NULL;
static void (*real_free)(void *) = NULL;
static void *(*real_calloc)(size_t, size_t) = NULL;
static void *(*real_realloc)(void *, size_t) = NULL;

static void init(void) {
  if (real_malloc == NULL) {
    real_malloc = dlsym(RTLD_NEXT, "malloc");
    real_free = dlsym(RTLD_NEXT, "free");
    real_calloc = dlsym(RTLD_NEXT, "calloc");
    real_realloc = dlsym(RTLD_NEXT, "realloc");
  }
}

static void track_alloc(size_t size) {
  long active = atomic_fetch_add(&g_active, 1) + 1;
  long long active_bytes =
      atomic_fetch_add(&g_active_bytes, (long long)size) + (long long)size;
  long peak = atomic_load(&g_peak_active);
  while (active > peak &&
         !atomic_compare_exchange_weak(&g_peak_active, &peak, active)) {
  }
  atomic_fetch_add(&g_count, 1);
  atomic_fetch_add(&g_bytes, (long long)size);
  (void)active_bytes;
}

void *malloc(size_t size) {
  init();
  void *ptr = real_malloc(size);
  if (ptr != NULL) {
    track_alloc(size);
  }
  return ptr;
}

void *calloc(size_t nmemb, size_t size) {
  init();
  void *ptr = real_calloc(nmemb, size);
  if (ptr != NULL) {
    track_alloc(nmemb * size);
  }
  return ptr;
}

void *realloc(void *ptr, size_t size) {
  init();
  if (ptr != NULL) {
    atomic_fetch_sub(&g_active, 1);
  }
  void *new_ptr = real_realloc(ptr, size);
  if (new_ptr != NULL) {
    track_alloc(size);
  }
  return new_ptr;
}

void free(void *ptr) {
  init();
  if (ptr != NULL) {
    atomic_fetch_sub(&g_active, 1);
  }
  real_free(ptr);
}

__attribute__((destructor)) static void report(void) {
  fprintf(stderr,
          "[malloc_count] allocations=%ld total_bytes=%lld peak_live=%ld\n",
          atomic_load(&g_count), atomic_load(&g_bytes),
          atomic_load(&g_peak_active));
}
