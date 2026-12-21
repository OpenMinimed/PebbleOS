/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_debug.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------------------------

void minimed_debug_init(MinimedDebug *d) {
  memset(d, 0, sizeof(*d));
  d->last_mgdl = -1;
}

static void prv_tl(MinimedDebug *d, uint8_t kind, uint8_t a, uint8_t b, uint32_t now) {
  MinimedDbgEvent *e = &d->tl[d->tl_head];
  e->when = now;
  e->kind = kind;
  e->a = a;
  e->b = b;
  e->pad = 0;
  d->tl_head = (uint8_t)((d->tl_head + 1) % MINIMED_DBG_TL_N);
  if (d->tl_n < MINIMED_DBG_TL_N)
    d->tl_n++;
}

void minimed_debug_status(MinimedDebug *d, const MinimedIddStatus *st, const MinimedTas *tas,
                          bool bg_invalid, uint32_t now) {
  if (st->valid) {
    if (!d->have_status) {
      d->msg_since = now;
      d->conn_since = now;
    } else {
      if (st->sensor_msg != d->msg) {
        prv_tl(d, MinimedDbgTlMsg, d->msg, st->sensor_msg, now);
        d->msg_since = now;
      }
      if (st->sensor_conn != d->conn) {
        prv_tl(d, MinimedDbgTlConn, d->conn, st->sensor_conn, now);
        d->conn_since = now;
      }
      if (bg_invalid != d->bg_invalid) {
        prv_tl(d, MinimedDbgTlBgInvalid, bg_invalid, 0, now);
      }
    }
    d->have_status = true;
    d->status_when = now;
    d->therapy = st->therapy;
    d->operational = st->operational;
    d->conn = st->sensor_conn;
    d->msg = st->sensor_msg;
    d->flags = st->flags;
    d->bg_invalid = bg_invalid;
  }
  if (tas->valid && tas->has_auto_mode) {
    d->have_tas = true;
    d->shield = tas->shield;
    d->readiness = tas->readiness;
    d->temp_target_min = tas->temp_target_min;
  }
}

// IEEE-11073 SFLOAT as a value times 100. False for NaN, NRes, reserved and the infinities.
static bool prv_sfloat100(uint16_t raw, int32_t *out) {
  const uint16_t m12 = raw & 0x0FFF;
  if (m12 >= 0x07FE && m12 <= 0x0802)
    return false;
  int32_t m = m12 >= 0x0800 ? (int32_t)m12 - 0x1000 : (int32_t)m12;
  int e = raw >> 12;
  if (e >= 8)
    e -= 16;
  int32_t v = m * 100;
  for (; e > 0; e--)
    v *= 10;
  for (; e < 0; e++)
    v = (v + (v >= 0 ? 5 : -5)) / 10;
  *out = v;
  return true;
}

static uint16_t prv_u16(const uint8_t *p) {
  return (uint16_t)(p[0] | (p[1] << 8));
}

void minimed_debug_cgm(MinimedDebug *d, const uint8_t *rec, uint16_t len, uint32_t now) {
  if (len > MINIMED_DBG_REC_MAX)
    len = MINIMED_DBG_REC_MAX;
  memcpy(d->rec, rec, len);
  d->rec_len = (uint8_t)len;
  d->rec_when = now;
  if (len < 6)
    return;
  const uint16_t offset = prv_u16(rec + 4);
  const bool is_new = !d->have_rec || offset != d->rec_offset;
  d->have_rec = true;
  d->rec_offset = offset;
  if (!is_new) {
    d->n_same++;
    return;
  }
  d->n_new++;
  int32_t x100;
  const bool has_value = prv_sfloat100(prv_u16(rec + 2), &x100) && x100 >= 50;
  if (has_value) {
    if (d->marker_run > 0) {
      prv_tl(d, MinimedDbgTlMarker, 0, 0, now);
      d->marker_last = d->marker_run;
      d->marker_run = 0;
    }
    d->last_mgdl = (x100 + 50) / 100;
    d->last_mgdl_when = now;
    return;
  }
  d->n_nosg++;
  if (d->marker_run == 0) {
    d->marker_since = now;
    prv_tl(d, MinimedDbgTlMarker, 1, 0, now);
  }
  if (d->marker_run < 0xFFFF)
    d->marker_run++;
}

