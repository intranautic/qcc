#include "qcc/charlit.h"

#include <stdint.h>
#include <string.h>

static int hex_digit(unsigned char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

int char_literal_eval(const char *spelling, int64_t *out) {
  const char *s = spelling;
  size_t i = 0, n, count = 0;
  int wide = 0;
  uint64_t value = 0;

  if (!s || !out)
    return -1;
  n = strlen(s);
  if (n > 0 && s[0] == 'L') {
    wide = 1;
    i = 1;
  }
  if (i >= n || s[i] != '\'')
    return -1;
  i++;
  if (i < n && s[i] == '\'')
    return -1;
  while (i < n && s[i] != '\'') {
    unsigned long ch;
    if (s[i] == '\\') {
      i++;
      if (i >= n)
        return -1;
      switch (s[i]) {
      case 'n': ch = '\n'; break;
      case 't': ch = '\t'; break;
      case 'r': ch = '\r'; break;
      case 'v': ch = '\v'; break;
      case 'f': ch = '\f'; break;
      case 'a': ch = '\a'; break;
      case 'b': ch = '\b'; break;
      case '\\': ch = '\\'; break;
      case '\'': ch = '\''; break;
      case '"': ch = '"'; break;
      case '?': ch = '?'; break;
      case 'x': {
        int digit;
        int any = 0;
        i++;
        ch = 0;
        while (i < n && (digit = hex_digit((unsigned char)s[i])) >= 0) {
          ch = (ch << 4) | (unsigned long)digit;
          any = 1;
          i++;
        }
        if (!any)
          return -1;
        i--; /* outer loop advances past the escape */
        break;
      }
      default:
        if (s[i] >= '0' && s[i] <= '7') {
          int k = 0;
          ch = 0;
          while (i < n && k < 3 && s[i] >= '0' && s[i] <= '7') {
            ch = ch * 8 + (unsigned long)(s[i] - '0');
            i++;
            k++;
          }
          i--;
        } else {
          return -1;
        }
        break;
      }
    } else {
      ch = (unsigned char)s[i];
    }
    if (!wide && count == 0 && ch > 127)
      ch = (unsigned long)(long)(signed char)(unsigned char)ch;
    value = (value << 8) | (ch & 0xffu);
    count++;
    i++;
  }
  if (i >= n || s[i] != '\'' || s[i + 1] != '\0')
    return -1;
  if (count == 0)
    return -1;
  *out = (int64_t)value;
  return 0;
}
