/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_annunciation.h"

#include <stddef.h>

// Record header: event type(2) + sequence number(4) + relative offset(2), all little-endian.
#define REC_HEADER_LEN 8
// Consolidated event data through the status byte: flags(1) + id(2) + type(2) + status(1).
// The u32 timestamp and the type-dependent aux fields behind it are ignored, so a record
// truncated after status still parses (and a stray E2E trailer is harmlessly skipped).
#define ANNUNC_MIN_LEN (REC_HEADER_LEN + 6)

// AuxInfo 3 starts behind the timestamp: header(8) + flags(1) + id(2) + type(2) + status(1) +
// timestamp(4).
#define ANNUNC_AUX_OFFSET (ANNUNC_MIN_LEN + 4)

#define EVENT_ANNUNCIATION_CONSOLIDATED 0xf010

static uint16_t prv_u16(const uint8_t *p) {
  return (uint16_t)(p[0] | (p[1] << 8));
}

MinimedAnnuncRecord minimed_annunciation_parse_record(const uint8_t *rec, uint16_t len,
                                                      MinimedAnnunciation *out) {
  if (len < REC_HEADER_LEN)
    return MinimedAnnuncRecordBad;
  out->seq = (uint32_t)rec[2] | ((uint32_t)rec[3] << 8) | ((uint32_t)rec[4] << 16) |
             ((uint32_t)rec[5] << 24);
  if (prv_u16(rec) != EVENT_ANNUNCIATION_CONSOLIDATED)
    return MinimedAnnuncRecordOther;
  if (len < ANNUNC_MIN_LEN)
    return MinimedAnnuncRecordBad;
  const uint8_t flags = rec[8];
  const uint16_t type_raw = prv_u16(rec + 11);
  // The raw type always carries the 0xf000 nibble (data.py); anything else is a garbled read.
  if ((type_raw & 0xf000) != 0xf000)
    return MinimedAnnuncRecordBad;
  out->id = prv_u16(rec + 9);
  out->type = type_raw & 0x0fff;
  out->status = rec[13];
  out->silenced = (flags & 0x40) != 0; // AnnunciationEventFlag.ALERT_SILENCED
  // Flags bits 0 to 5 say which of AuxInfo 1 to 6 are present. The first two are the timestamp
  // (4 bytes, rec 14 to 17); what follows is the type's own data, two bytes per field.
  out->aux_len = 0;
  uint8_t last = 0; // number of the highest AuxInfo present, 0 = none
  for (uint8_t i = 0; i < 6; i++) {
    if (flags & (1 << i))
      last = (uint8_t)(i + 1);
  }
  if (last > 2) {
    uint8_t want = (uint8_t)(2 * (last - 2));
    const uint16_t have = (len > ANNUNC_AUX_OFFSET) ? (uint16_t)(len - ANNUNC_AUX_OFFSET) : 0;
    if (want > have)
      want = (uint8_t)have;
    if (want > sizeof(out->aux))
      want = sizeof(out->aux);
    for (uint8_t i = 0; i < want; i++)
      out->aux[i] = rec[ANNUNC_AUX_OFFSET + i];
    out->aux_len = want;
  }
  return MinimedAnnuncRecordYes;
}

// Display names, ported from PythonPumpConnector AnnunciationType (several upstream names are
// themselves guesses from pump alert text). Rename entries to the pump's exact wording as codes
// are observed on HW -- field-confirmed so far: 0x054 (bridge, 2026-07-20), 0x325 (2026-08-19),
// 0x31a and 0x33f (2026-08-30), 0x30d and 0x31b (2026-09-25). 0x064 and 0x366 are not in the
// Python enum at all; wording is from a reporter's on-pump reproduction, not our own HW
// confirmation. 0x321 ("Sensor updating", not "Sensor error"), 0x30b, 0x31c, 0x347, 0x348 and
// 0x34a are the titles of the MiniMed Mobile alert table, not field-confirmed. Codes not listed
// fall back to the caller's hex label -- mirror-everything, never drop.
typedef struct {
  uint16_t type;
  const char *name;
} AnnuncName;

