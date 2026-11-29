/*
   +----------------------------------------------------------------------+
   | Copyright © The PHP Group and Contributors.                          |
   +----------------------------------------------------------------------+
   | This source file is subject to the Modified BSD License that is      |
   | bundled with this package in the file LICENSE, and is available      |
   | through the World Wide Web at <https://www.php.net/license/>.        |
   |                                                                      |
   | SPDX-License-Identifier: BSD-3-Clause                                |
   +----------------------------------------------------------------------+
*/

#include "php.h"
#include "cli.h"
#ifdef PHP_CENSUS_HTTPS_ENDPOINT
# include "php_cli_census.h"
#endif

int main(int argc, char *argv[])
{
#ifdef PHP_CENSUS_HTTPS_ENDPOINT
	return php_cli_with_census_remote(argc, argv, &php_cli_census_https);
#else
	return do_php_cli(argc, argv);
#endif
}
