/*
 * Horton Cam mag – egyszerű tesztkeret
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hc_test_failures;

#define CHECK(cond)                                                                      \
	do {                                                                             \
		if (!(cond)) {                                                           \
			fprintf(stderr, "HIBA %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			hc_test_failures++;                                              \
		}                                                                        \
	} while (0)

#define CHECK_STR(a, b)                                                                                  \
	do {                                                                                             \
		const char *_a = (a), *_b = (b);                                                         \
		if (strcmp(_a, _b) != 0) {                                                               \
			fprintf(stderr, "HIBA %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, _a, _b); \
			hc_test_failures++;                                                              \
		}                                                                                        \
	} while (0)

#define TEST_END()                                                              \
	do {                                                                    \
		if (hc_test_failures) {                                         \
			fprintf(stderr, "%d hiba\n", hc_test_failures);         \
			return 1;                                               \
		}                                                               \
		printf("OK\n");                                                 \
		return 0;                                                       \
	} while (0)
