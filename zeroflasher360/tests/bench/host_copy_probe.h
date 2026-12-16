/* SPDX-License-Identifier: GPL-2.0-only */
/* Force-include after the platform string declarations: Darwin's fortified
 * string header otherwise replaces a command-line memcpy macro. */
#pragma once
#include <stddef.h>
#include <string.h>
#undef memcpy
void* host_memcpy(void* destination, const void* source, size_t bytes);
#define memcpy(destination, source, bytes) host_memcpy((destination), (source), (bytes))
