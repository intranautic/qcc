#include <stdio.h>
struct Pair { int a; long b; };
int shared = 5;
int tentative;
static int hidden = 10;
static int helper(int x) { return x * 3; }
int bump(int x) { shared += x; tentative += helper(x); return shared + tentative; }
int get_hidden(void) { return hidden; }
struct Pair make_pair(int a, long b) { struct Pair p = {a, b}; return p; }
long use_pair(struct Pair p) { return p.a + p.b; }
static int op_impl(int x) { return x + 100; }
int (*op_fn)(int) = op_impl;
