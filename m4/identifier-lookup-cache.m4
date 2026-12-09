AC_DEFUN([SING_ENABLE_IDENTIFIER_LOOKUP_CACHE],
[
  AC_ARG_ENABLE([identifier-lookup-cache],
    [AS_HELP_STRING([--enable-identifier-lookup-cache],
      [enable the identifier lookup hash cache])],
    [ENABLE_IDENTIFIER_LOOKUP_CACHE="$enableval"],
    [ENABLE_IDENTIFIER_LOOKUP_CACHE=no])

  AS_CASE(["x$ENABLE_IDENTIFIER_LOOKUP_CACHE"],
    [xyes|xno], [],
    [AC_MSG_ERROR([--enable-identifier-lookup-cache accepts only yes or no])])

  AC_MSG_CHECKING([whether to enable the identifier lookup hash cache])
  AC_MSG_RESULT([$ENABLE_IDENTIFIER_LOOKUP_CACHE])

  if test "x$ENABLE_IDENTIFIER_LOOKUP_CACHE" = xyes; then
    AC_DEFINE([HAVE_IDENTIFIER_LOOKUP_CACHE], [1],
      [Define when the identifier lookup hash cache is enabled])
  fi
  AM_CONDITIONAL([ENABLE_IDENTIFIER_LOOKUP_CACHE],
    [test "x$ENABLE_IDENTIFIER_LOOKUP_CACHE" = xyes])
])