void minimed_debug_push(MinimedDebug *d, uint64_t flags, uint32_t now) {
  d->push[d->push_head].when = now;
  d->push[d->push_head].flags = flags;
  d->push_head = (uint8_t)((d->push_head + 1) % MINIMED_DBG_PUSH_N);
  if (d->push_n < MINIMED_DBG_PUSH_N)
    d->push_n++;
  if (d->n_push < 0xFFFF)
    d->n_push++;
}

void minimed_debug_sg(MinimedDebug *d, const MinimedHistSg *sg, uint32_t now) {
  MinimedDbgSg *e = &d->sg[d->sg_head];
  e->when = now;
  e->seq = sg->seq;
  e->sg = sg->sg;
  e->isig = sg->isig;
  e->v_counter = sg->v_counter;
  e->has_isig = sg->has_isig;
  e->pad = 0;
  d->sg_head = (uint8_t)((d->sg_head + 1) % MINIMED_DBG_SG_N);
  if (d->sg_n < MINIMED_DBG_SG_N)
    d->sg_n++;
}

void minimed_debug_alarm(MinimedDebug *d, const MinimedAnnunciation *a, uint32_t now) {
  MinimedDbgAlarm *e = &d->alarm[d->alarm_head];
  e->when = now;
  e->type = a->type;
  e->status = a->status;
  e->silenced = a->silenced;
  e->aux_len = a->aux_len > sizeof(e->aux) ? (uint8_t)sizeof(e->aux) : a->aux_len;
  memcpy(e->aux, a->aux, e->aux_len);
  d->alarm_head = (uint8_t)((d->alarm_head + 1) % MINIMED_DBG_ALARM_N);
  if (d->alarm_n < MINIMED_DBG_ALARM_N)
    d->alarm_n++;
  prv_tl(d, MinimedDbgTlAlarm, (uint8_t)(a->type & 0xFF), (uint8_t)(a->type >> 8), now);
}

void minimed_debug_raw(MinimedDebug *d, MinimedDbgRawId id, const uint8_t *data, uint16_t len,
                       bool decrypted, uint16_t err, uint32_t now) {
  if ((unsigned)id >= MinimedDbgRawCount)
    return;
  MinimedDbgRaw *r = &d->raw[id];
  if (len > MINIMED_DBG_RAW_MAX)
    len = MINIMED_DBG_RAW_MAX;
  r->when = now;
  r->err = err;
  r->len = (uint8_t)len;
  r->decrypted = decrypted;
  if (len > 0)
    memcpy(r->data, data, len);
}

// ---------------------------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------------------------

const char *minimed_debug_msg_name(uint8_t msg) {
  static const char *const names[] = {
    "none",      "wait cal",    "updating",  "cal req",      "calibrating",
    "searching", "no signal",   "change",    "warm-up",      "SG low",
    "SG high",   "GST battery", "connected", "wait warm-up", "no sensor",
  };
  return msg < sizeof(names) / sizeof(names[0]) ? names[msg] : "?";
}

static const char *prv_therapy_name(uint8_t v) {
  switch (v) {
    case MINIMED_THERAPY_STOP:
      return "stop";
    case MINIMED_THERAPY_PAUSE:
      return "pause";
    case MINIMED_THERAPY_RUN:
      return "run";
    default:
      return "?";
  }
}

static const char *prv_operational_name(uint8_t v) {
  switch (v) {
    case MINIMED_OP_PREPARING:
      return "preparing";
    case MINIMED_OP_PRIMING:
      return "priming";
    case MINIMED_OP_WAITING:
      return "waiting";
    case MINIMED_OP_READY:
      return "ready";
    default:
      return "?";
  }
}

