AC_DEFUN([SING_ENABLE_NATIVE_COMPILER],
[
  AC_ARG_ENABLE([native-compiler],
    [AS_HELP_STRING([--enable-native-compiler],
      [install the experimental native C++ library compiler])],
    [ENABLE_NATIVE_COMPILER="$enableval"],
    [ENABLE_NATIVE_COMPILER=no])

  AS_CASE(["x$ENABLE_NATIVE_COMPILER"],
    [xyes|xno], [],
    [AC_MSG_ERROR([--enable-native-compiler accepts only yes or no])])

  AC_MSG_CHECKING([whether to install the native C++ library compiler])
  AC_MSG_RESULT([$ENABLE_NATIVE_COMPILER])

  if test "x$ENABLE_NATIVE_COMPILER" = xyes; then
    AC_DEFINE([HAVE_NATIVE_COMPILER], [1],
      [Define when the native C++ library compiler is enabled])
  fi
  AM_CONDITIONAL([ENABLE_NATIVE_COMPILER],
    [test "x$ENABLE_NATIVE_COMPILER" = xyes])
])
