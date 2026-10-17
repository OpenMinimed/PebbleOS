/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! Firmware-side home for settings the phone configures through the watchface's Settings page
//! (Clay), as opposed to a plain `#define` flipped in a personal build -- see `.agents/TESTING.md`'s
//! "Local compile-time overrides" section, now replaced by this for anything a user (not just a
//! developer) should be able to change. Persisted so a reboot/reflash keeps the choice; RAM-cached
//! so the annunciation handler (BT host task) never touches flash on the hot path.

//! Load the persisted value, if any, at boot. Call once, before the first annunciation can
//! possibly arrive (minimed_sake_read_init is fine).
void minimed_settings_init(void);

//! Should a pump alert of this category pop up on the watch? `is_low` selects SETTINGS_ALERT_LOW
//! vs SETTINGS_ALERT_OTHER -- see minimed_annunciation_is_low().
bool minimed_settings_alert_enabled(bool is_low);

//! Should the hypo model's own "Low predicted" alert pop up (SETTINGS_ALERT_HYPO_MODEL)?
bool minimed_settings_hypo_alert_enabled(void);

//! Should that alert ring through Quiet Time/Do Not Disturb instead of being hidden with
//! everything else (SETTINGS_ALERT_HYPO_DND_BYPASS)? Meaningless if the alert itself is off.
bool minimed_settings_hypo_dnd_bypass_enabled(void);

//! The raw SETTINGS_ALERT_* and SETTINGS_FEATURE_* masks, for the MiniMed app's menu.
uint8_t minimed_settings_get_alerts(void);
uint8_t minimed_settings_get_features(void);

//! Update the alert mask from a watchface's capability announcement (KEY_SETTINGS_ALERTS) or the
//! MiniMed app's menu.
//! Persists to flash only when the value actually changes.
void minimed_settings_set_alerts(uint8_t mask);

//! Should the hypo (treat-or-wait) model run at all? False skips the computation entirely
//! (prv_hypo_check), not just the send/display -- distinct from a watchface just not asking for
//! CAP_HYPO, which still leaves the sender computing it every cycle for nothing.
bool minimed_settings_hypo_enabled(void);

//! Update the feature mask from a watchface's capability announcement (KEY_SETTINGS_FEATURES) or
//! the MiniMed app's menu.
//! Persists to flash only when the value actually changes.
void minimed_settings_set_features(uint8_t mask);

//! Persist the set-reminder start time and last notification date (YYYYMMDD).
void minimed_settings_get_set_reminder(uint32_t *set_started_at, uint32_t *last_notification_day);
void minimed_settings_set_set_reminder(uint32_t set_started_at, uint32_t last_notification_day);

//! Persist sensor session start, expiration duration, and whether its notification was sent.
void minimed_settings_get_sensor_reminder(uint32_t *session_start, uint16_t *duration_minutes,
                                          bool *notified);
void minimed_settings_set_sensor_reminder(uint32_t session_start, uint16_t duration_minutes,
                                          bool notified);
