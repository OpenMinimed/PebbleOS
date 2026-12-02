// Pebble Glucose Protocol
//
// Generated from PROTOCOL.md. Do not edit directly.

#pragma once

#define PROTOCOL_VERSION 1

// Message keys: Watchface -> sender (capability announcement)
#define KEY_PROTOCOL_VERSION 0
#define KEY_CAPABILITIES 1
#define KEY_GRAPH_HOURS 2
// Keys 3-9 reserved

// Message keys: Sender -> watchface (data)
#define KEY_BG_TIMESTAMP 10
#define KEY_BG_STRING 11
#define KEY_DELTA_STRING 12
#define KEY_TREND_ARROW 13
#define KEY_IOB_STRING 14
#define KEY_STATUS_STRING 15
#define KEY_SENDER_BATTERY 16
#define KEY_STATUS_START 17
#define KEY_STATUS_END 18
#define KEY_PUMP_CONNECTED 19  // uint8, 0=offline 1=connected; offline is the default
#define KEY_MEAL_CARBS 20      // uint16, grams of carbohydrate of the latest meal; omitted if none
#define KEY_MEAL_TIMESTAMP 21  // uint32, unix time the sender learned of the meal (the pump's record carries no absolute time)
// Keys 22-29 reserved

// Message keys: Sender -> watchface (raw graph)
#define KEY_GRAPH_DATA 30
#define KEY_GRAPH_HIGH_LINE 31
#define KEY_GRAPH_LOW_LINE 32
// Keys 33-39 reserved

// Keys 40-49 reserved for bitmap graph

// Experimental keys, deliberately far outside the reserved ranges until they have soaked
#define KEY_PREDICTED_BG 1000  // uint16, mg/dL predicted 30 minutes after the BG reading; omitted if none
#define KEY_IOB_TOTAL_STRING 1001 // string "N.N" units: pump IOB plus the basal insulin still active; omitted if unknown
#define KEY_HYPO_TREAT_PCT 1002  // uint8, 0-100: treat-or-wait score for a falling low (see
                                 // sugar_predictor/INTEGRATION.md); omitted outside that regime
#define KEY_HYPO_P_LOW_PCT 1004 // uint8, 0-100: P(nadir < 70 in the next hour, untreated). Sent
                                 // alongside KEY_HYPO_TREAT_PCT as the confidence number for the
                                 // watchface's TREAT/WATCH decision -- treat_pct alone (which also
                                 // factors in overtreatment risk) reads as ambiguous on its own.
#define KEY_MEAL_LIST 1003      // blob: every meal still inside the graph window, not just the
                                 // latest. [count u8][(timestamp u32 LE)(grams u16 LE)] x count
// Keys 1005 and 1006 were KEY_SETTINGS_ALERTS and KEY_SETTINGS_FEATURES (watchface -> sender).
// They are not used any more: the alert and feature settings live in the MiniMed app on the watch,
// and the sender ignores them. The numbers stay reserved.
#define KEY_PUMP_LINK_STATE 1007 // uint8, PUMP_LINK_* below: how far the pump link is. A
                                 // watchface that announces CAP_PUMP_LINK_STATE gets this next to
                                 // KEY_PUMP_CONNECTED, which stays 1 from PUMP_LINK_UP on.
#define KEY_BG_ENTRY_LIST 1008 // blob: fingerstick BGs entered on the pump, inside the graph window.
                               // [count u8][(timestamp u32 LE)(mg/dL u16 LE)] x count, oldest first
#define KEY_EXPORT_BATCH 1009  // blob (sender -> watchface): raw pump history records for the
                               // history server. [version u8 = 1][count u8][pump clock u32 LE,
                               // seconds since 2000-01-01, 0 if unknown][UTC u32 LE]
                               // then count x [length u8][record], records in sequence order.
                               // The watchface hands it to the phone side unchanged.
#define KEY_EXPORT_CURSOR 1010 // uint32 (watchface -> sender): the newest sequence number the
                               // server has stored. Sent with the announcement keys, after every
                               // answer of the server and when the watchface starts. The sender
                               // then reads the pump's log after it. Needs CAP_HISTORY_EXPORT.
#define KEY_EXPORT_STATE 1011  // uint8 (sender -> watchface), EXPORT_STATE_* below: how the history
                               // export stands, for a sync icon. Sent with the state keys, only to a
                               // watchface that announces CAP_HISTORY_EXPORT.

#define KEY_GLUCOSE_UNIT 1012  // uint8 (sender -> watchface), GLUCOSE_UNIT_* below: the unit of the
                               // numbers the sender writes as text (KEY_BG_STRING), so the
                               // watchface writes its own the same way. Sent with the state keys,
                               // only to a watchface that announces CAP_GLUCOSE_UNIT. Without it
                               // the numbers are mmol/L. The graph and prediction stay mg/dL.

// Values of KEY_GLUCOSE_UNIT.
#define GLUCOSE_UNIT_MMOL 0 // mmol/L, one decimal: "5.3"
#define GLUCOSE_UNIT_MGDL 1 // mg/dL, a whole number: "96"

// Values of KEY_EXPORT_STATE.
#define EXPORT_STATE_SYNCED 0  // the server has every record of the pump: show nothing
#define EXPORT_STATE_SYNCING 1 // records are on their way
#define EXPORT_STATE_ERROR 2   // the server lacks records and has taken none for a few minutes

// Values of KEY_PUMP_LINK_STATE. A link that is up but has not finished the pump's handshake
// delivers no data yet, so it should not look like a working connection.
#define PUMP_LINK_OFFLINE 0 // no pump link
#define PUMP_LINK_UP 1      // link up, handshake not done (yet)
#define PUMP_LINK_READY 2   // handshake done, data flows

// Capability bits
#define CAP_BG 0x01
#define CAP_TREND_ARROW 0x02
#define CAP_DELTA 0x04
#define CAP_IOB 0x08
#define CAP_STATUS 0x10
#define CAP_SENDER_BATTERY 0x20
#define CAP_PUMP_CONNECTED 0x40
#define CAP_MEAL 0x80
#define CAP_PREDICTION 0x10000 // experimental, like the keys above
#define CAP_IOB_TOTAL 0x20000
#define CAP_HYPO 0x40000       // watchface understands KEY_HYPO_TREAT_PCT
#define CAP_MEAL_LIST 0x80000  // watchface understands KEY_MEAL_LIST (else only the latest meal)
#define CAP_PUMP_LINK_STATE 0x100000 // watchface understands KEY_PUMP_LINK_STATE
#define CAP_BG_ENTRIES 0x200000      // watchface understands KEY_BG_ENTRY_LIST
#define CAP_HISTORY_EXPORT 0x400000  // watchface forwards KEY_EXPORT_BATCH and sends KEY_EXPORT_CURSOR
#define CAP_GLUCOSE_UNIT 0x800000    // watchface understands KEY_GLUCOSE_UNIT

// Trend arrow indices
#define TREND_UNKNOWN 0
#define TREND_FLAT 1
#define TREND_SLANT_UP 2
#define TREND_SLANT_DOWN 3
#define TREND_UP 4
#define TREND_DOWN 5
#define TREND_DOUBLE_UP 6
#define TREND_DOUBLE_DOWN 7
#define TREND_TRIPLE_UP 8
#define TREND_TRIPLE_DOWN 9
