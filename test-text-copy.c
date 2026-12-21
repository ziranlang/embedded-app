#include "embedded.c"
#include <assert.h>
#include <stdio.h>

int main(void) {
  ZxRuntime source = {0}, destination = {0};
  const uint16_t units[] = {'a', 0, 0x00e9, 0xd83d, 0xde00, 0xd800};
  ZxValue original = zx_string(&source, units, sizeof units / sizeof *units);
  ZxValue copied = text_copy(&destination, original);
  assert(copied.type == ZX_STRING && copied.heap != original.heap);
  assert(copied.heap->length == sizeof units / sizeof *units);
  assert(!memcmp(copied.heap->text, units, sizeof units));
  ZxValue empty = text_copy(&destination, zx_string(&source, NULL, 0));
  assert(empty.type == ZX_STRING && empty.heap->length == 0);
  zx_dispose(&source);
  assert(!memcmp(copied.heap->text, units, sizeof units));
  zx_dispose(&destination);
  puts("PASS embedded message copy preserves UTF-16 and destination ownership");
  return 0;
}
