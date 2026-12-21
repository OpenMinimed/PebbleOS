/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

void pbl_bt__responsiveness_init(void);

// Log the last requests, newest first; for a post-mortem, from a failure path
void pbl_bt__responsiveness_dump(void);
