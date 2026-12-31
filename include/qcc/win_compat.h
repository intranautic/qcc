#ifndef QCC_WIN_COMPAT_H
#define QCC_WIN_COMPAT_H

#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>

#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef _MODE_T_DEFINED
typedef unsigned int mode_t;
#define _MODE_T_DEFINED
#endif
#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & _S_IFMT) == _S_IFREG)
#endif
#ifndef fileno
#define fileno _fileno
#endif
#ifndef isatty
#define isatty _isatty
#endif
#ifndef close
#define close _close
#endif
#ifndef unlink
#define unlink _unlink
#endif
#endif

#endif
