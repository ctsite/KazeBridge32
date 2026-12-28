// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_usage_choice.c, which defines what is only declared here.
#pragma once
#include <stddef.h>
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
size_t heap_caps_get_free_size(unsigned caps);
size_t heap_caps_get_largest_free_block(unsigned caps);
