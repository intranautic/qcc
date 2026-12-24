static const unsigned char magic[] = {1, 2, 3, 4};

int main(void) {
  unsigned char header[sizeof(magic) + 4];
  int i;
  for (i = 0; i < (int)sizeof(header); i++)
    header[i] = (unsigned char)i;
  if (sizeof(header) != 8)
    return 1;
  return header[7] == 7 ? 0 : 2;
}
