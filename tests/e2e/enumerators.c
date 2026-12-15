enum State { START = 2, STEP, DONE = 8 };

int main(void) {
  int state = START;
  int count = 0;
  while (state != DONE) {
    switch (state) {
    case 2: state = STEP; break;
    case 3: state = DONE; break;
    default: return 1;
    }
    count++;
  }
  return count != 2;
}
