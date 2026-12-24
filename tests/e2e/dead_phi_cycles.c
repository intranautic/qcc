/* Regression: dead loop-carried SSA phi cycles must be eliminated before
 * QBE register allocation, otherwise a loop header can exceed QBE's
 * 64-move parallel-move limit and trigger rega's dying assertion. */
int main(void) {
  int live = 0;
  int a0 = 0, a1 = 0, a2 = 0, a3 = 0, a4 = 0, a5 = 0, a6 = 0, a7 = 0;
  int a8 = 0, a9 = 0, a10 = 0, a11 = 0, a12 = 0, a13 = 0, a14 = 0, a15 = 0;
  int a16 = 0, a17 = 0, a18 = 0, a19 = 0, a20 = 0, a21 = 0, a22 = 0, a23 = 0;
  int a24 = 0, a25 = 0, a26 = 0, a27 = 0, a28 = 0, a29 = 0, a30 = 0, a31 = 0;
  int a32 = 0, a33 = 0, a34 = 0, a35 = 0, a36 = 0, a37 = 0, a38 = 0, a39 = 0;
  int a40 = 0, a41 = 0, a42 = 0, a43 = 0, a44 = 0, a45 = 0, a46 = 0, a47 = 0;
  int a48 = 0, a49 = 0, a50 = 0, a51 = 0, a52 = 0, a53 = 0, a54 = 0, a55 = 0;
  int a56 = 0, a57 = 0, a58 = 0, a59 = 0, a60 = 0, a61 = 0, a62 = 0, a63 = 0;
  int a64 = 0, a65 = 0, a66 = 0;
  int i, j;
  for (i = 0; i < 2; i++) {
    for (j = 0; j < 2; j++) {
      live = live + j;
      a0 = a0 + j; a1 = a1 + j; a2 = a2 + j; a3 = a3 + j;
      a4 = a4 + j; a5 = a5 + j; a6 = a6 + j; a7 = a7 + j;
      a8 = a8 + j; a9 = a9 + j; a10 = a10 + j; a11 = a11 + j;
      a12 = a12 + j; a13 = a13 + j; a14 = a14 + j; a15 = a15 + j;
      a16 = a16 + j; a17 = a17 + j; a18 = a18 + j; a19 = a19 + j;
      a20 = a20 + j; a21 = a21 + j; a22 = a22 + j; a23 = a23 + j;
      a24 = a24 + j; a25 = a25 + j; a26 = a26 + j; a27 = a27 + j;
      a28 = a28 + j; a29 = a29 + j; a30 = a30 + j; a31 = a31 + j;
      a32 = a32 + j; a33 = a33 + j; a34 = a34 + j; a35 = a35 + j;
      a36 = a36 + j; a37 = a37 + j; a38 = a38 + j; a39 = a39 + j;
      a40 = a40 + j; a41 = a41 + j; a42 = a42 + j; a43 = a43 + j;
      a44 = a44 + j; a45 = a45 + j; a46 = a46 + j; a47 = a47 + j;
      a48 = a48 + j; a49 = a49 + j; a50 = a50 + j; a51 = a51 + j;
      a52 = a52 + j; a53 = a53 + j; a54 = a54 + j; a55 = a55 + j;
      a56 = a56 + j; a57 = a57 + j; a58 = a58 + j; a59 = a59 + j;
      a60 = a60 + j; a61 = a61 + j; a62 = a62 + j; a63 = a63 + j;
      a64 = a64 + j; a65 = a65 + j; a66 = a66 + j;
    }
  }
  return (i == 2 && live == 2) ? 0 : 1;
}