static const AnnuncName s_names[] = {
  {0x007, "No delivery"},
  {0x033, "Bolus stopped"},
  {0x047, "Max fill reached"},
  {0x048, "Max fill reached"},
  {0x054, "Insert battery"},
  {0x064, "Bolus not delivered"}, // reported: bolus entry timed out before delivery
  {0x067, "Check bolus BG"},
  {0x068, "Low pump battery"},
  {0x069, "Low reservoir"},
  {0x06a, "Low reservoir"},
  {0x06c, "Reminder"},
  {0x06d, "Set change reminder"},
  {0x071, "Reservoir empty"},
  {0x075, "IOB cleared"},
  {0x307, "Calibrate now"},
  {0x308, "Calibration not accepted"},
  {0x309, "Change sensor"},
  {0x30a, "Change sensor"},
  {0x30b, "Transmitter battery empty"},
  {0x30c, "Lost sensor signal"},
  {0x30d, "Possible signal interference"}, // HW-confirmed 2026-09-25: "Move away from
                                           // electronic devices. May take 15 minutes to find
                                           // signal."
  {0x315, "Change sensor"},
  {0x31c, "Sensor signal not found"},
  {0x31a, "Sensor expired"},           // HW-confirmed 2026-08-30
  {0x31b, "Check transmitter/sensor"}, // HW-confirmed 2026-09-25: pump screen title "Check
                                       // connection" says "Ensure transmitter and sensor
                                       // connection is secure, then select OK." -- named for
                                       // what to check, not the pump's generic screen title.
  {0x31e, "Sensor connected"},
  {0x321, "Sensor updating"}, // the title MiniMed Mobile gives type 801
  {0x322, "Low SG"},
  {0x323, "Low SG suspend"},
  {0x325, "Alert before low"}, // pump wording, HW-confirmed 2026-08-19
  {0x327, "Predictive resume"},
  {0x329, "Threshold suspend"},
  {0x32a, "Suspend before low"},
  {0x32b, "Suspend before low"},
  {0x32e, "Suspend timeout"},
  {0x32f, "Delivery resumed"},
  {0x330, "High SG"},
  {0x331, "High SG"},
  {0x333, "SmartGuard exit (high SG)"},
  {0x334, "SmartGuard exit"},
  {0x335, "SmartGuard min delivery"},
  {0x336, "SmartGuard max delivery"},
  {0x33a, "SmartGuard off"},
  {0x33b, "Severe low SG"},
  {0x33f, "SmartGuard calibration timeout"}, // HW-confirmed 2026-08-30
  {0x341, "Bolus recommended"},
  {0x344, "High SG 3 h"},
  {0x345, "Calibration recommended"},
  {0x346, "Calibration not accepted"}, // HW-confirmed 2026-12-02: pump screen says "Sensor
                                       // information is unavailable for up to 2 hours."
  {0x347, "Warm-up not started"},
  {0x348, "Change sensor"},
  {0x34a, "Lost sensor signal"},
  {0x34b, "Calibration OK"},
  {0x34c, "Early calibration"},
  {0x365, "Calibrate reminder"},
  // HW-confirmed 2026-09-16: live, unsilenced, non-baseline capture; wording is the reporter's
  // on-pump reproduction (not in the Python reference).
  {0x366, "Low transmitter battery"},
};

const char *minimed_annunciation_wait_text(uint8_t wait) {
  switch (wait) {
    case 0:
    case 4:
      return "up to 3 h";
    case 1:
      return "up to 30 min";
    case 2:
      return "up to 90 min";
    case 3:
      return "90 min";
    case 5:
      return "up to 1 h";
    case 6:
      return "up to 2 h";
    case 7:
      return "2 h";
    default:
      return NULL;
  }
}

const char *minimed_annunciation_name(uint16_t type) {
  for (size_t i = 0; i < sizeof(s_names) / sizeof(s_names[0]); i++) {
    if (s_names[i].type == type)
      return s_names[i].name;
  }
  return NULL;
}

// Types whose own pump alert is about a predicted/impending low: the "alert before low" and
// "suspend before low" pair, LOW_SG_PLGM_ALERT (Predictive Low Glucose Management), and the
// threshold-suspend alarm that fires on crossing the low limit. Deliberately excludes the
// already-a-low alerts (0x323, 0x33b): those describe a current low, not a predicted one.
bool minimed_annunciation_shows_bg(uint16_t type) {
  switch (type) {
    case 0x322: // Low SG (PLGM)
    case 0x325: // Alert before low
    case 0x329: // Threshold suspend
    case 0x32a: // Suspend before low (quiet)
    case 0x32b: // Suspend before low
      return true;
    default:
      return false;
  }
}

// The low-BG family: everything shows_bg() covers (all predicted-low), plus the two alerts about
// an already-arrived low (0x323, 0x33b) that function deliberately excludes -- those don't want
// "predicted" framing in their body text, but they are still exactly the "low BG soon"-or-worse
// alerts a user keeping only low alerts on would want to see.
bool minimed_annunciation_is_low(uint16_t type) {
  switch (type) {
    case 0x322: // Low SG (PLGM)
    case 0x323: // Low SG suspend
    case 0x325: // Alert before low
    case 0x329: // Threshold suspend
    case 0x32a: // Suspend before low (quiet)
    case 0x32b: // Suspend before low
    case 0x33b: // Severe low SG
      return true;
    default:
      return false;
  }
}
