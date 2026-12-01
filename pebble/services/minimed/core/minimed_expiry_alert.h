/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

//! Alerts before something runs out (the tank, the sensor), as bits of a "sent" mask kept for the
//! current tank or sensor. Times are Unix seconds, local time as the C library reports it.
#define MINIMED_EXPIRY_24H     0x01 //!< 24 hours before
#define MINIMED_EXPIRY_3H      0x02 //!< 3 hours before
#define MINIMED_EXPIRY_EVENING 0x04 //!< 20:00 before, if it runs out from 20:00 to 08:00

//! Which alert is due at `now` for something that runs out at `expiry`, or 0 for none. `fired`
//! holds the alerts already sent. When several are due at once (the watch was off, or the
//! estimate dropped fast) only the latest one is returned. `fired_out` is `fired` plus every
//! alert that is due now, so the earlier ones do not follow. Nothing is due once `now` reaches
//! `expiry`: the pump alarms for itself then.
uint8_t minimed_expiry_alert_due(uint32_t expiry, uint32_t now, uint8_t fired, uint8_t *fired_out);