static const char *prv_shield_name(uint8_t v) {
  switch (v) {
    case MINIMED_SHIELD_OPEN_LOOP:
      return "open loop";
    case MINIMED_SHIELD_AUTO_BASAL:
      return "auto basal";
    case MINIMED_SHIELD_SAFE_BASAL:
      return "safe basal";
    default:
      return "?";
  }
}

static const char *prv_readiness_name(uint8_t v) {
  switch (v) {
    case MINIMED_READINESS_BG_REQUIRED:
      return "BG required";
    case MINIMED_READINESS_CALIBRATION_REQUIRED:
      return "cal required";
    case MINIMED_READINESS_BG_RECOMMENDED:
      return "BG recommended";
    default:
      return "";
  }
}

// Names for the bits of the three CGM status octets (the Bluetooth CGM Service layout) and of
// the two Medtronic algorithm words. An empty name is a bit nobody names.
static const char *const s_status_bits[8] = {"<low",  ">high", "<hypo",  ">hyper",
                                             "fall!", "rise!", "<limit", ">limit"};
static const char *const s_caltemp_bits[8] = {"timesync", "nocal", "cal-rec", "cal-req",
                                              "hot",      "cold",  "",        ""};
static const char *const s_warning_bits[8] = {"stopped", "battery", "type", "malfunc",
                                              "alert",   "fault",   "",     ""};
static const char *const s_sensor_err_bits[16] = {"artifact", "invalid", "range",   "noisy",
                                                  "outlier",  "fast",    "cal-err", "cal-exp",
                                                  "sg-range", "warm-up", "",        "",
                                                  "",         "",        "",        "other"};
static const char *const s_change_err_bits[16] = {"noise", "eis",    "blanking", "cal-errs",
                                                  "quad",  "cf-var", "eol",      "",
                                                  "",      "",       "",         "",
                                                  "",      "",       "",         "other"};

// The names of the set bits of `v`, separated by spaces; "none" if no bit is set.
static void prv_bits(char *out, size_t n, uint32_t v, const char *const *names, int count) {
  size_t used = 0;
  out[0] = '\0';
  for (int i = 0; i < count; i++) {
    if (!(v & (1u << i)))
      continue;
    const char *name = names[i][0] ? names[i] : NULL;
    char num[12];
    if (!name) {
      snprintf(num, sizeof(num), "b%u", (unsigned)i);
      name = num;
    }
    const int w = snprintf(out + used, n - used, "%s%s", used ? " " : "", name);
    if (w < 0 || (size_t)w >= n - used)
      return;
    used += (size_t)w;
  }
  if (used == 0)
    snprintf(out, n, "none");
}

// Names of the IDD Status Changed bits (Documentation/idd-service.md), by bit number.
static const char *prv_push_bit_name(int bit) {
  switch (bit) {
    case 0:
      return "ther";
    case 1:
      return "oper";
    case 3:
      return "annun";
    case 7:
      return "hist";
    case 16:
      return "algo";
    case 17:
      return "iob";
    case 18:
      return "cgm";
    case 19:
      return "eol";
    case 21:
      return "smsg";
    case 22:
      return "sconn";
    case 25:
      return "schg";
    case 30:
      return "warm";
    case 32:
      return "cali";
    case 33:
      return "early";
    default:
      return NULL;
  }
}

static void prv_push_bits(char *out, size_t n, uint64_t flags) {
  size_t used = 0;
  out[0] = '\0';
  for (int bit = 0; bit < 48; bit++) {
    if (bit == 15 || bit == 31 || bit == 47 || !(flags & (1ULL << bit)))
      continue;
    const char *name = prv_push_bit_name(bit);
    char num[6];
    if (!name) {
      snprintf(num, sizeof(num), "%d", bit);
      name = num;
    }
    const int w = snprintf(out + used, n - used, "%s%s", used ? " " : "", name);
    if (w < 0 || (size_t)w >= n - used)
      return;
    used += (size_t)w;
  }
  if (used == 0)
    snprintf(out, n, "none");
}

