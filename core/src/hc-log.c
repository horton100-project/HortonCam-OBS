/*
 * Horton Cam mag – naplózás
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "hc-platform.h"

#include <stdarg.h>
#include <stdio.h>

static hc_log_fn log_fn;

void hc_set_log(hc_log_fn fn)
{
	log_fn = fn;
}

void hc_log(int level, const char *fmt, ...)
{
	char buf[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	hc_log_fn fn = log_fn;
	if (fn)
		fn(level, buf);
	else
		fprintf(stderr, "[horton-cam] %s\n", buf);
}
