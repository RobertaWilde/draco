#define _GNU_SOURCE
#include <dlfcn.h>
#include <execinfo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_TRACE 12
#define MAX_SITES 256

struct site {
  void *frames[MAX_TRACE];
  int nframes;
  long count;
  long long bytes;
};

static struct site sites[MAX_SITES];
static int num_sites = 0;

static void *(*real_malloc)(size_t) = NULL;
static void *(*real_calloc)(size_t, size_t) = NULL;

static void init(void) {
  if (real_malloc == NULL) {
    real_malloc = dlsym(RTLD_NEXT, "malloc");
    real_calloc = dlsym(RTLD_NEXT, "calloc");
  }
}

static void record(size_t size) {
  void *frames[MAX_TRACE];
  const int nframes = backtrace(frames, MAX_TRACE);
  for (int i = 0; i < num_sites; ++i) {
    if (sites[i].nframes == nframes &&
        memcmp(sites[i].frames, frames, sizeof(void *) * nframes) == 0) {
      sites[i].count++;
      sites[i].bytes += (long long)size;
      return;
    }
  }
  if (num_sites < MAX_SITES) {
    struct site *s = &sites[num_sites++];
    memcpy(s->frames, frames, sizeof(void *) * nframes);
    s->nframes = nframes;
    s->count = 1;
    s->bytes = (long long)size;
  }
}

void *malloc(size_t size) {
  init();
  void *ptr = real_malloc(size);
  if (ptr != NULL && size >= 64) {
    record(size);
  }
  return ptr;
}

void *calloc(size_t nmemb, size_t size) {
  init();
  void *ptr = real_calloc(nmemb, size);
  if (ptr != NULL && nmemb * size >= 64) {
    record(nmemb * size);
  }
  return ptr;
}

static int cmp_sites(const void *a, const void *b) {
  const struct site *sa = a;
  const struct site *sb = b;
  if (sb->count != sa->count) {
    return sb->count > sa->count ? 1 : -1;
  }
  return 0;
}

__attribute__((destructor)) static void report(void) {
  qsort(sites, num_sites, sizeof(struct site), cmp_sites);
  for (int i = 0; i < num_sites && i < 25; ++i) {
    fprintf(stderr, "SITE count=%ld bytes=%lld\n", sites[i].count,
            sites[i].bytes);
    backtrace_symbols_fd(sites[i].frames, sites[i].nframes, 2);
  }
}