// Connectivity bits as four letters: On, Paired, signal Lost, Detached; '-' for a clear bit.
static void prv_conn_text(char out[5], uint8_t c) {
  out[0] = (c & 0x01) ? 'O' : '-';
  out[1] = (c & 0x02) ? 'P' : '-';
  out[2] = (c & 0x04) ? 'L' : '-';
  out[3] = (c & 0x08) ? 'D' : '-';
  out[4] = '\0';
}

// "12s", "5m", "1h05m", "2d03h"; "-" for a time never set.
static void prv_age(char *out, size_t n, uint32_t now, uint32_t then) {
  if (then == 0) {
    snprintf(out, n, "-");
    return;
  }
  const uint32_t s = now > then ? now - then : 0;
  if (s < 60)
    snprintf(out, n, "%us", (unsigned)s);
  else if (s < 3600)
    snprintf(out, n, "%um", (unsigned)(s / 60));
  else if (s < 86400)
    snprintf(out, n, "%uh%02um", (unsigned)(s / 3600), (unsigned)(s % 3600 / 60));
  else
    snprintf(out, n, "%ud%02uh", (unsigned)(s / 86400), (unsigned)(s % 86400 / 3600));
}

static void prv_hex(char *out, size_t n, const uint8_t *p, size_t len) {
  size_t used = 0;
  out[0] = '\0';
  for (size_t i = 0; i < len && used + 3 <= n; i++) {
    used += (size_t)snprintf(out + used, n - used, "%02x", p[i]);
  }
}

// A value times 100 as text: "1.16", "-0.30", "249".
static void prv_fmt100(char *out, size_t n, int32_t v) {
  const int32_t a = v < 0 ? -v : v;
  if (a % 100 == 0)
    snprintf(out, n, "%ld", (long)(v / 100));
  else
    snprintf(out, n, "%s%ld.%02ld", v < 0 ? "-" : "", (long)(a / 100), (long)(a % 100));
}

static void prv_sg_text(char *out, size_t n, uint16_t sg) {
  if (sg < 0x0300) {
    snprintf(out, n, "%u", (unsigned)sg);
    return;
  }
  const char *name = NULL;
  switch (sg) {
    case MINIMED_HIST_SG_STARTING:
      name = "starting";
      break;
    case MINIMED_HIST_SG_UPDATING:
      name = "updating";
      break;
    case MINIMED_HIST_SG_ABOVE:
      name = "above";
      break;
    case MINIMED_HIST_SG_BELOW:
      name = "below";
      break;
    default:
      break;
  }
  if (name)
    snprintf(out, n, "%04x %s", (unsigned)sg, name);
  else
    snprintf(out, n, "%04x", (unsigned)sg);
}

// ---------------------------------------------------------------------------------------------
// Pages
// ---------------------------------------------------------------------------------------------

typedef struct {
  MinimedDbgLine *out;
  int n;
  int max;
} Lines;

