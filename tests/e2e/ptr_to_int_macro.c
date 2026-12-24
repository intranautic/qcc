#if defined(__PTRDIFF_TYPE__)
#define INT_TO_PTR(x) ((void *)(__PTRDIFF_TYPE__)(x))
#else
#define INT_TO_PTR(x) ((void *)&((char *)0)[x])
#endif

static void *const ptr_value = INT_TO_PTR(7);

int main(void) {
  return (long)ptr_value == 7 ? 0 : 1;
}
