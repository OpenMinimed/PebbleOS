/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! Lifetime count of the times the HCI transport found its TX lock busy, i.e. a command and ACL
//! data write that would have interleaved in the TX ring. Kept in flash, so the count survives
//! reboots and flashes and a long run (weeks) can be read off the hourly heartbeat line.

//! Load the persisted count and log it. Call once at boot.
void minimed_hci_diag_init(void);

//! Count one busy lock (`acl` false: a command). Safe from any task: the flash write is deferred
//! to KernelMain right away, so the count is stored before anything that follows can bring the
//! watch down.
void minimed_hci_tx_busy(bool acl);

//! The lifetime counts and the time of the last one (0 if none).
void minimed_hci_diag_get(uint32_t *cmd, uint32_t *acl, uint32_t *last);
