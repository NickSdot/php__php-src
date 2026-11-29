PHP_ARG_ENABLE([cli],
  [for CLI build],
  [AS_HELP_STRING([--disable-cli],
    [Disable building CLI version of PHP (this forces --without-pear)])],
  [yes],
  [no])

PHP_ARG_WITH([census-upload],
  [for an HTTPS endpoint for CLI Census submissions],
  [AS_HELP_STRING([--with-census-upload=URL],
    [Build CLI Census with the specified HTTPS endpoint])],
  [no],
  [no])

PHP_ARG_WITH([census-upload-ca-file],
  [for a fixed CA bundle for CLI Census submissions],
  [AS_HELP_STRING([--with-census-upload-ca-file=PATH],
    [Use the specified PEM bundle for Census instead of libcurl's default])],
  [no],
  [no])

AS_IF([test "$PHP_CENSUS_UPLOAD" = no && test "$PHP_CENSUS_UPLOAD_CA_FILE" != no],
  [AC_MSG_ERROR([--with-census-upload-ca-file requires --with-census-upload])])
AS_IF([test "$PHP_CLI" = no && test "$PHP_CENSUS_UPLOAD" != no],
  [AC_MSG_ERROR([--with-census-upload requires the CLI SAPI])])

dnl The embed SAPI requires the CLI sources for do_php_cli().
if test "$PHP_EMBED" != "no" -a "$PHP_CLI" = "no"; then
  AC_MSG_ERROR([--enable-embed requires the CLI SAPI, do not use --disable-cli with --enable-embed])
fi

if test "$PHP_CLI" != "no"; then
  AC_CHECK_FUNCS([setproctitle])

  AC_CHECK_HEADERS([sys/pstat.h])

  AC_CACHE_CHECK([for PS_STRINGS], [php_cv_var_PS_STRINGS],
    [AC_LINK_IFELSE([AC_LANG_PROGRAM([
      #include <machine/vmparam.h>
      #include <sys/exec.h>
    ],
    [
      PS_STRINGS->ps_nargvstr = 1;
      PS_STRINGS->ps_argvstr = "foo";
    ])],
    [php_cv_var_PS_STRINGS=yes],
    [php_cv_var_PS_STRINGS=no])])
  AS_VAR_IF([php_cv_var_PS_STRINGS], [yes],
    [AC_DEFINE([HAVE_PS_STRINGS], [], [Define if the PS_STRINGS exists.])])

  PHP_ADD_MAKEFILE_FRAGMENT([$abs_srcdir/sapi/cli/Makefile.frag])

  dnl Set filename.
  SAPI_CLI_PATH=sapi/cli/php

  dnl Select SAPI.
  PHP_SELECT_SAPI([cli],
    [program],
    [php_cli_main.c],
    [-DZEND_ENABLE_STATIC_TSRMLS_CACHE=1])

  dnl Everything except the main() entry point, so that the embed SAPI can link
  dnl the same objects into libphp for do_php_cli().
  PHP_ADD_SOURCES_X([sapi/cli],
    [php_cli.c php_http_parser.c php_cli_server.c ps_title.c php_cli_process_title.c php_cli_census.c
     php_cli_census_scan.c php_cli_census_ini.c php_cli_census_api.c php_cli_census_syntax.c
     php_cli_census_composer.c php_cli_census_state.c php_cli_census_transport.c php_cli_census_architecture.c
     php_cli_census_payload.c php_cli_census_catalogue.c],
    [-DZEND_ENABLE_STATIC_TSRMLS_CACHE=1],
    [PHP_CLI_SHARED_OBJS])
  PHP_CLI_OBJS="$PHP_CLI_OBJS $PHP_CLI_SHARED_OBJS"

  AS_IF([test "$PHP_CENSUS_UPLOAD" != no], [
    AS_CASE([$host_os], [darwin*|linux*], [],
      [AC_MSG_ERROR([Census HTTPS is available for macOS and Linux CLI builds])])
    AS_CASE([$PHP_CENSUS_UPLOAD], [*@<:@!A-Za-z0-9:/._~%+-@:>@*],
      [AC_MSG_ERROR([Invalid characters in the Census HTTPS endpoint])])
    AS_CASE([$PHP_CENSUS_UPLOAD], [https://?*], [],
      [AC_MSG_ERROR([--with-census-upload requires an HTTPS URL])])
    PKG_CHECK_MODULES([CENSUS_CURL], [libcurl >= 7.85.0])
    AC_DEFINE_UNQUOTED([PHP_CENSUS_HTTPS_ENDPOINT], ["$PHP_CENSUS_UPLOAD"],
      [Define to the fixed HTTPS endpoint for CLI Census submissions.])
    AS_IF([test "$PHP_CENSUS_UPLOAD_CA_FILE" != no], [
      AS_CASE([$PHP_CENSUS_UPLOAD_CA_FILE], [*@<:@!A-Za-z0-9/._~-@:>@*],
        [AC_MSG_ERROR([Invalid characters in the Census CA bundle path])])
      AS_CASE([$PHP_CENSUS_UPLOAD_CA_FILE], [/*], [],
        [AC_MSG_ERROR([The Census CA bundle path must be absolute])])
      AC_DEFINE_UNQUOTED([PHP_CENSUS_HTTPS_CA_FILE], ["$PHP_CENSUS_UPLOAD_CA_FILE"],
        [Define to the absolute CA bundle path used by CLI Census.])
    ])
    PHP_ADD_SOURCES_X([sapi/cli], [php_cli_census_https.c],
      [$CENSUS_CURL_CFLAGS -DZEND_ENABLE_STATIC_TSRMLS_CACHE=1], [PHP_CLI_OBJS])
  ], [CENSUS_CURL_LIBS=])
  PHP_SUBST([CENSUS_CURL_LIBS])

  AS_CASE([$host_alias],
    [*aix*], [
      AS_VAR_IF([php_sapi_module], [shared], [
        BUILD_CLI="echo '\#! .' > php.sym && echo >>php.sym && nm -BCpg \`echo \$(PHP_GLOBAL_OBJS) \$(PHP_BINARY_OBJS) \$(PHP_CLI_OBJS) | sed 's/\([A-Za-z0-9_]*\)\.lo/.libs\/\1.o/g'\` | \$(AWK) '{ if (((\$\$2 == \"T\") || (\$\$2 == \"D\") || (\$\$2 == \"B\")) && (substr(\$\$3,1,1) != \".\")) { print \$\$3 } }' | sort -u >> php.sym && \$(LIBTOOL) --tag=CC --mode=link \$(CC) -export-dynamic \$(CFLAGS_CLEAN) \$(EXTRA_CFLAGS) \$(EXTRA_LDFLAGS_PROGRAM) \$(LDFLAGS) -Wl,-brtl -Wl,-bE:php.sym \$(PHP_RPATHS) \$(PHP_GLOBAL_OBJS) \$(PHP_BINARY_OBJS) \$(PHP_CLI_OBJS) \$(EXTRA_LIBS) \$(ZEND_EXTRA_LIBS) \$(CENSUS_CURL_LIBS) -o \$(SAPI_CLI_PATH)"
      ], [
        BUILD_CLI="echo '\#! .' > php.sym && echo >>php.sym && nm -BCpg \`echo \$(PHP_GLOBAL_OBJS) \$(PHP_BINARY_OBJS) \$(PHP_CLI_OBJS) | sed 's/\([A-Za-z0-9_]*\)\.lo/\1.o/g'\` | \$(AWK) '{ if (((\$\$2 == \"T\") || (\$\$2 == \"D\") || (\$\$2 == \"B\")) && (substr(\$\$3,1,1) != \".\")) { print \$\$3 } }' | sort -u >> php.sym && \$(LIBTOOL) --tag=CC --mode=link \$(CC) -export-dynamic \$(CFLAGS_CLEAN) \$(EXTRA_CFLAGS) \$(EXTRA_LDFLAGS_PROGRAM) \$(LDFLAGS) -Wl,-brtl -Wl,-bE:php.sym \$(PHP_RPATHS) \$(PHP_GLOBAL_OBJS) \$(PHP_BINARY_OBJS) \$(PHP_CLI_OBJS) \$(EXTRA_LIBS) \$(ZEND_EXTRA_LIBS) \$(CENSUS_CURL_LIBS) -o \$(SAPI_CLI_PATH)"
      ])
    ],
    [*darwin*], [
      BUILD_CLI="\$(CC) \$(CFLAGS_CLEAN) \$(EXTRA_CFLAGS) \$(EXTRA_LDFLAGS_PROGRAM) \$(LDFLAGS) \$(NATIVE_RPATHS) \$(PHP_GLOBAL_OBJS:.lo=.o) \$(PHP_BINARY_OBJS:.lo=.o) \$(PHP_CLI_OBJS:.lo=.o) \$(PHP_FRAMEWORKS) \$(EXTRA_LIBS) \$(ZEND_EXTRA_LIBS) \$(CENSUS_CURL_LIBS) -o \$(SAPI_CLI_PATH)"
    ], [
      BUILD_CLI="\$(LIBTOOL) --tag=CC --mode=link \$(CC) -export-dynamic \$(CFLAGS_CLEAN) \$(EXTRA_CFLAGS) \$(EXTRA_LDFLAGS_PROGRAM) \$(LDFLAGS) \$(PHP_RPATHS) \$(PHP_GLOBAL_OBJS:.lo=.o) \$(PHP_BINARY_OBJS:.lo=.o) \$(PHP_CLI_OBJS:.lo=.o) \$(EXTRA_LIBS) \$(ZEND_EXTRA_LIBS) \$(CENSUS_CURL_LIBS) -o \$(SAPI_CLI_PATH)"
    ])

  dnl Set executable for tests.
  PHP_EXECUTABLE="\$(top_builddir)/\$(SAPI_CLI_PATH)"

  PHP_SUBST([PHP_EXECUTABLE])
  PHP_SUBST([SAPI_CLI_PATH])
  PHP_SUBST([BUILD_CLI])

  AC_CONFIG_FILES([sapi/cli/php.1])

  PHP_INSTALL_HEADERS([sapi/cli], [cli.h])
fi
