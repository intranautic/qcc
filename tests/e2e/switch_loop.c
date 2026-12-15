int main(void) {
  int count = 0;
  for (int i = 0; i < 9; i++) {
    switch (i % 3) {
    case 0: continue;
    case 1: count += 2; break;
    default: count += 4;
    }
    count++;
  }
  return count != 24;
}
