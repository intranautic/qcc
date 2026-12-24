static int nested_case(int x) {
  switch (x) {
  case 1: {
    return 10;
  case 2:
    return 20;
  }
  default:
    return 30;
  }
}

int main(void) {
  if (nested_case(1) != 10)
    return 1;
  if (nested_case(2) != 20)
    return 2;
  if (nested_case(9) != 30)
    return 3;
  return 0;
}
