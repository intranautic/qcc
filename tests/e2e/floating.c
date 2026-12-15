#include <stdio.h>

double g = 1.5;
float gf = 2.5f;
double ga[] = {1.0, 2.5, 4.0};

static double lerp(double a, double b, double t) {
  return a + (b - a) * t;
}

static float scale(float x) {
  return x * 2.0f - 0.5f;
}

int main(void) {
  double d = 1.5 + 2.25;
  float f = 2.0f / 4.0f;
  int i = (int)(d * 2.0);
  unsigned int u = (unsigned int)4.75;
  double back = (double)u + (double)i;
  d /= 2.0;
  d += 1;
  f *= 3.0f;
  f++;
  int cmp = (d > 2.0) + (f == 2.0f) + (i != 7);
  double t = d < 4.0 ? d : (double)f;
  if (d < 4.0 && f > 1.5f)
    printf("branch %d\n", cmp);
  printf("%.2f %.2f %d %u %.2f %.2f %.1f %.1f %.1f\n",
    lerp(1.0, 3.0, 0.25), (double)scale(f), i, u, back, t,
    g, (double)gf, ga[2]);
  {
    float fv = 1.25f;
    printf("var %.2f %.2f\n", fv, fv + 0.5f);
  }
  return 0;
}
