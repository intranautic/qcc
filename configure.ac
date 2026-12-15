AC_PREREQ([2.69])
AC_INIT([qcc], [0.1.0])
AC_CONFIG_SRCDIR([src/main.c])
AC_CONFIG_AUX_DIR([build-aux])
AM_INIT_AUTOMAKE([foreign subdir-objects])
AM_MAINTAINER_MODE([disable])
AC_PROG_CC
AC_PROG_RANLIB
AC_PROG_INSTALL
AC_PATH_PROG([PYTHON3], [python3], [python3])

AC_ARG_WITH([qbe],
  [AS_HELP_STRING([--with-qbe=auto|system|bundled],
    [use qbe from PATH or build a private copy if missing (default auto)])],
  [], [with_qbe=auto])
AS_CASE([$with_qbe], [auto|system|bundled], [],
  [AC_MSG_ERROR([expected --with-qbe=auto, system or bundled])])
AS_IF([test "$with_qbe" != bundled], [
  AC_CHECK_PROG([HAVE_QBE], [qbe], [yes], [no])
  AS_IF([test "$HAVE_QBE" = yes], [with_qbe=system],
    [test "$with_qbe" = system], [AC_MSG_ERROR([qbe missing from PATH])],
    [with_qbe=bundled])
])
AS_IF([test "$with_qbe" = bundled], [
  AC_CHECK_PROGS([FETCH], [curl wget])
  AC_CHECK_PROGS([HASH], [sha256sum shasum])
  AC_CHECK_PROG([HAVE_XZ], [xz], [yes])
  AS_IF([test -z "$FETCH" || test -z "$HASH" || test -z "$HAVE_XZ"],
    [AC_MSG_ERROR([building QBE requires curl or wget, sha256sum or shasum, and xz])])
])
AM_CONDITIONAL([BUNDLED_QBE], [test "$with_qbe" = bundled])
AC_MSG_NOTICE([QBE backend: $with_qbe])
AC_CONFIG_FILES([GNUmakefile])
AC_OUTPUT
