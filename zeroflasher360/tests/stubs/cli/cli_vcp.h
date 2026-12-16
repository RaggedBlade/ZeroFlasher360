/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
typedef struct { int unused; } CliVcp;
#define RECORD_CLI_VCP "cli_vcp"
void cli_vcp_disable(CliVcp*);
void cli_vcp_enable(CliVcp*);
