#ifndef VL_TEST_H
#define VL_TEST_H
#include <stdio.h>
#include <stdlib.h>
static int vl_failures = 0;
#define CHECK(cond) do { if (!(cond)) { vl_failures++; \
  fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define VL_DONE() do { if (vl_failures) { fprintf(stderr, "%d failure(s)\n", vl_failures); return 1; } \
  printf("[OK] %s\n", __FILE__); return 0; } while (0)
#endif