// A formatted string cut to fit; the cut is by design, a row is only ever as long as the screen.
static void prv_set(char *dst, size_t n, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void prv_set(char *dst, size_t n, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(dst, n, fmt, ap);
  va_end(ap);
}

// Start a row; NULL once the page is full.
static MinimedDbgLine *prv_row(Lines *l, const char *title) {
  if (l->n >= l->max)
    return NULL;
  MinimedDbgLine *line = &l->out[l->n++];
  prv_set(line->t, sizeof(line->t), "%s", title);
  line->v[0] = '\0';
  return line;
}

#define ROW(l, title, ...)                        \
  do {                                            \
    MinimedDbgLine *r_ = prv_row((l), (title));   \
    if (r_)                                       \
      prv_set(r_->v, sizeof(r_->v), __VA_ARGS__); \
  } while (0)

static void prv_page_state(const MinimedDbgView *v, Lines *l) {
  const MinimedDebug *d = &v->d;
  char age[12], since[12], conn[5];
  if (!d->have_status) {
    ROW(l, "Status", "not read yet");
  } else {
    prv_age(age, sizeof(age), v->now, d->status_when);
    prv_age(since, sizeof(since), v->now, d->msg_since);
    ROW(l, "Sensor msg", "%02x %s", d->msg, minimed_debug_msg_name(d->msg));
    ROW(l, "  for", "%s", since);
    prv_conn_text(conn, d->conn);
    prv_age(since, sizeof(since), v->now, d->conn_since);
    ROW(l, "Connection", "%s (%02x) %s", conn, d->conn, since);
    ROW(l, "Therapy", "%02x %s", d->therapy, prv_therapy_name(d->therapy));
    ROW(l, "Operational", "%02x %s", d->operational, prv_operational_name(d->operational));
    ROW(l, "IDD flags", "%02x", d->flags);
  }
  if (d->have_tas) {
    ROW(l, "SmartGuard", "%02x %s", d->shield, prv_shield_name(d->shield));
    ROW(l, "Readiness", "%02x %s", d->readiness, prv_readiness_name(d->readiness));
    ROW(l, "Temp target", "%u min", (unsigned)d->temp_target_min);
  }
  ROW(l, "Label", "%s", v->label[0] ? v->label : "(normal)");
  ROW(l, "No glucose", "%s", d->bg_invalid ? "yes" : "no");
  ROW(l, "SG edge", "%s", v->sg_below ? "below" : (v->sg_above ? "above" : "none"));
  if (d->have_status) {
    prv_age(age, sizeof(age), v->now, d->status_when);
    ROW(l, "Read", "%s ago", age);
  }
}

static void prv_page_cgm(const MinimedDbgView *v, Lines *l) {
  const MinimedDebug *d = &v->d;
  char age[12], buf[40];
  if (!d->have_rec || d->rec_len < 6) {
    ROW(l, "Record", "none yet");
  } else {
    prv_age(age, sizeof(age), v->now, d->rec_when);
    for (uint8_t i = 0; i < d->rec_len; i += 8) {
      const uint8_t chunk = d->rec_len - i < 8 ? (uint8_t)(d->rec_len - i) : 8;
      MinimedDbgLine *r = prv_row(l, i == 0 ? "Record" : "");
      if (r)
        prv_hex(r->v, sizeof(r->v), d->rec + i, chunk);
    }
    const uint8_t flags = d->rec[1];
    size_t off = 6;
    uint8_t status = 0, caltemp = 0, warning = 0;
    bool has_status = false, has_caltemp = false, has_warning = false;
    if ((flags & 0x80) && off < d->rec_len) {
      has_status = true;
      status = d->rec[off++];
    }
    if ((flags & 0x40) && off < d->rec_len) {
      has_caltemp = true;
      caltemp = d->rec[off++];
    }
    if ((flags & 0x20) && off < d->rec_len) {
      has_warning = true;
      warning = d->rec[off++];
    }
    int32_t trend = 0, quality = 0;
    bool has_trend = false, has_quality = false;
    if ((flags & 0x01) && off + 2 <= d->rec_len) {
      has_trend = prv_sfloat100(prv_u16(d->rec + off), &trend);
      off += 2;
    }
    if ((flags & 0x02) && off + 2 <= d->rec_len) {
      has_quality = prv_sfloat100(prv_u16(d->rec + off), &quality);
      off += 2;
    }
    ROW(l, "Age", "%s, flags %02x", age, flags);
    int32_t x100;
    if (!prv_sfloat100(prv_u16(d->rec + 2), &x100))
      ROW(l, "Glucose", "no value (%04x)", (unsigned)prv_u16(d->rec + 2));
    else if (x100 < 50)
      ROW(l, "Glucose", "0 marker");
    else
      ROW(l, "Glucose", "%ld mg/dL", (long)((x100 + 50) / 100));
    ROW(l, "Time offset", "%u min", (unsigned)prv_u16(d->rec + 4));
    if (has_status) {
      prv_bits(buf, sizeof(buf), status, s_status_bits, 8);
      ROW(l, "Status", "%02x %s", status, buf);
    }
    if (has_caltemp) {
      prv_bits(buf, sizeof(buf), caltemp, s_caltemp_bits, 8);
      ROW(l, "Cal/temp", "%02x %s", caltemp, buf);
    }
    if (has_warning) {
      prv_bits(buf, sizeof(buf), warning, s_warning_bits, 8);
      ROW(l, "Warning", "%02x %s", warning, buf);
    }
    if (has_trend) {
      prv_fmt100(buf, sizeof(buf), trend);
      ROW(l, "Trend", "%s mg/dL/min", buf);
    }
    if (has_quality) {
      prv_fmt100(buf, sizeof(buf), quality);
      ROW(l, "Quality", "%s", buf);
    }
  }
  prv_age(age, sizeof(age), v->now, d->last_mgdl_when);
  if (d->last_mgdl >= 0)
    ROW(l, "Last value", "%ld, %s ago", (long)d->last_mgdl, age);
  if (d->marker_run > 0) {
    prv_age(age, sizeof(age), v->now, d->marker_since);
    ROW(l, "No-SG run", "%u records, %s", (unsigned)d->marker_run, age);
  } else if (d->marker_last > 0) {
    ROW(l, "Last run", "%u records", (unsigned)d->marker_last);
  }
  ROW(l, "Records", "new %lu same %lu", (unsigned long)d->n_new, (unsigned long)d->n_same);
  ROW(l, "Without SG", "%lu", (unsigned long)d->n_nosg);
}

static void prv_page_sg(const MinimedDbgView *v, Lines *l) {
  const MinimedDebug *d = &v->d;
  if (d->sg_n == 0) {
    ROW(l, "SG records", "none read yet");
    return;
  }
  for (uint8_t i = 0; i < d->sg_n; i++) {
    const MinimedDbgSg *e = &d->sg[(d->sg_head + MINIMED_DBG_SG_N - 1 - i) % MINIMED_DBG_SG_N];
    char age[12], title[16], code[16];
    prv_age(age, sizeof(age), v->now, e->when);
    snprintf(title, sizeof(title), "%s", age);
    prv_sg_text(code, sizeof(code), e->sg);
    if (e->has_isig)
      ROW(l, title, "%s i %u v %d", code, (unsigned)e->isig, (int)e->v_counter);
    else
      ROW(l, title, "%s", code);
  }
}

static void prv_page_push(const MinimedDbgView *v, Lines *l) {
  const MinimedDebug *d = &v->d;
  if (d->push_n == 0) {
    ROW(l, "Pushes", "none yet");
    return;
  }
  for (uint8_t i = 0; i < d->push_n; i++) {
    const MinimedDbgPush *e =
        &d->push[(d->push_head + MINIMED_DBG_PUSH_N - 1 - i) % MINIMED_DBG_PUSH_N];
    char age[12], bits[40];
    prv_age(age, sizeof(age), v->now, e->when);
    prv_push_bits(bits, sizeof(bits), e->flags);
    ROW(l, age, "%s", bits);
  }
}

static const char *prv_alarm_name(uint16_t type, char *buf, size_t n) {
  const char *name = minimed_annunciation_name(type);
  if (name)
    return name;
  snprintf(buf, n, "0x%03x", (unsigned)type);
  return buf;
}

static void prv_page_alarm(const MinimedDbgView *v, Lines *l) {
  const MinimedDebug *d = &v->d;
  if (d->alarm_n == 0) {
    ROW(l, "Alarms", "none yet");
    return;
  }
  for (uint8_t i = 0; i < d->alarm_n; i++) {
    const MinimedDbgAlarm *e =
        &d->alarm[(d->alarm_head + MINIMED_DBG_ALARM_N - 1 - i) % MINIMED_DBG_ALARM_N];
    char age[12], name[16], aux[20];
    prv_age(age, sizeof(age), v->now, e->when);
    ROW(l, age, "%03x %s", (unsigned)e->type, prv_alarm_name(e->type, name, sizeof(name)));
    prv_hex(aux, sizeof(aux), e->aux, e->aux_len);
    if (e->type == 0x321 && e->aux_len > 0 && minimed_annunciation_wait_text(e->aux[0]))
      ROW(l, "  wait", "%s", minimed_annunciation_wait_text(e->aux[0]));
    ROW(l, "  status", "%02x%s aux %s", e->status, e->silenced ? " quiet" : "",
        e->aux_len ? aux : "-");
  }
}

static void prv_page_timeline(const MinimedDbgView *v, Lines *l) {
  const MinimedDebug *d = &v->d;
  if (d->tl_n == 0) {
    ROW(l, "Timeline", "nothing yet");
    return;
  }
  for (uint8_t i = 0; i < d->tl_n; i++) {
    const MinimedDbgEvent *e = &d->tl[(d->tl_head + MINIMED_DBG_TL_N - 1 - i) % MINIMED_DBG_TL_N];
    char age[12], from[5], to[5], name[16];
    prv_age(age, sizeof(age), v->now, e->when);
    switch (e->kind) {
      case MinimedDbgTlMsg:
        ROW(l, age, "msg %s > %s", minimed_debug_msg_name(e->a), minimed_debug_msg_name(e->b));
        break;
      case MinimedDbgTlConn:
        prv_conn_text(from, e->a);
        prv_conn_text(to, e->b);
        ROW(l, age, "conn %s > %s", from, to);
        break;
      case MinimedDbgTlBgInvalid:
        ROW(l, age, "%s", e->a ? "no glucose" : "glucose again");
        break;
      case MinimedDbgTlMarker:
        ROW(l, age, "%s", e->a ? "records w/o SG begin" : "records w/o SG end");
        break;
      case MinimedDbgTlAlarm: {
        const uint16_t type = (uint16_t)(e->a | (e->b << 8));
        ROW(l, age, "alarm %s", prv_alarm_name(type, name, sizeof(name)));
        break;
      }
      default:
        ROW(l, age, "?");
        break;
    }
  }
}

static void prv_page_session(const MinimedDbgView *v, Lines *l) {
  char buf[16];
  if (v->sensor_start) {
    prv_age(buf, sizeof(buf), v->now, v->sensor_start);
    ROW(l, "Started", "%s ago", buf);
  } else {
    ROW(l, "Started", "-");
  }
  if (v->sensor_end) {
    if (v->sensor_end > v->now) {
      prv_age(buf, sizeof(buf), v->sensor_end, v->now);
      ROW(l, "Ends", "in %s", buf);
    } else {
      prv_age(buf, sizeof(buf), v->now, v->sensor_end);
      ROW(l, "Ended", "%s ago", buf);
    }
  } else {
    ROW(l, "Ends", "-");
  }
  if (v->gst_batt_pct != MINIMED_DBG_UNKNOWN)
    ROW(l, "Transmitter", "%u %%", (unsigned)v->gst_batt_pct);
  else
    ROW(l, "Transmitter", "-");
  if (v->pump_batt_pct != MINIMED_DBG_UNKNOWN)
    ROW(l, "Pump battery", "%u %%", (unsigned)v->pump_batt_pct);
  else
    ROW(l, "Pump battery", "-");
}

static const char *const s_raw_names[MinimedDbgRawCount] = {
  "CGM status",  "CGM feature", "Run time",    "0x0202 exp", "0x0200",
  "0x0201 conn", "0x0203 cal",  "0x0204 next", "0x0205 algo"
};

// Algorithm Data (0x0205): flags, then the sensor error word and the change-sensor error word
// when the flags say so. The layout is the OpenGuardian reading and not confirmed.
static void prv_algorithm_rows(const MinimedDbgRaw *r, Lines *l) {
  if (r->len < 1)
    return;
  const uint8_t flags = r->data[0];
  size_t off = 1;
  char bits[32];
  if ((flags & 0x01) && off + 2 <= r->len) {
    prv_bits(bits, sizeof(bits), prv_u16(r->data + off), s_sensor_err_bits, 16);
    ROW(l, "  sensor err", "%s", bits);
    off += 2;
  }
  if ((flags & 0x02) && off + 2 <= r->len) {
    prv_bits(bits, sizeof(bits), prv_u16(r->data + off), s_change_err_bits, 16);
    ROW(l, "  change err", "%s", bits);
  }
}

static void prv_page_extra(const MinimedDbgView *v, Lines *l) {
  for (int id = 0; id < MinimedDbgRawCount; id++) {
    const MinimedDbgRaw *r = &v->d.raw[id];
    if (r->when == 0) {
      ROW(l, s_raw_names[id], "not read");
      continue;
    }
    if (r->err == MINIMED_DBG_ABSENT) {
      ROW(l, s_raw_names[id], "not on the pump");
      continue;
    }
    if (r->err != 0 && r->len == 0) {
      ROW(l, s_raw_names[id], "error 0x%04x", (unsigned)r->err);
      continue;
    }
    char hex[24];
    prv_hex(hex, sizeof(hex), r->data, r->len > 10 ? 10 : r->len);
    ROW(l, s_raw_names[id], "%c %u: %s", r->decrypted ? 'd' : 'p', (unsigned)r->len,
        r->len ? hex : "empty");
    if (id == MinimedDbgRawAlgorithm)
      prv_algorithm_rows(r, l);
  }
}

static void prv_page_link(const MinimedDbgView *v, Lines *l) {
  const MinimedDebug *d = &v->d;
  char age[12];
  ROW(l, "Link", "%s, mtu %u", v->link_alive ? "up" : "GONE", (unsigned)v->mtu);
  ROW(l, "Push mode", "%s", v->push_mode ? "yes" : "no");
  ROW(l, "Pushes", "%u", (unsigned)d->n_push);
  if (d->push_n > 0) {
    const MinimedDbgPush *e =
        &d->push[(d->push_head + MINIMED_DBG_PUSH_N - 1) % MINIMED_DBG_PUSH_N];
    prv_age(age, sizeof(age), v->now, e->when);
    ROW(l, "Last push", "%s ago", age);
  }
  prv_age(age, sizeof(age), v->now, v->last_traffic);
  ROW(l, "Last traffic", "%s ago", age);
  ROW(l, "Decrypt fail", "%u", (unsigned)d->n_decrypt_fail);
  ROW(l, "GATT errors", "%u", (unsigned)d->n_gatt_err);
  ROW(l, "Heap free", "%lu B", (unsigned long)v->heap_free);
  ROW(l, "Heap block", "%lu B", (unsigned long)v->heap_max_free);
}

const char *minimed_debug_page_name(MinimedDbgPage page) {
  static const char *const names[MinimedDbgPageCount] = {"State",   "CGM record",  "SG history",
                                                         "Pushes",  "Alarms",      "Timeline",
                                                         "Session", "Extra reads", "Link"};
  return (unsigned)page < MinimedDbgPageCount ? names[page] : "?";
}

int minimed_debug_page_lines(const MinimedDbgView *view, MinimedDbgPage page, MinimedDbgLine *out,
                             int max) {
  Lines l = {.out = out, .n = 0, .max = max};
  switch (page) {
    case MinimedDbgPageState:
      prv_page_state(view, &l);
      break;
    case MinimedDbgPageCgm:
      prv_page_cgm(view, &l);
      break;
    case MinimedDbgPageSg:
      prv_page_sg(view, &l);
      break;
    case MinimedDbgPagePush:
      prv_page_push(view, &l);
      break;
    case MinimedDbgPageAlarm:
      prv_page_alarm(view, &l);
      break;
    case MinimedDbgPageTimeline:
      prv_page_timeline(view, &l);
      break;
    case MinimedDbgPageSession:
      prv_page_session(view, &l);
      break;
    case MinimedDbgPageExtra:
      prv_page_extra(view, &l);
      break;
    case MinimedDbgPageLink:
      prv_page_link(view, &l);
      break;
    default:
      break;
  }
  return l.n;
}
