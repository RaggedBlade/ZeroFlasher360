/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stddef.h>
#include <stdlib.h>
void* journal_probe_malloc(size_t bytes);
void journal_probe_free(void* pointer);
#undef malloc
#undef free
/* Object macros also replace malloc when it is passed as an allocator callback. */
#define malloc journal_probe_malloc
#define free journal_probe_free
