static int pressure(int a, int b, int c, int d) {
  int x0 = a + b;
  int x1 = c + d;
  int x2 = a - c;
  int x3 = b - d;
  int x4 = a * b;
  int x5 = c * d;
  int y0 = x0;
  int y1 = x1;
  int y2 = x2;
  int y3 = x3;
  int y4 = x4;
  int y5 = x5;
  int z = y0 + y1 + y2 + y3 + y4 + y5;
  y0 = z - y1;
  y1 = z - y2;
  return y0 + y1 + y2 + y3 + y4 + y5 + x0 - x1 + x2 - x3 + x4 - x5;
}

int main(void) {
  int s = 0;
  for (int i = 0; i < 20; i++)
    s += pressure(i, i + 3, i * 2, i - 5);
  return s % 251;
}
