int g;

int diamond(int x) {
  int y;
  if (x > 0)
    y = x * 2;
  else
    y = x - 5;
  return y;
}

int loop_sum(int n) {
  int s = 0;
  for (int i = 0; i < n; i++)
    s += i + 1;
  return s;
}

int add_to_sink(int *p) {
  *p += 3;
  g += *p;
  return *p;
}

int escaped(int v) {
  int x = v;
  int *p = &x;
  *p = *p * 2 + 1;
  return x;
}

int main(void) {
  int s = 0;
  for (int i = -2; i < 5; i++)
    s += diamond(i) + loop_sum(i + 2);
  int x = 7;
  add_to_sink(&x);
  s += x + escaped(4) + g;
  return s % 200;
}
