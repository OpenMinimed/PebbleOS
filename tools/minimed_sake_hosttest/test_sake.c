// Host verification for the SAKE C port. Builds with plain gcc, no watch.
//
//   Section 1: AES-128 (FIPS-197) + AES-CMAC (RFC 4493) known-answer tests.
//   Section 2: replay OpenMinimed's captured 780G pairing trace through the
//              server state machine with the capture's RNG values injected,
//              and assert msg0/msg2/msg4 are byte-identical and the handshake
//              completes against the pump's real recorded msg1/msg3/msg5.
#include "minimed_annunciation.h"
#include "minimed_basal_iob.h"
#include "minimed_days.h"
#include "minimed_debug.h"
#include "minimed_expiry_alert.h"
#include "minimed_export.h"
#include "minimed_gauge.h"
#include "minimed_glucose_announce.h"
#include "minimed_glucose_format.h"
#include "minimed_graph.h"
#include "minimed_history.h"
#include "minimed_hypo.h"
#include "minimed_idd_flags.h"
#include "minimed_inventory.h"
#include "minimed_iob.h"
#include "minimed_meal.h"
#include "minimed_predict.h"
#include "minimed_predict_model.h"
#include "minimed_sake_aes.h"
#include "minimed_sake_crypto.h"
#include "minimed_sensor_reminder.h"
#include "minimed_set_reminder.h"
#include "minimed_stats.h"
#include "minimed_status.h"
#include "pebble_glucose_protocol.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_pass, g_fail;

static void check(const char *label, int ok) {
  printf("    [%s] %s\n", ok ? "PASS" : "FAIL", label);
  if (ok)
    g_pass++;
  else
    g_fail++;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static size_t unhex(const char *hex, uint8_t *out) {
  size_t n = 0;
  while (hex[0] && hex[1]) {
    out[n++] = (uint8_t)((hexval(hex[0]) << 4) | hexval(hex[1]));
    hex += 2;
  }
  return n;
}

static void print_hex(const char *label, const uint8_t *b, size_t n) {
  printf("    %s", label);
  for (size_t i = 0; i < n; i++)
    printf("%02x", b[i]);
  printf("\n");
}

// A deterministic RNG that dispenses a preloaded byte queue (for capture replay).
typedef struct {
  const uint8_t *buf;
  size_t len, pos;
} queued_rng;
static void queued_rng_fn(void *ud, uint8_t *out, size_t n) {
  queued_rng *q = ud;
  for (size_t i = 0; i < n; i++)
    out[i] = q->pos < q->len ? q->buf[q->pos++] : 0;
}

// Declarations of the internal primitives we KAT (also compiled into sake.c).
extern void sake_cmac_test(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t *out,
                           size_t mac_len);
extern void sake_seqcrypt_encrypt_test(sake_seqcrypt *sc, const uint8_t *pt, size_t n,
                                       uint8_t *out);
extern bool sake_seqcrypt_decrypt_test(sake_seqcrypt *sc, const uint8_t *msg, size_t m,
                                       uint8_t *out, size_t *out_len);

// --- Section 1: primitive KATs -------------------------------------------

static void section_primitives(void) {
  printf("[1] AES-128 + AES-CMAC known-answer tests\n");

  // FIPS-197 AES-128 vector.
  uint8_t key[16], pt[16], ct[16], buf[16];
  unhex("000102030405060708090a0b0c0d0e0f", key);
  unhex("00112233445566778899aabbccddeeff", pt);
  unhex("69c4e0d86a7b0430d8cdb78070b4c55a", ct);
  sake_aes_ctx ctx;
  sake_aes_init(&ctx, key);
  sake_aes_encrypt_block(&ctx, pt, buf);
  check("AES-128 encrypt matches FIPS-197", memcmp(buf, ct, 16) == 0);
  sake_aes_decrypt_block(&ctx, ct, buf);
  check("AES-128 decrypt matches FIPS-197", memcmp(buf, pt, 16) == 0);

  // RFC 4493 AES-CMAC vectors (key 2b7e...).
  uint8_t ck[16];
  unhex("2b7e151628aed2a6abf7158809cf4f3c", ck);
  uint8_t msg[64], want[16], got[16];

  sake_cmac_test(ck, msg, 0, got, 16);
  unhex("bb1d6929e95937287fa37d129b756746", want);
  check("CMAC(len=0) matches RFC 4493", memcmp(got, want, 16) == 0);

  unhex("6bc1bee22e409f96e93d7e117393172a", msg);
  sake_cmac_test(ck, msg, 16, got, 16);
  unhex("070a16b46b4d4144f79bdd9dd04a287c", want);
  check("CMAC(len=16) matches RFC 4493", memcmp(got, want, 16) == 0);

  size_t ml = unhex(
      "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
      "30c81c46a35ce411",
      msg);
  sake_cmac_test(ck, msg, ml, got, 16);
  unhex("dfa66747de9ae63030ca32611497c827", want);
  check("CMAC(len=40) matches RFC 4493", memcmp(got, want, 16) == 0);
  printf("\n");
}

// --- Section 2: captured 780G trace replay --------------------------------

// OpenMinimed public constants (pysake/constants.py, KEYDB_PUMP_EXTRACTED +
// __PUMP_TEST_MSGS_1, the 780g_pairing_with_mobile capture).
static const char *KEYDB_HEX =
    "f75995e70401011bc1bf7cbf36fa1e2367d795ff09211903da6afbe986b650f1"
    "4179c0e6852e0ce393781078ffc6f51919e2eaefbde69b8eca21e41ab59b881a"
    "0bea0286ea91dc7582a86a714e1737f558f0d66dc1895c";
static const char *MSG_HEX[6] = {
  "0401e2f09017a98f9f01cc56492fbacd4576e92b", // msg0 server -> pump
  "42060e9f344e9312016ee8854d357f659b6b00ba", // msg1 pump -> server
  "fdeeb13d04c3f18d272630ebeabe7c3a4d4d27b9", // msg2 server -> pump
  "c02cec4ffb99affcb553a10fa6c55bb13d9fbacf", // msg3 pump -> server
  "157d8e90214418a0e3d5f0517eebf4a82e00c02e", // msg4 server -> pump
  "9b36f393b296fa84a757809859fc84a5c300d59b", // msg5 pump -> server
};
static const uint8_t CAPTURED_MSG4_PAD = 0xf7;

static void section_captured_trace(void) {
  printf("[2] SAKE handshake vs captured 780G pump trace (watch = MOBILE_APPLICATION)\n");

  uint8_t kdb[128];
  size_t kdb_len = unhex(KEYDB_HEX, kdb);
  sake_keydb db;
  check("key database parses + CRC validates", sake_keydb_parse(&db, kdb, kdb_len));
  check("local device type is MOBILE_APPLICATION",
        db.local_device_type == SAKE_DEV_MOBILE_APPLICATION);
  check("remote device type is INSULIN_PUMP",
        db.n_remotes == 1 && db.remote_device_type[0] == SAKE_DEV_INSULIN_PUMP);

  uint8_t msg[6][SAKE_MSG_SIZE];
  for (int i = 0; i < 6; i++)
    unhex(MSG_HEX[i], msg[i]);

  // Replay the random fields the phone chose in the capture: msg0 filler (18B),
  // server key material (8B), server nonce (4B), then msg4 pad byte.
  uint8_t rng_buf[31];
  memcpy(rng_buf + 0, msg[0] + 2, 18);
  memcpy(rng_buf + 18, msg[2] + 8, 8);
  memcpy(rng_buf + 26, msg[2] + 16, 4);
  rng_buf[30] = CAPTURED_MSG4_PAD;
  queued_rng q = {rng_buf, sizeof(rng_buf), 0};

  sake_server s;
  sake_server_init(&s, &db, SAKE_DEV_MOBILE_APPLICATION, queued_rng_fn, &q);

  uint8_t out[SAKE_MSG_SIZE];
  sake_result r;
  uint8_t zeros[SAKE_MSG_SIZE] = {0};

  r = sake_server_handshake(&s, zeros, out);
  check("stage 0: wake-up (20 zeros) -> msg0 emitted", r == SAKE_RESULT_MSG);
  check("msg0 byte-identical to capture", memcmp(out, msg[0], 20) == 0);
  print_hex("msg0 = ", out, 20);

  r = sake_server_handshake(&s, msg[1], out);
  check("stage 1: pump msg1 -> msg2 emitted", r == SAKE_RESULT_MSG);
  check("msg2 byte-identical to capture", memcmp(out, msg[2], 20) == 0);
  print_hex("msg2 = ", out, 20);

  r = sake_server_handshake(&s, msg[3], out);
  check("stage 3: pump msg3 auth verified -> msg4 emitted", r == SAKE_RESULT_MSG);
  check("msg4 byte-identical to capture (with captured pad 0xf7)", memcmp(out, msg[4], 20) == 0);
  print_hex("msg4 = ", out, 20);

  r = sake_server_handshake(&s, msg[5], out);
  check("stage 5: pump msg5 permit verified -> handshake DONE", r == SAKE_RESULT_DONE);
  check("server reached stage 6 (complete)", sake_server_is_complete(&s));

  print_hex("session key derived: ", s.server_crypt.key, 16);
  print_hex("session nonce:       ", s.server_crypt.nonce, 8);

  // Negative test: a tampered msg3 auth tag must be rejected.
  {
    queued_rng q2 = {rng_buf, sizeof(rng_buf), 0};
    sake_server s2;
    sake_server_init(&s2, &db, SAKE_DEV_MOBILE_APPLICATION, queued_rng_fn, &q2);
    sake_server_handshake(&s2, zeros, out);
    sake_server_handshake(&s2, msg[1], out);
    uint8_t bad3[SAKE_MSG_SIZE];
    memcpy(bad3, msg[3], 20);
    bad3[0] ^= 0x01;
    r = sake_server_handshake(&s2, bad3, out);
    check("tampered msg3 auth tag is rejected", r == SAKE_RESULT_ERR);
  }
  printf("\n");
}

// --- Section 3: SeqCrypt post-handshake session cipher --------------------

static void section_seqcrypt(void) {
  printf("[3] SeqCrypt session cipher (post-handshake read/write layer)\n");

  uint8_t key[16], nonce[8], pt[17];
  unhex("00112233445566778899aabbccddeeff", key);
  unhex("a1b2c3d4e5f60718", nonce);
  size_t ptlen = unhex("48656c6c6f2c2053414b65212121212121", pt); // "Hello, SAKe!!!!!!"

  // Deterministic KAT vector (seq 0) — its exact ciphertext is cross-checked
  // against pysake's SeqCrypt in the interop step below.
  sake_seqcrypt tx = {0}, rx = {0};
  memcpy(tx.key, key, 16);
  memcpy(tx.nonce, nonce, 8);
  tx.seq = 0;
  memcpy(rx.key, key, 16);
  memcpy(rx.nonce, nonce, 8);
  rx.seq = 0;

  uint8_t frame[SAKE_MSG_SIZE + 8];
  sake_seqcrypt_encrypt_test(&tx, pt, ptlen, frame);
  check("encrypt advances tx seq by 2", tx.seq == 2);
  check("ciphertext differs from plaintext", memcmp(frame, pt, ptlen) != 0);
  print_hex("seqcrypt KAT (key=0011..,nonce=a1b2..,seq=0): ", frame, ptlen + 3);

  uint8_t rec[SAKE_MSG_SIZE + 8];
  size_t reclen = 0;
  check("decrypt recovers plaintext",
        sake_seqcrypt_decrypt_test(&rx, frame, ptlen + 3, rec, &reclen) && reclen == ptlen &&
            memcmp(rec, pt, ptlen) == 0);
  check("decrypt advances rx seq by 2", rx.seq == 2);

  // Tamper: flip a MAC byte -> must be rejected.
  uint8_t bad[SAKE_MSG_SIZE + 8];
  memcpy(bad, frame, ptlen + 3);
  bad[ptlen + 3 - 1] ^= 0x01;
  sake_seqcrypt rx2 = {0};
  memcpy(rx2.key, key, 16);
  memcpy(rx2.nonce, nonce, 8);
  check("tampered frame is rejected",
        !sake_seqcrypt_decrypt_test(&rx2, bad, ptlen + 3, rec, &reclen));

  // Multi-frame stream: three sequential frames recovered in order (seq 0,2,4).
  sake_seqcrypt stx = {0}, srx = {0};
  memcpy(stx.key, key, 16);
  memcpy(stx.nonce, nonce, 8);
  memcpy(srx.key, key, 16);
  memcpy(srx.nonce, nonce, 8);
  int stream_ok = 1;
  uint8_t last_frame[SAKE_MSG_SIZE + 8];
  size_t last_len = 0;
  for (int i = 0; i < 3; i++) {
    uint8_t msg[8] = {(uint8_t)i, 1, 2, 3, 4, 5, 6, 7};
    uint8_t f[SAKE_MSG_SIZE + 8];
    sake_seqcrypt_encrypt_test(&stx, msg, 8, f);
    memcpy(last_frame, f, 11);
    last_len = 11;
    uint8_t d[SAKE_MSG_SIZE + 8];
    size_t dl = 0;
    if (!sake_seqcrypt_decrypt_test(&srx, f, 11, d, &dl) || dl != 8 || memcmp(d, msg, 8) != 0) {
      stream_ok = 0;
    }
  }
  check("in-order multi-frame stream round-trips (seq advances)", stream_ok);

  // Sequence delta: a fresh receiver decoding the 3rd frame (seq 4) must use the
  // wire delta byte to jump ahead — exercises the d = seq_byte - rx_seq/2 path.
  sake_seqcrypt jrx = {0};
  memcpy(jrx.key, key, 16);
  memcpy(jrx.nonce, nonce, 8);
  uint8_t jd[SAKE_MSG_SIZE + 8];
  size_t jdl = 0;
  check("receiver jumps to a later sequence via wire delta byte",
        sake_seqcrypt_decrypt_test(&jrx, last_frame, last_len, jd, &jdl) && jrx.seq == 6);
  printf("\n");
}

// --- Section 4: IOB medfloat32 decode + SRCP 0x03FC parse -----------------
// Vectors from OpenMinimed's Kotlin unit tests (MedtronicCodecMedFloat32Test /
// IddStatusReaderTest); the 1.4 IU frame is confirmed against a live 780G. This pins minimed_iob.c
// before it ever flashes.

static void section_iob(void) {
  printf("[4] IOB medfloat32 decode + SRCP 0x03FC parse\n");
  int32_t mu = 0;

  check("medfloat32 0xfa155cc0 -> 1400 mU (1.4 IU)",
        minimed_iob_decode_medfloat32_mu(0xfa155cc0u, &mu) && mu == 1400);
  check("medfloat32 0xfb280de8 -> 26250 mU (26.25)",
        minimed_iob_decode_medfloat32_mu(0xfb280de8u, &mu) && mu == 26250);
  check("medfloat32 0 -> 0 mU", minimed_iob_decode_medfloat32_mu(0u, &mu) && mu == 0);
  check("medfloat32 0x000000c8 -> 200000 mU (200 IU, decode is faithful)",
        minimed_iob_decode_medfloat32_mu(0x000000c8u, &mu) && mu == 200000);

  uint8_t body[16];
  size_t n = unhex("fc0300c05c15fa", body); // live-confirmed IOB response = 1.4 IU
  check("parse IOB response 'fc0300c05c15fa' -> 1400 mU",
        minimed_iob_parse_response(body, (uint16_t)n, &mu) && mu == 1400);

  n = unhex("fc0300c8000000", body); // 200 IU -> rejected by the 0..100 IU plausibility gate
  check("parse rejects out-of-range 200 IU", !minimed_iob_parse_response(body, (uint16_t)n, &mu));

  n = unhex("fb0300c05c15fa", body); // wrong opcode (0x03fb)
  check("parse rejects wrong opcode", !minimed_iob_parse_response(body, (uint16_t)n, &mu));

  n = unhex("fc0300c05c15", body); // 6 bytes < MIN_BODY_SIZE(7)
  check("parse rejects short body", !minimed_iob_parse_response(body, (uint16_t)n, &mu));
  printf("\n");
}

// --- Section 5: graph history buffer + wire encoding ----------------------
// Live readings append; the pump's event log fills in the past on connect. The awkward cases are
// all about keeping the array strictly ascending (the offset-from-oldest wire format cannot express
// anything else) and aging points out of the window.

#define T0     1800000000u // arbitrary epoch base for readable arithmetic
#define MIN(m) ((m) * 60u)

static uint16_t g_blob_len;
static uint8_t g_blob[MINIMED_GRAPH_BLOB_MAX];

static uint16_t blob_count(void) {
  return (uint16_t)(g_blob[4] | (g_blob[5] << 8));
}
static uint32_t blob_ref(void) {
  return (uint32_t)g_blob[0] | ((uint32_t)g_blob[1] << 8) | ((uint32_t)g_blob[2] << 16) |
         ((uint32_t)g_blob[3] << 24);
}
static uint16_t blob_offset(int i) {
  return (uint16_t)(g_blob[6 + 2 * i] | (g_blob[7 + 2 * i] << 8));
}
static uint8_t blob_bg(int i) {
  return g_blob[6 + 2 * blob_count() + i];
}

static void section_graph(void) {
  printf("[5] Graph history buffer + wire encoding\n");
  MinimedGraph g = {0};

  check("empty graph serializes to nothing",
        minimed_graph_serialize(&g, MINIMED_GRAPH_MAX_HOURS * 60 * 60, g_blob) == 0);

  minimed_graph_add(&g, T0, 100);
  minimed_graph_add(&g, T0 + MIN(5), 110);
  minimed_graph_add(&g, T0 + MIN(10), 121);
  g_blob_len = minimed_graph_serialize(&g, MINIMED_GRAPH_MAX_HOURS * 60 * 60, g_blob);
  check("3 points -> 6 + 3N bytes", g_blob_len == 6 + 3 * 3);
  check("count field is 3", blob_count() == 3);
  check("ref timestamp is the oldest point", blob_ref() == T0);
  check("offsets are minutes from ref",
        blob_offset(0) == 0 && blob_offset(1) == 5 && blob_offset(2) == 10);
  // mg/dL / 2, rounded: 100 -> 50, 110 -> 55, 121 -> 61.
  check("bg values are mg/dL/2, rounded", blob_bg(0) == 50 && blob_bg(1) == 55 && blob_bg(2) == 61);

  check("negative reading is ignored", (minimed_graph_add(&g, T0 + MIN(15), -1), g.count == 3));
  check("out-of-range reading clamps to 255",
        (minimed_graph_add(&g, T0 + MIN(15), 900), g.bg[3] == 255));

  // A point exactly WINDOW old ages out; the window is a half-open interval.
  MinimedGraph w = {0};
  minimed_graph_add(&w, T0, 100);
  minimed_graph_add(&w, T0 + MINIMED_GRAPH_RETENTION_SECS, 120);
  check("point exactly one window old is dropped", w.count == 1 && w.bg[0] == 60);

  // Overflow: feed more points than the buffer holds. Spacing must be >= 1 min or the /60 in the
  // wire encoding collapses every offset to 0 and the ascending check below proves nothing --
  // 4 min keeps the points inside the retention window, so eviction is by capacity.
  MinimedGraph f = {0};
  const int n_fill = MINIMED_GRAPH_MAX_POINTS + 10;
  for (int i = 0; i < n_fill; i++) {
    minimed_graph_add(&f, T0 + MIN(4 * i), (int32_t)(100 + i));
  }
  check("buffer caps at MAX_POINTS", f.count == MINIMED_GRAPH_MAX_POINTS);
  check("oldest points are the ones evicted", f.ts[0] == T0 + MIN(4 * 10));
  check("newest point is retained", f.ts[f.count - 1] == T0 + MIN(4 * (n_fill - 1)));

  // A requested one-hour window includes the fixed 30-minute margin, but not older points.
  MinimedGraph filtered = {0};
  minimed_graph_add(&filtered, T0, 100);
  minimed_graph_add(&filtered, T0 + MIN(30), 110);
  minimed_graph_add(&filtered, T0 + MIN(60), 120);
  minimed_graph_add(&filtered, T0 + MIN(90), 130);
  minimed_graph_add(&filtered, T0 + MIN(120), 140);
  g_blob_len = minimed_graph_serialize(&filtered, 60 * 60, g_blob);
  check("zero graph window serializes to nothing",
        minimed_graph_serialize(&filtered, 0, g_blob) == 0);
  check("graph window includes margin", g_blob_len == 6 + 3 * 4 && blob_ref() == T0 + MIN(30));
  check("graph window keeps newest points", blob_count() == 4 && blob_bg(3) == 70);

  // Clock stepping backwards (time sync / DST) must not produce an unsortable array.
  MinimedGraph b = {0};
  minimed_graph_add(&b, T0 + MIN(60), 100);
  minimed_graph_add(&b, T0 + MIN(65), 110);
  minimed_graph_add(&b, T0 + MIN(10), 120); // jumped back an hour
  check("backwards clock discards the now-future points", b.count == 1 && b.ts[0] == T0 + MIN(10));

  // A duplicate timestamp would encode two points at the same x; treat it as a replacement.
  MinimedGraph d = {0};
  minimed_graph_add(&d, T0, 100);
  minimed_graph_add(&d, T0, 140);
  check("duplicate timestamp replaces rather than duplicates", d.count == 1 && d.bg[0] == 70);

  // Serialized offsets must stay ascending across a full buffer -- this is what the watchface
  // relies on to draw a left-to-right trace.
  g_blob_len = minimed_graph_serialize(&f, MINIMED_GRAPH_MAX_HOURS * 60 * 60, g_blob);
  // Guard the guard: with sub-minute spacing every offset encodes to 0 and the ascending check
  // below can't fail for any implementation. Assert the offsets actually differ first.
  check("fill spacing yields distinct offsets", blob_offset(1) > blob_offset(0));
  int ascending = 1;
  for (int i = 1; i < blob_count(); i++) {
    if (blob_offset(i) <= blob_offset(i - 1))
      ascending = 0;
  }
  check("full-buffer offsets are strictly ascending", ascending);
  check("full-buffer blob length matches count", g_blob_len == 6 + 3 * MINIMED_GRAPH_MAX_POINTS);
  printf("\n");
}

// --- Section 6: IDD Status Changed flags (parse + Reset Status encode) -----
// The 0x101 flag field is self-extending: LE 16-bit blocks, bit 15/31 of a block = "another
// block follows" (Documentation/idd-service.md). parse returns the raw word INCLUDING the
// continuation bits (the bridge echoes them back to Reset Status verbatim); encode recomputes
// them from the width, because pending resets accumulate as a union whose observations may have
// had different widths.

// --- Section 5b: backfill of past readings from the pump's event log -------
static void section_backfill(void) {
  MinimedGraph g = {0};
  minimed_graph_add(&g, T0 + MIN(60), 100); // live reading
  minimed_graph_insert_past(&g, T0 + MIN(50), 90);
  minimed_graph_insert_past(&g, T0 + MIN(30), 80);
  minimed_graph_insert_past(&g, T0 + MIN(40), 84);
  check("past points land in order", g.count == 4 && g.ts[0] == T0 + MIN(30) &&
                                         g.ts[1] == T0 + MIN(40) && g.ts[2] == T0 + MIN(50) &&
                                         g.ts[3] == T0 + MIN(60));
  check("past point values follow their timestamps",
        g.bg[0] == 40 && g.bg[1] == 42 && g.bg[2] == 45 && g.bg[3] == 50);

  // The live reading was stamped on arrival, so its backfilled twin is a minute or so off.
  minimed_graph_insert_past(&g, T0 + MIN(60) - 70, 100);
  minimed_graph_insert_past(&g, T0 + MIN(50) + 60, 91);
  check("near-duplicates are dropped", g.count == 4);
  minimed_graph_insert_past(&g, T0 + MIN(20), -1);
  check("negative mg/dL is ignored", g.count == 4);

  MinimedGraph e = {0};
  minimed_graph_insert_past(&e, T0, 100);
  check("insert into an empty graph works", e.count == 1 && e.ts[0] == T0);

  MinimedGraph w = {0};
  minimed_graph_add(&w, T0 + MINIMED_GRAPH_RETENTION_SECS + MIN(10), 100);
  minimed_graph_insert_past(&w, T0, 100);
  check("a point older than the window is dropped", w.count == 1);

  // Full buffer: room is made from the oldest end, but never for a point older than everything.
  MinimedGraph f = {0};
  for (int i = 0; i < MINIMED_GRAPH_MAX_POINTS; i++) {
    minimed_graph_add(&f, T0 + 299u * i, 100);
  }
  const uint32_t oldest = f.ts[0];
  minimed_graph_insert_past(&f, oldest - MIN(3), 100);
  check("full graph ignores a point older than all",
        f.count == MINIMED_GRAPH_MAX_POINTS && f.ts[0] == oldest);
  minimed_graph_insert_past(&f, f.ts[5] + 150, 100);
  bool ascending = true;
  for (int i = 1; i < f.count; i++)
    ascending &= f.ts[i] > f.ts[i - 1];
  check("full graph inserts in the middle and stays ascending",
        f.count == MINIMED_GRAPH_MAX_POINTS && ascending && f.ts[0] > oldest);

  // Real records from a pump's event log (database/history.db): the 03:38 reference time, the
  // two samples logged together at 03:47:46 (offsets 4 and 9, so 5 min apart), and the next one.
  static const uint8_t ref0338[] = {0x0e, 0xf0, 0x32, 0x4d, 0x0b, 0x00, 0x10, 0x0e,
                                    0x3c, 0xea, 0x07, 0x06, 0x1a, 0x03, 0x26, 0x00};
  static const uint8_t sg_a[] = {0x0c, 0xf0, 0x3b, 0x4d, 0x0b, 0x00, 0x4a, 0x02,
                                 0x04, 0x00, 0x36, 0x00, 0xf1, 0x04, 0xc7, 0xff};
  static const uint8_t sg_b[] = {0x0c, 0xf0, 0x3d, 0x4d, 0x0b, 0x00, 0x4a, 0x02,
                                 0x09, 0x00, 0x47, 0x00, 0xe6, 0x05, 0xc7, 0xff};
  static const uint8_t sg_c[] = {0x0c, 0xf0, 0x3f, 0x4d, 0x0b, 0x00, 0x6f, 0x03,
                                 0x0e, 0x00, 0x4c, 0x00, 0x89, 0x06, 0xc8, 0xff};
  static const uint8_t sg_below[] = {0x0c, 0xf0, 0x5b, 0x4d, 0x0b, 0x00, 0x16, 0x01,
                                     0x04, 0x00, 0x0d, 0x03, 0x72, 0x04, 0xcc, 0xff};
  MinimedHistRef ref;
  MinimedHistSg a, b, c2, bl;
  check("real reference time parses",
        minimed_history_parse_ref_time(ref0338, sizeof(ref0338), &ref) && ref.seq == 740658);
  check("real SG records parse", minimed_history_parse_sg(sg_a, sizeof(sg_a), &a) &&
                                     minimed_history_parse_sg(sg_b, sizeof(sg_b), &b) &&
                                     minimed_history_parse_sg(sg_c, sizeof(sg_c), &c2) &&
                                     minimed_history_parse_sg(sg_below, sizeof(sg_below), &bl));
  check("real SG values", a.sg == 54 && b.sg == 71 && c2.sg == 76 && a.offset_min == 4 &&
                              b.offset_min == 9 && c2.offset_min == 14);
  check("real SG records carry the ISIG and the V counter",
        a.has_isig && a.isig == 1265 && a.v_counter == -57 && bl.sg == 0x030d && bl.isig == 1138 &&
            bl.v_counter == -52);
  check("samples logged together are 5 min apart by their offsets",
        minimed_history_sg_secs(&ref, &b) - minimed_history_sg_secs(&ref, &a) == 300 &&
            minimed_history_sg_secs(&ref, &c2) - minimed_history_sg_secs(&ref, &b) == 300);
  // 03:38:00 + 4 min = 03:42:00, against the same day's midnight.
  MinimedHistRef midnight = ref;
  static const uint8_t ref0000[] = {0x0e, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x3c, 0xea, 0x07, 0x06, 0x1a, 0x00, 0x00, 0x00};
  check("reference time decodes the date",
        minimed_history_parse_ref_time(ref0000, sizeof(ref0000), &midnight) &&
            ref.secs - midnight.secs == 3 * 3600 + 38 * 60);
  static const uint8_t ref_prev_day[] = {0x0e, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x3c, 0xea, 0x07, 0x06, 0x19, 0x17, 0x26, 0x00};
  MinimedHistRef prev;
  check("reference time spans midnight",
        minimed_history_parse_ref_time(ref_prev_day, sizeof(ref_prev_day), &prev) &&
            midnight.secs - prev.secs == 22 * 60);
  static const uint8_t ref_bad[] = {0x0e, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x3c, 0xea, 0x07, 0x0d, 0x1a, 0x03, 0x26, 0x00};
  check("reference time with month 13 is rejected",
        !minimed_history_parse_ref_time(ref_bad, sizeof(ref_bad), &prev));
  check("an SG record is not a reference time",
        !minimed_history_parse_ref_time(sg_a, sizeof(sg_a), &prev));
  check("off-scale side of an SG code",
        minimed_history_sg_edge(MINIMED_HIST_SG_BELOW) == 1 &&
            minimed_history_sg_edge(MINIMED_HIST_SG_ABOVE) == 2 &&
            minimed_history_sg_edge(MINIMED_HIST_SG_UPDATING) == 0 &&
            minimed_history_sg_edge(MINIMED_HIST_SG_STARTING) == 0 &&
            minimed_history_sg_edge(141) == 0);
  check("the real below-range record reports the below side", minimed_history_sg_edge(bl.sg) == 1);
  check("real below-range sample maps to the floor",
        minimed_history_sg_to_mgdl(bl.sg, 50, 400) == 50);

  // Current Time (0x2A2B): 2026-09-28 23:39:50, then day of week, fractions, adjust reason.
  const uint8_t cts[] = {0xea, 0x07, 9, 28, 23, 39, 50, 1, 0, 0};
  uint32_t cts_secs = 0;
  MinimedHistRef cts_ref;
  const uint8_t ref_rec[] = {0x0e, 0xf0, 1, 0, 0, 0, 0, 0, 1, 0xea, 0x07, 9, 28, 23, 39, 50};
  check("current time parses onto the history clock",
        minimed_history_parse_current_time(cts, sizeof(cts), &cts_secs) &&
            minimed_history_parse_ref_time(ref_rec, sizeof(ref_rec), &cts_ref) &&
            cts_secs == cts_ref.secs);
  check("current time too short is rejected",
        !minimed_history_parse_current_time(cts, 6, &cts_secs));
  const uint8_t cts_bad[] = {0xea, 0x07, 13, 28, 23, 39, 50};
  check("current time with month 13 is rejected",
        !minimed_history_parse_current_time(cts_bad, sizeof(cts_bad), &cts_secs));

  // History SG records.
  const uint8_t rec[] = {0x0c, 0xf0, 0x39, 0x05, 0x00, 0x00, 0x2a, 0x00,  // type, seq=1337, rel
                         0x31, 0x24, 0x8d, 0x00, 0x11, 0x02, 0x05, 0x00}; // off=9265 sg=141
  MinimedHistSg sg;
  check("SG record parses", minimed_history_parse_sg(rec, sizeof(rec), &sg) && sg.seq == 1337 &&
                                sg.offset_min == 9265 && sg.sg == 141);
  check("SG truncated after the value still parses",
        minimed_history_parse_sg(rec, 12, &sg) && sg.sg == 141 && !sg.has_isig && sg.isig == 0);
  check("SG ISIG and V counter", minimed_history_parse_sg(rec, sizeof(rec), &sg) && sg.has_isig &&
                                     sg.isig == 0x0211 && sg.v_counter == 5);
  check("SG too short is rejected", !minimed_history_parse_sg(rec, 11, &sg));
  uint8_t other[sizeof(rec)];
  for (unsigned i = 0; i < sizeof(rec); i++)
    other[i] = rec[i];
  other[1] = 0xf1;
  check("another event type is not an SG record",
        !minimed_history_parse_sg(other, sizeof(other), &sg));
  check("normal SG maps to itself", minimed_history_sg_to_mgdl(141, 50, 400) == 141);
  check("below-range code maps to the floor",
        minimed_history_sg_to_mgdl(MINIMED_HIST_SG_BELOW, 50, 400) == 50);
  check("above-range code maps to the ceiling",
        minimed_history_sg_to_mgdl(MINIMED_HIST_SG_ABOVE, 50, 400) == 400);
  check("starting/updating/zero yield no sample",
        minimed_history_sg_to_mgdl(MINIMED_HIST_SG_STARTING, 50, 400) == -1 &&
            minimed_history_sg_to_mgdl(MINIMED_HIST_SG_UPDATING, 50, 400) == -1 &&
            minimed_history_sg_to_mgdl(0, 50, 400) == -1);

  // Meal records (0xf005): food amount as a MedFloat16.
  const uint8_t meal[] = {0x05, 0xf0, 0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x2d, 0x00}; // 45 g
  MinimedHistMeal m;
  check("meal record parses",
        minimed_history_parse_meal(meal, sizeof(meal), &m) && m.seq == 16 && m.grams == 45);
  const uint8_t meal_dec[] = {0x05, 0xf0, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7d, 0xf0}; // 12.5
  check("fractional grams round half up",
        minimed_history_parse_meal(meal_dec, sizeof(meal_dec), &m) && m.grams == 13);
  const uint8_t meal_nan[] = {0x05, 0xf0, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x07};
  check("NaN food amount is rejected", !minimed_history_parse_meal(meal_nan, sizeof(meal_nan), &m));
  const uint8_t meal_neg[] = {0x05, 0xf0, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfb, 0x0f};
  check("negative food amount is rejected",
        !minimed_history_parse_meal(meal_neg, sizeof(meal_neg), &m));
  check("meal record too short is rejected", !minimed_history_parse_meal(meal, 9, &m));
  check("an SG record is not a meal", !minimed_history_parse_meal(rec, sizeof(rec), &m));
  const uint8_t meal_zero[] = {0x05, 0xf0, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  check("zero grams parses as zero",
        minimed_history_parse_meal(meal_zero, sizeof(meal_zero), &m) && m.grams == 0);
  // Real Meal records from a pump's event log: 59 g, 65 g, and a zero-carb one.
  static const uint8_t real59[] = {0x05, 0xf0, 0xb1, 0x4d, 0x0b, 0x00, 0x30, 0x0a, 0x3b, 0x00};
  static const uint8_t real65[] = {0x05, 0xf0, 0xc8, 0x4a, 0x0b, 0x00, 0x36, 0x0d, 0x41, 0x00};
  static const uint8_t real0[] = {0x05, 0xf0, 0xbc, 0x4c, 0x0b, 0x00, 0xf4, 0x05, 0x00, 0x00};
  check("real meal records parse",
        minimed_history_parse_meal(real59, sizeof(real59), &m) && m.grams == 59 &&
            minimed_history_parse_meal(real65, sizeof(real65), &m) && m.grams == 65 &&
            minimed_history_parse_meal(real0, sizeof(real0), &m) && m.grams == 0);
  // BG Reading records (0xf007): a fingerstick, an SFLOAT in kg/L. Real records from a pump's
  // event log: 346 mg/dL (0xb15a), 74 mg/dL (0xb04a), and the Calibration Complete (0xf008) that
  // followed the 346, which is not a BG Reading.
  static const uint8_t bg346[] = {0x07, 0xf0, 0x95, 0x3d, 0x0a, 0x00,
                                  0xe5, 0x00, 0x04, 0x00, 0x5a, 0xb1};
  static const uint8_t bg74[] = {0x07, 0xf0, 0xb8, 0x40, 0x0a, 0x00,
                                 0x3a, 0x07, 0x1f, 0x00, 0x4a, 0xb0};
  static const uint8_t cal346[] = {0x08, 0xf0, 0x99, 0x3d, 0x0a, 0x00,
                                   0xf1, 0x00, 0x04, 0x00, 0x5a, 0xb1};
  MinimedHistBgReading bgr;
  check("BG reading record parses to mg/dL",
        minimed_history_parse_bg_reading(bg346, sizeof(bg346), &bgr) && bgr.seq == 671125 &&
            bgr.mgdl == 346);
  check("a second BG reading parses",
        minimed_history_parse_bg_reading(bg74, sizeof(bg74), &bgr) && bgr.mgdl == 74);
  check("a calibration record is not a BG reading",
        !minimed_history_parse_bg_reading(cal346, sizeof(cal346), &bgr));
  check("BG reading too short is rejected", !minimed_history_parse_bg_reading(bg346, 11, &bgr));
  static const uint8_t bg_zero[] = {0x07, 0xf0, 0x01, 0x00, 0x00, 0x00,
                                    0x00, 0x00, 0x00, 0x00, 0x00, 0xb0};
  check("a zero BG reading is rejected",
        !minimed_history_parse_bg_reading(bg_zero, sizeof(bg_zero), &bgr));
  MinimedHistClock bg_clk = {.have_ref = true, .ref = {.seq = 671000, .secs = 829000000}};
  MinimedHistEvent bg_ev;
  check("a BG reading decodes as an event timed by its Relative Offset",
        minimed_history_decode(&bg_clk, bg346, sizeof(bg346), 50, 400, &bg_ev) &&
            bg_ev.kind == MinimedHistEventBgReading && bg_ev.value == 346.0f &&
            bg_ev.secs == 829000000 + 0x00e5);
  check("a calibration record decodes as nothing",
        !minimed_history_decode(&bg_clk, cal346, sizeof(cal346), 50, 400, &bg_ev));
  // Real SG records the pump wrote late, behind a newer Reference Time: their offset is negative.
  static const uint8_t sg_late1[] = {0x0c, 0xf0, 0xca, 0x8c, 0x0a, 0x00, 0xc8, 0x0a,
                                     0xed, 0xff, 0x52, 0x00, 0x1c, 0x07, 0xd5, 0xff};
  static const uint8_t sg_late2[] = {0x0c, 0xf0, 0xd0, 0x8c, 0x0a, 0x00, 0xc8, 0x0a,
                                     0xfc, 0xff, 0x58, 0x00, 0x49, 0x07, 0xd6, 0xff};
  MinimedHistEvent late;
  check("a late SG sample is timed before its Reference Time",
        minimed_history_decode(&bg_clk, sg_late1, sizeof(sg_late1), 50, 400, &late) &&
            late.kind == MinimedHistEventSg && late.mgdl == 82 && late.secs == 829000000 - 19 * 60);
  check("the newest late SG sample is 4 minutes before it",
        minimed_history_decode(&bg_clk, sg_late2, sizeof(sg_late2), 50, 400, &late) &&
            late.mgdl == 88 && late.secs == 829000000 - 4 * 60);
  // Real insulin records from a pump's event log.
  static const uint8_t micro1[] = {0x01, 0xf0, 0xac, 0x4d, 0x0b, 0x00, 0x1d,
                                   0x06, 0x5e, 0x7d, 0x00, 0x00, 0xfd};
  static const uint8_t micro2[] = {0x01, 0xf0, 0xab, 0x4d, 0x0b, 0x00, 0xef,
                                   0x04, 0x5d, 0x40, 0x42, 0x0f, 0xf9};
  static const uint8_t bolus1[] = {0x69, 0x00, 0xb4, 0x4d, 0x0b, 0x00, 0x19, 0x0c, 0x71, 0x00, 0x33,
                                   0xa0, 0x9d, 0x12, 0xfb, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t bolus2[] = {0x69, 0x00, 0xc0, 0x4c, 0x0b, 0x00, 0x41, 0x06, 0x19, 0x00, 0x33,
                                   0xe0, 0xfd, 0x1c, 0xfa, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  static const uint8_t rate1[] = {0x99, 0x00, 0xb4, 0x4c, 0x0b, 0x00, 0x23, 0x05, 0x00,
                                  0x90, 0x05, 0x10, 0xfa, 0x90, 0x05, 0x10, 0xfa};
  MinimedHistInsulin ins;
  check("real microbolus 0.125 U", minimed_history_parse_insulin(micro1, sizeof(micro1), &ins) &&
                                       ins.kind == MinimedHistInsulinMicro &&
                                       ins.amount > 0.1249f && ins.amount < 0.1251f);
  check("real microbolus 0.1 U", minimed_history_parse_insulin(micro2, sizeof(micro2), &ins) &&
                                     ins.amount > 0.0999f && ins.amount < 0.1001f);
  check("real bolus 12.2 U", minimed_history_parse_insulin(bolus1, sizeof(bolus1), &ins) &&
                                 ins.kind == MinimedHistInsulinBolus && ins.amount > 12.19f &&
                                 ins.amount < 12.21f);
  check("real bolus 1.9 U", minimed_history_parse_insulin(bolus2, sizeof(bolus2), &ins) &&
                                ins.amount > 1.89f && ins.amount < 1.91f);
  check("real basal rate 1.05 U/h, profile-set",
        minimed_history_parse_insulin(rate1, sizeof(rate1), &ins) &&
            ins.kind == MinimedHistInsulinBasalRate && ins.amount > 1.049f && ins.amount < 1.051f &&
            !ins.by_algorithm);
  check("a short insulin record is rejected", !minimed_history_parse_insulin(bolus1, 15, &ins));
  check("a non-insulin record is not insulin",
        !minimed_history_parse_insulin(sg_a, sizeof(sg_a), &ins));
  check("history-event flag is bit 7", MINIMED_IDD_FLAG_HISTORY_EVENT == 0x80);
}

static void section_idd_flags(void) {
  printf("--- IDD Status Changed flags ---\n");
  uint8_t out[6];

  // The vector observed on this pump overnight 2026-07-26/27 (.agents/PROGRESS.md item 3b).
  const uint8_t observed[] = {0xef, 0x81, 0x4f, 0x00};
  check("parse of observed HW vector ef814f00",
        minimed_idd_flags_parse(observed, sizeof(observed)) == 0x004f81efULL);

  const uint8_t one_block[] = {0x08, 0x00};
  check("parse 16-bit block (bit 3 only)",
        minimed_idd_flags_parse(one_block, sizeof(one_block)) == 0x0008ULL);

  // A clear continuation bit ends the field even if more bytes follow (e.g. E2E trailer bytes
  // that a non-780G model would append).
  const uint8_t trailing[] = {0x08, 0x00, 0xff, 0xff};
  check("parse stops at clear continuation bit",
        minimed_idd_flags_parse(trailing, sizeof(trailing)) == 0x0008ULL);

  check("parse of empty buffer is 0", minimed_idd_flags_parse(NULL, 0) == 0);
  const uint8_t one_byte[] = {0xef};
  check("parse of 1-byte buffer is 0 (no whole block)", minimed_idd_flags_parse(one_byte, 1) == 0);

  check("encode 16-bit width",
        minimed_idd_flags_encode(0x0008ULL, out) == 2 && out[0] == 0x08 && out[1] == 0x00);

  // encode(parse(x)) == x for the observed vector.
  uint16_t n = minimed_idd_flags_encode(0x004f81efULL, out);
  check("encode round-trips observed vector", n == 4 && memcmp(out, observed, 4) == 0);

  // Continuation bits are recomputed from width: the same real bits with a stale/absent
  // continuation bit encode identically (a 16-bit and a 32-bit observation were unioned).
  n = minimed_idd_flags_encode(0x004f01efULL, out);
  check("encode recomputes continuation bits", n == 4 && memcmp(out, observed, 4) == 0);

  // 48-bit width: bit 33 forces three blocks; bits 15 and 31 set, block 2 terminal.
  const uint8_t want48[] = {0x01, 0x80, 0x04, 0x80, 0x02, 0x00};
  n = minimed_idd_flags_encode((1ULL << 33) | (1ULL << 18) | 1ULL, out);
  check("encode 48-bit width", n == 6 && memcmp(out, want48, 6) == 0);

  // Bit 47 is the (unused) continuation position of the last block -- structural, never a real
  // flag; it must be masked, not encoded as a flag to clear.
  n = minimed_idd_flags_encode((1ULL << 47) | 1ULL, out);
  check("structural bit 47 is masked", n == 2 && out[0] == 0x01 && out[1] == 0x00);

  check("encode of 0 is one empty block",
        minimed_idd_flags_encode(0, out) == 2 && out[0] == 0x00 && out[1] == 0x00);
  printf("\n");
}

// --- Section 7: pump status (IDD Status + TAS parse, label mapping, countdowns) ---
// Ported from the bridge's iterated readStatus/statusForWatch; these tests pin the priority
// chain and the countdown stamping rules the bridge needed field iteration to get right.

static uint32_t make_local_epoch(int year, int month, int day, int hour, int minute) {
  struct tm local = {0};
  local.tm_year = year - 1900;
  local.tm_mon = month - 1;
  local.tm_mday = day;
  local.tm_hour = hour;
  local.tm_min = minute;
  local.tm_isdst = -1;
  return (uint32_t)mktime(&local);
}

static void section_set_reminder(void) {
  MinimedSetReminder state;
  const uint32_t monday_evening = make_local_epoch(2026, 9, 14, 18, 0);
  minimed_set_reminder_init(&state, 0, 0);
  check("first reservoir reading establishes a baseline only",
        !minimed_set_reminder_observe_reservoir(&state, 200000, monday_evening) &&
            state.set_started_at == 0);
  check("reservoir decline does not reset set date",
        !minimed_set_reminder_observe_reservoir(&state, 199000, monday_evening + 60) &&
            state.set_started_at == 0);
  check("reservoir increase of 10 IU or less is not a change",
        !minimed_set_reminder_observe_reservoir(&state, 209000, monday_evening + 90) &&
            !minimed_set_reminder_observe_reservoir(&state, 219000, monday_evening + 100) &&
            state.set_started_at == 0);
  check("reservoir increase over 10 IU marks a new set",
        minimed_set_reminder_observe_reservoir(&state, 250000, monday_evening + 120) &&
            state.set_started_at == monday_evening + 120);

  const uint32_t wed_morning = make_local_epoch(2026, 9, 16, 7, 0);
  const uint32_t thu_before = make_local_epoch(2026, 9, 17, 6, 59);
  const uint32_t thu_morning = make_local_epoch(2026, 9, 17, 7, 0);
  const uint32_t thu_nine = make_local_epoch(2026, 9, 17, 9, 0);
  const uint32_t thu_evening = make_local_epoch(2026, 9, 17, 20, 0);
  check("third calendar day is Thursday, not 72 hours after Monday evening",
        !minimed_set_reminder_due(&state, wed_morning) &&
            minimed_set_reminder_due(&state, thu_before) &&
            minimed_set_reminder_age_days(&state, thu_morning) == 3);
  check("morning status window is 07:00 inclusive to 09:00 exclusive",
        minimed_set_reminder_morning_window(&state, thu_morning) &&
            !minimed_set_reminder_morning_window(&state, thu_nine));
  check("evening notification is due once at 20:00",
        minimed_set_reminder_evening_due(&state, thu_evening));
  minimed_set_reminder_mark_notified(&state, thu_evening);
  check("evening notification does not repeat on the same day",
        !minimed_set_reminder_evening_due(&state, thu_evening));
  check("evening notification repeats the next day while unchanged",
        minimed_set_reminder_evening_due(&state, make_local_epoch(2026, 9, 18, 20, 0)));
}


static void section_stats(void) {
  static MinimedStats st;
  MinimedStatsSummary sum;
  const uint32_t t0 = 1796000000u;
  minimed_stats_reset(&st);
  minimed_stats_summary(&st, t0, &sum);
  check("stats: empty window has no readings", sum.glucose_n == 0 && sum.basal_cu == 0);
  // Ten readings: two low, five in range, three high, 5 minutes apart.
  const int32_t vals[10] = {60, 65, 100, 110, 120, 130, 140, 200, 220, 250};
  for (int i = 0; i < 10; i++)
    minimed_stats_add_glucose(&st, t0 + i * 300, vals[i]);
  minimed_stats_add_glucose(&st, t0 + 9 * 300 + 30, 250); // same slot: replaces, no double count
  minimed_stats_summary(&st, t0 + 9 * 300, &sum);
  check("stats: n counts slots once", sum.glucose_n == 10);
  check("stats: time in range split", sum.low_x10 == 200 && sum.high_x10 == 300 &&
                                          sum.in_x10 == 500);
  check("stats: mean", sum.mean_mgdl == 140);
  check("stats: cv near 44 percent", sum.cv_x10 > 420 && sum.cv_x10 < 460);
  minimed_stats_summary(&st, t0 + 9 * 300 + 25 * 3600, &sum);
  check("stats: readings older than 24 h drop out", sum.glucose_n == 0);
  // A past reading inserted after newer ones lands in its slot.
  minimed_stats_add_glucose(&st, t0 - 600, 90);
  minimed_stats_summary(&st, t0 + 9 * 300, &sum);
  check("stats: past reading counts", sum.glucose_n == 11);

  minimed_stats_reset(&st);
  minimed_stats_add_micro(&st, t0, 0.5f);
  minimed_stats_add_micro(&st, t0 + 300, 0.25f);
  minimed_stats_add_bolus(&st, t0 + 3600, 4.0f);
  minimed_stats_set_insulin_since(&st, t0 - 12 * 3600);
  minimed_stats_summary(&st, t0 + 7200, &sum);
  check("stats: micro is basal, bolus is bolus", sum.basal_cu == 75 && sum.bolus_cu == 400);
  check("stats: insulin coverage half", sum.ins_cov > 50 && sum.ins_cov < 65);
  minimed_stats_summary(&st, t0 + 30 * 3600, &sum);
  check("stats: old insulin drops out", sum.basal_cu == 0 && sum.bolus_cu == 0);

  minimed_stats_reset(&st);
  minimed_stats_add_carbs(&st, t0, 40);
  minimed_stats_add_carbs(&st, t0 + 60, 20); // same slot: adds
  minimed_stats_add_carbs(&st, t0 + 4 * 3600, 25);
  minimed_stats_add_carbs(&st, t0 + 5 * 3600, 0); // a bolus without carbs
  minimed_stats_summary(&st, t0 + 6 * 3600, &sum);
  check("stats: carbs add up", sum.carbs_g == 85);
  minimed_stats_summary(&st, t0 + 26 * 3600, &sum);
  check("stats: carbs older than 24 h drop out", sum.carbs_g == 25);

  // Three days of meals at changing times: the average counts whole days back from now.
  minimed_stats_reset(&st);
  const uint32_t d0 = t0 - t0 % 86400;
  minimed_stats_set_insulin_since(&st, d0);
  minimed_stats_add_carbs(&st, d0 + 3600, 60);          // day 1, morning
  minimed_stats_add_carbs(&st, d0 + 86400 + 20 * 3600, 90); // day 2, evening
  minimed_stats_add_carbs(&st, d0 + 2 * 86400 + 12 * 3600, 30);
  minimed_stats_summary(&st, d0 + 3 * 86400 + 1800, &sum);
  check("stats: carbs average over three whole days", sum.carbs_days == 3 && sum.carbs_avg_g == 60);
  check("stats: carbs last 24 h is its own sum", sum.carbs_g == 30);
  minimed_stats_summary(&st, d0 + 20 * 3600, &sum);
  check("stats: no whole day yet, no average", sum.carbs_days == 0 && sum.carbs_avg_g == 0);
  minimed_stats_summary(&st, d0 + 86400 + 600, &sum);
  check("stats: one whole day", sum.carbs_days == 1 && sum.carbs_avg_g == 60);

  // A reboot keeps the hourly carbs: saved after three days, restored, then the first backfill
  // reads only the last day and sees the meal of that day a second time.
  {
    static MinimedStats old_st, fresh;
    MinimedStatsCarbSnap snap;
    const uint32_t saved_at = d0 + 3 * 86400 + 1800;
    minimed_stats_reset(&old_st);
    minimed_stats_set_insulin_since(&old_st, d0);
    minimed_stats_add_carbs(&old_st, d0 + 3600, 60);
    minimed_stats_add_carbs(&old_st, d0 + 86400 + 20 * 3600, 90);
    minimed_stats_add_carbs(&old_st, d0 + 2 * 86400 + 12 * 3600, 30);
    check("carb snap: nothing to export without a ring",
          !minimed_stats_carb_export(&fresh, saved_at, &snap));
    check("carb snap: exports", minimed_stats_carb_export(&old_st, saved_at, &snap) &&
                                    snap.since == d0 && snap.saved_at == saved_at);

    const uint32_t now2 = saved_at + 3600;
    minimed_stats_reset(&fresh);
    check("carb snap: imports", minimed_stats_carb_import(&fresh, now2, &snap));
    minimed_stats_set_insulin_since(&fresh, now2 - 86400); // the first backfill: one day
    minimed_stats_add_carbs_window(&fresh, d0 + 2 * 86400 + 12 * 3600, 30); // its meal, again
    minimed_stats_summary(&fresh, now2, &sum);
    // An hour later the 72 hours no longer reach the first morning meal: (90 + 30) / 3.
    check("carb snap: the average keeps its days", sum.carbs_days == 3 && sum.carbs_avg_g == 40);
    check("carb snap: the 24 h sum is not doubled", sum.carbs_g == 30);

    // The watch was off after the save: a hole, so only the day the backfill read counts.
    minimed_stats_reset(&fresh);
    minimed_stats_carb_import(&fresh, saved_at + 2 * 86400, &snap);
    minimed_stats_set_insulin_since(&fresh, saved_at + 86400);
    minimed_stats_summary(&fresh, saved_at + 2 * 86400, &sum);
    check("carb snap: a gap since the save drops the older days", sum.carbs_days == 1);

    minimed_stats_reset(&fresh);
    check("carb snap: a snapshot from the future is refused",
          !minimed_stats_carb_import(&fresh, saved_at - 7200, &snap) && !fresh.carb_have);
    snap.since = 0;
    check("carb snap: no start time, no use", !minimed_stats_carb_import(&fresh, now2, &snap));

    minimed_stats_carb_export(&old_st, saved_at, &snap);
    minimed_stats_carb_import(&fresh, now2, &snap);
    minimed_stats_carb_discard(&fresh);
    minimed_stats_set_insulin_since(&fresh, now2 - 86400);
    minimed_stats_summary(&fresh, now2, &sum);
    check("carb snap: discard leaves nothing", sum.carbs_days == 0 && !fresh.carb_have);
  }

  minimed_stats_reset(&st);
  minimed_stats_set_basal_rate(&st, t0, 1.2f);
  minimed_stats_summary(&st, t0 + 5 * 3600, &sum);
  check("stats: manual basal integrates the rate", sum.basal_cu == 600);
  minimed_stats_set_basal_rate(&st, t0 + 5 * 3600, 0.0f);
  minimed_stats_summary(&st, t0 + 8 * 3600, &sum);
  check("stats: algorithm basal stops the integral", sum.basal_cu == 600);
}

static void section_sensor_reminder(void) {
  const uint8_t session_start[] = {0xea, 0x07, 0x09, 0x07, 0x08, 0x05,
                                   0x0a, 0x80, 0xff, 0x29, 0xe8};
  const uint8_t expiration[] = {0xe1, 0x95, 0xbe, 0x83, 0x00,
                                0x00, 0x00, 0x00, 0xd8, 0x27};
  uint32_t local_start = 0;
  uint16_t duration = 0;
  const bool parsed_start = minimed_sensor_reminder_parse_session_start(
      session_start, sizeof(session_start), &local_start);
  const time_t local_start_time = (time_t)local_start;
  const struct tm *parsed_datetime = gmtime(&local_start_time);
  check("sensor session DateTime parses",
        parsed_start && parsed_datetime != NULL && parsed_datetime->tm_year == 126 &&
            parsed_datetime->tm_mon == 8 && parsed_datetime->tm_mday == 7 &&
            parsed_datetime->tm_hour == 8 && parsed_datetime->tm_min == 5 &&
            parsed_datetime->tm_sec == 10);
  int32_t zone = 0;
  check("session start with unknown zone and DST has no pump zone",
        !minimed_sensor_reminder_parse_session_zone(session_start, sizeof(session_start), &zone));
  uint8_t with_zone[sizeof(session_start)];
  memcpy(with_zone, session_start, sizeof(with_zone));
  with_zone[7] = 8;  // UTC+2
  with_zone[8] = 4;  // DST +1 h
  check("session start zone plus DST gives the UTC offset",
        minimed_sensor_reminder_parse_session_zone(with_zone, sizeof(with_zone), &zone) &&
            zone == 3 * 3600);
  check("sensor expiration offset parses as minutes", minimed_sensor_reminder_parse_expiration(
                                                        expiration, sizeof(expiration), &duration) &&
                                                        duration == 10200);
  {
    // The pump pushes 0xFFFF while it changes sensors: that is 45 days of life, not a duration.
    const uint8_t changing[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    uint16_t minutes = 1234;
    check("sensor expiration 0xFFFF is not a duration",
          !minimed_sensor_reminder_parse_expiration(changing, sizeof(changing), &minutes));
    uint8_t two_weeks[10] = {0};
    two_weeks[8] = (uint8_t)((14 * 24 * 60) & 0xFF);
    two_weeks[9] = (uint8_t)((14 * 24 * 60) >> 8);
    check("sensor expiration of two weeks is kept",
          minimed_sensor_reminder_parse_expiration(two_weeks, sizeof(two_weeks), &minutes) &&
              minutes == 14 * 24 * 60);
    two_weeks[8]++;
    check("sensor expiration beyond two weeks is not a duration",
          !minimed_sensor_reminder_parse_expiration(two_weeks, sizeof(two_weeks), &minutes));
  }

  check("offset 5905 then 10 is a new sensor", minimed_sensor_reminder_offset_fell(5905, 10));
  check("offset growing is the same sensor", !minimed_sensor_reminder_offset_fell(10, 15));
  check("offset repeating is the same sensor", !minimed_sensor_reminder_offset_fell(120, 120));
  check("offset 61 under is a new sensor, 60 under is not",
        minimed_sensor_reminder_offset_fell(100, 39) &&
            !minimed_sensor_reminder_offset_fell(100, 40));
  check("start from offset counts back minutes",
        minimed_sensor_reminder_start_from_offset(100000, 10) == 100000 - 600 &&
            minimed_sensor_reminder_start_from_offset(100, 10) == 0);
  check("a session days later is a new one",
        minimed_sensor_reminder_is_newer_session(1000000, 1000000 + 3 * 86400));
  check("the same session read with a minute of error is not new",
        !minimed_sensor_reminder_is_newer_session(1000000, 1000000 + 90) &&
            !minimed_sensor_reminder_is_newer_session(1000000, 1000000 - 5000) &&
            !minimed_sensor_reminder_is_newer_session(1000000, 1000000));

  MinimedSensorReminder state;
  const uint32_t start = make_local_epoch(2026, 9, 7, 8, 5) + 10;
  minimed_sensor_reminder_init(&state, start, duration, 0);
  const uint32_t expiry = make_local_epoch(2026, 9, 14, 10, 5) + 10;
  check("sensor EOL uses session start plus expiration offset",
        minimed_sensor_reminder_expiration(&state) == expiry);
  state.alerts = MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H;
  check("new sensor session rearms its alerts",
        minimed_sensor_reminder_set_session_start(&state, start + 7 * 24 * 60 * 60) &&
            state.alerts == 0);
}

static void section_expiry_alert(void) {
  uint8_t fired;
  // Expires Monday 14:00: a day and 3 hours before, no evening alert.
  const uint32_t day = make_local_epoch(2026, 9, 14, 14, 0);
  check("nothing is due before 24 hours out",
        minimed_expiry_alert_due(day, day - 24 * 3600 - 1, 0, &fired) == 0 && fired == 0);
  check("the 24 hour alert is due at 24 hours",
        minimed_expiry_alert_due(day, day - 24 * 3600, 0, &fired) == MINIMED_EXPIRY_24H &&
            fired == MINIMED_EXPIRY_24H);
  check("a sent alert does not repeat",
        minimed_expiry_alert_due(day, day - 24 * 3600 + 600, MINIMED_EXPIRY_24H, &fired) == 0 &&
            fired == MINIMED_EXPIRY_24H);
  check("the 3 hour alert follows",
        minimed_expiry_alert_due(day, day - 3 * 3600, MINIMED_EXPIRY_24H, &fired) ==
                MINIMED_EXPIRY_3H &&
            fired == (MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H));
  check("a daytime expiry has no evening alert",
        minimed_expiry_alert_due(day, day - 60, MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H, &fired) ==
            0);
  check("nothing is due once it has expired",
        minimed_expiry_alert_due(day, day, 0, &fired) == 0 && fired == 0);
  check("a late start sends only the latest alert and marks the earlier one",
        minimed_expiry_alert_due(day, day - 2 * 3600, 0, &fired) == MINIMED_EXPIRY_3H &&
            fired == (MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H));

  // Expires Tuesday 02:00: 20:00 Monday evening alert, 24 h alert at 02:00 Monday, 3 h at 23:00.
  const uint32_t night = make_local_epoch(2026, 9, 15, 2, 0);
  const uint32_t evening = make_local_epoch(2026, 9, 14, 20, 0);
  check("a night expiry alerts at 20:00 the evening before",
        minimed_expiry_alert_due(night, evening - 1, MINIMED_EXPIRY_24H, &fired) == 0 &&
            minimed_expiry_alert_due(night, evening, MINIMED_EXPIRY_24H, &fired) ==
                MINIMED_EXPIRY_EVENING &&
            fired == (MINIMED_EXPIRY_24H | MINIMED_EXPIRY_EVENING));
  check("the 3 hour alert is sent exactly, also at night",
        minimed_expiry_alert_due(night, night - 3 * 3600, MINIMED_EXPIRY_24H | MINIMED_EXPIRY_EVENING,
                                 &fired) == MINIMED_EXPIRY_3H);
  // Expires Monday 21:30: 20:00 the same evening.
  const uint32_t late = make_local_epoch(2026, 9, 14, 21, 30);
  check("an expiry from 20:00 alerts at 20:00 the same day",
        minimed_expiry_alert_due(late, make_local_epoch(2026, 9, 14, 19, 59),
                                 MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H, &fired) == 0 &&
            minimed_expiry_alert_due(late, make_local_epoch(2026, 9, 14, 20, 0),
                                     MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H, &fired) ==
                MINIMED_EXPIRY_EVENING);
  // 08:00 itself is morning, 07:59 is night.
  check("07:59 expires at night, 08:00 does not",
        minimed_expiry_alert_due(make_local_epoch(2026, 9, 14, 7, 59),
                                 make_local_epoch(2026, 9, 13, 20, 0),
                                 MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H, &fired) ==
                MINIMED_EXPIRY_EVENING &&
            minimed_expiry_alert_due(make_local_epoch(2026, 9, 14, 8, 0),
                                     make_local_epoch(2026, 9, 13, 20, 0),
                                     MINIMED_EXPIRY_24H | MINIMED_EXPIRY_3H, &fired) == 0);
}

static void section_tank_minutes(void) {
  static MinimedStats st;
  const uint32_t t0 = 1796000000u;
  const uint32_t d0 = t0 - t0 % 86400; // a midnight: hour windows start here
  const uint32_t now = d0 + 86400;

  // 1.25 U in every hour, all day: 30 U a day, the same at any hour.
  minimed_stats_reset(&st);
  minimed_stats_set_insulin_since(&st, d0);
  for (uint32_t h = 0; h < 24; h++) {
    minimed_stats_add_bolus(&st, d0 + h * 3600 + 1800, 1.25f);
  }
  check("a 90 U tank at 30 U a day lasts 3 days", minimed_stats_tank_minutes(&st, now, 90000) == 3 * 24 * 60);
  check("meals count: the bolus part is in the rate",
        minimed_stats_tank_minutes(&st, now, 15000) == 12 * 60);
  check("an empty tank lasts no time", minimed_stats_tank_minutes(&st, now, 0) == 0);
  check("no reservoir is unknown", minimed_stats_tank_minutes(&st, now, -1) == MINIMED_STATS_TANK_UNKNOWN);

  // Quiet nights (0.5 U/h, 00:00-05:00), busy days (1.5 U/h): also 30 U a day in all.
  minimed_stats_reset(&st);
  minimed_stats_set_insulin_since(&st, d0);
  for (uint32_t h = 0; h < 24; h++) {
    minimed_stats_add_bolus(&st, d0 + h * 3600 + 1800, h < 6 ? 0.5f : 1.5f);
  }
  // 16 U from midnight: 3 U for the night, then 13 U at 1.5 U/h is 8 h 40 min more. A flat day
  // rate would say 16 / (30 / 24) = 12.8 h.
  check("night hours are charged at the night rate",
        minimed_stats_tank_minutes(&st, now, 16000) == 14 * 60 + 40);
  // Half past midnight: the rest of the night hour is charged pro rata.
  check("the rest of the current hour is charged pro rata",
        minimed_stats_tank_minutes(&st, now + 1800, 250) == 30);

  // Half a day loaded, 30 U in it: the rate scales up to 60 U a day.
  minimed_stats_reset(&st);
  minimed_stats_set_insulin_since(&st, now - 43200);
  for (uint32_t h = 12; h < 24; h++) {
    minimed_stats_add_bolus(&st, d0 + h * 3600, 2.5f);
  }
  check("less than a day of history is scaled up",
        minimed_stats_tank_minutes(&st, now, 90000) == 36 * 60);

  minimed_stats_reset(&st);
  minimed_stats_set_insulin_since(&st, now - 20000);
  minimed_stats_add_bolus(&st, now - 3600, 1.25f);
  check("under a quarter of a day is unknown",
        minimed_stats_tank_minutes(&st, now, 90000) == MINIMED_STATS_TANK_UNKNOWN);

  minimed_stats_reset(&st);
  minimed_stats_set_insulin_since(&st, d0);
  check("no insulin in the window is unknown",
        minimed_stats_tank_minutes(&st, now, 90000) == MINIMED_STATS_TANK_UNKNOWN);
}

// A record with a given sequence number: type 0xf005, offset 0, `extra` data bytes.
static uint8_t export_record(uint8_t *out, uint32_t seq, uint8_t extra) {
  out[0] = 0x05;
  out[1] = 0xf0;
  for (int i = 0; i < 4; i++) {
    out[2 + i] = (uint8_t)(seq >> (8 * i));
  }
  out[6] = 0;
  out[7] = 0;
  for (uint8_t i = 0; i < extra; i++) {
    out[8 + i] = (uint8_t)(0xA0 + i);
  }
  return (uint8_t)(8 + extra);
}

static void section_export(void) {
  MinimedExport e;
  uint8_t rec[MINIMED_EXPORT_RECORD_MAX];
  uint8_t out[MINIMED_EXPORT_BATCH_MAX];
  uint32_t lo = 0, hi = 0;

  minimed_export_init(&e);
  check("export: nothing is read before the server cursor is known",
        !minimed_export_next_window(&e, 1000, &lo, &hi));

  minimed_export_set_cursor(&e, 100);
  check("export: up to date, nothing to read", !minimed_export_next_window(&e, 100, &lo, &hi));
  check("export: first window starts after the cursor",
        minimed_export_next_window(&e, 1000, &lo, &hi) && lo == 101 &&
            hi == 100 + MINIMED_EXPORT_WINDOW);
  check("export: a window ends at the newest record",
        (minimed_export_abort(&e), minimed_export_next_window(&e, 105, &lo, &hi)) && lo == 101 &&
            hi == 105);

  // Three records come back out of a window of 12, with a gap in the numbers.
  minimed_export_abort(&e);
  minimed_export_next_window(&e, 1000, &lo, &hi);
  uint8_t n = export_record(rec, 101, 2);
  check("export: a record is taken", minimed_export_add_record(&e, rec, n));
  n = export_record(rec, 103, 5);
  minimed_export_add_record(&e, rec, n);
  n = export_record(rec, 104, 0);
  minimed_export_add_record(&e, rec, n);
  check("export: a short record is refused", !minimed_export_add_record(&e, rec, 7));
  check("export: the read ends with a batch", minimed_export_finish_read(&e, hi));
  check("export: no new window while a batch waits",
        !minimed_export_next_window(&e, 1000, &lo, &hi));
  const uint16_t len = minimed_export_encode(&e, 123456, 1700000000, out, sizeof(out));
  check("export: the batch has header and records",
        len == MINIMED_EXPORT_HEADER_LEN + (1 + 10) + (1 + 13) + (1 + 8) &&
            out[0] == MINIMED_EXPORT_VERSION && out[1] == 3 && out[2] == (123456 & 0xff) &&
            out[6] == (1700000000 & 0xff) && out[10] == 10 && out[11] == 0x05);
  check("export: a batch that waits is given again",
        minimed_export_encode(&e, 1, 2, out, sizeof(out)) == len);
  check("export: the encoder checks the room", minimed_export_encode(&e, 1, 2, out, len - 1) == 0);

  // The server stored up to 104: the whole window is done.
  minimed_export_set_cursor(&e, 104);
  check("export: an answer that covers the batch moves on past the window",
        minimed_export_next_window(&e, 1000, &lo, &hi) && lo == 101 + MINIMED_EXPORT_WINDOW);

  // An answer below the batch (a partial store) reads again from there.
  minimed_export_abort(&e);
  minimed_export_set_cursor(&e, 200);
  minimed_export_next_window(&e, 1000, &lo, &hi);
  n = export_record(rec, 205, 0);
  minimed_export_add_record(&e, rec, n);
  minimed_export_finish_read(&e, hi);
  minimed_export_set_cursor(&e, 201);
  check("export: an answer below the batch reads again from the answer",
        minimed_export_next_window(&e, 1000, &lo, &hi) && lo == 202);

  // A window with no record at all moves on without waiting for an answer.
  minimed_export_set_cursor(&e, 300);
  minimed_export_next_window(&e, 1000, &lo, &hi);
  check("export: an empty window gives no batch", !minimed_export_finish_read(&e, hi));
  check("export: and the next one follows at once",
        minimed_export_next_window(&e, 1000, &lo, &hi) && lo == 301 + MINIMED_EXPORT_WINDOW);

  // A server that lost data gives a lower cursor: the watch reads again from there.
  minimed_export_set_cursor(&e, 50);
  check("export: a lower cursor is believed",
        minimed_export_next_window(&e, 1000, &lo, &hi) && lo == 51);

  // Records that do not fit: the rest is read again, from the last one that fitted.
  minimed_export_set_cursor(&e, 1000);
  minimed_export_next_window(&e, 5000, &lo, &hi);
  uint32_t seq = 1001;
  int taken = 0;
  while (seq <= hi) {
    n = export_record(rec, seq, 40); // 48 bytes each
    if (minimed_export_add_record(&e, rec, n)) {
      taken++;
    }
    seq++;
  }
  check("export: the batch holds what fits", taken == 3 && e.count == 3);
  check("export: the full batch is sent", minimed_export_finish_read(&e, hi));
  minimed_export_set_cursor(&e, 1003);
  check("export: the next window starts after the last record that fitted",
        minimed_export_next_window(&e, 5000, &lo, &hi) && lo == 1004);

  // A read that fails is read again; a batch that waits is not lost.
  minimed_export_set_cursor(&e, 2000);
  minimed_export_next_window(&e, 5000, &lo, &hi);
  n = export_record(rec, 2001, 0);
  minimed_export_add_record(&e, rec, n);
  minimed_export_abort(&e);
  check("export: an aborted read is read again",
        minimed_export_next_window(&e, 5000, &lo, &hi) && lo == 2001 && e.count == 0);
  n = export_record(rec, 2001, 0);
  minimed_export_add_record(&e, rec, n);
  minimed_export_finish_read(&e, hi);
  minimed_export_abort(&e);
  check("export: an abort keeps a batch that waits",
        minimed_export_encode(&e, 1, 2, out, sizeof(out)) != 0);
  check("export: no records are taken while a batch waits",
        !minimed_export_add_record(&e, rec, export_record(rec, 2002, 0)));

  // The state the watchface shows.
  {
    MinimedExport st;
    minimed_export_init(&st);
    const uint32_t t0 = 1000000;
    check("export state: no cursor yet is synced",
          minimed_export_state(&st, 500, t0) == MINIMED_EXPORT_STATE_SYNCED);
    minimed_export_set_cursor(&st, 500);
    check("export state: the server has the pump's newest record",
          minimed_export_state(&st, 500, t0) == MINIMED_EXPORT_STATE_SYNCED);
    check("export state: an unknown pump head is synced",
          minimed_export_state(&st, 0, t0) == MINIMED_EXPORT_STATE_SYNCED);
    check("export state: a record that is just missing is not shown yet",
          minimed_export_state(&st, 510, t0) == MINIMED_EXPORT_STATE_SYNCED);
    check("export state: still within the grace period",
          minimed_export_state(&st, 510, t0 + MINIMED_EXPORT_SYNCING_GRACE_SECS - 1) ==
              MINIMED_EXPORT_STATE_SYNCED);
    check("export state: missing past the grace period is syncing",
          minimed_export_state(&st, 510, t0 + MINIMED_EXPORT_SYNCING_GRACE_SECS) ==
              MINIMED_EXPORT_STATE_SYNCING);
    minimed_export_set_cursor(&st, 510);
    check("export state: the answer arrives in time and the state is synced",
          minimed_export_state(&st, 510, t0 + 30) == MINIMED_EXPORT_STATE_SYNCED);
    check("export state: a new record starts the grace period again",
          minimed_export_state(&st, 511, t0 + 31) == MINIMED_EXPORT_STATE_SYNCED &&
              minimed_export_state(&st, 511, t0 + 31 + MINIMED_EXPORT_SYNCING_GRACE_SECS) ==
                  MINIMED_EXPORT_STATE_SYNCING);
    minimed_export_tick(&st, 511);
    minimed_export_tick(&st, 511);
    check("export state: still syncing before the stall limit",
          minimed_export_state(&st, 511, t0 + 100) == MINIMED_EXPORT_STATE_SYNCING);
    minimed_export_set_cursor(&st, 505);
    minimed_export_tick(&st, 511);
    check("export state: an answer that moved restarts the count", st.stall_ticks == 0);
    for (int i = 0; i < MINIMED_EXPORT_STALL_TICKS - 1; i++) {
      minimed_export_tick(&st, 511);
    }
    check("export state: one tick short of the stall limit is still syncing",
          minimed_export_state(&st, 511, t0 + 400) == MINIMED_EXPORT_STATE_SYNCING);
    minimed_export_tick(&st, 511);
    check("export state: no progress for the stall limit is an error",
          minimed_export_state(&st, 511, t0 + 400) == MINIMED_EXPORT_STATE_ERROR);
    minimed_export_set_cursor(&st, 511);
    check("export state: the server catches up and the error clears",
          minimed_export_state(&st, 511, t0 + 401) == MINIMED_EXPORT_STATE_SYNCED);
    minimed_export_tick(&st, 511);
    check("export state: nothing missing keeps the count at zero", st.stall_ticks == 0);
    minimed_export_set_cursor(&st, 500);
    minimed_export_state(&st, 520, t0 + 500);
    for (int i = 0; i < MINIMED_EXPORT_STALL_TICKS; i++) {
      minimed_export_tick(&st, 520);
    }
    minimed_export_pause(&st);
    check("export state: a pause clears the stall count",
          st.stall_ticks == 0 &&
              minimed_export_state(&st, 520, t0 + 600) == MINIMED_EXPORT_STATE_SYNCED);
    check("export state: a pause starts the grace period again",
          minimed_export_state(&st, 520, t0 + 600 + MINIMED_EXPORT_SYNCING_GRACE_SECS) ==
              MINIMED_EXPORT_STATE_SYNCING);
    minimed_export_set_cursor(&st, 500);
    minimed_export_state(&st, 520, t0 + 500);
    check("export state: a clock that went back restarts the grace period",
          minimed_export_state(&st, 520, t0 + 100) == MINIMED_EXPORT_STATE_SYNCED);
  }

  // An empty server (cursor 0) and a pump log that starts far up: one empty window, then a jump.
  minimed_export_set_cursor(&e, 0);
  check("export: no jump asked before a window came back empty", !minimed_export_want_first(&e));
  minimed_export_next_window(&e, 887557, &lo, &hi);
  check("export: an empty window asks for the pump's oldest record",
        !minimed_export_finish_read(&e, hi) && minimed_export_want_first(&e));
  minimed_export_set_first(&e, 860123);
  minimed_export_first_done(&e);
  check("export: the read jumps to the start of the log",
        !minimed_export_want_first(&e) &&
            minimed_export_next_window(&e, 887557, &lo, &hi) && lo == 860123);
  // The oldest record behind the read position changes nothing.
  minimed_export_set_cursor(&e, 900);
  minimed_export_set_first(&e, 500);
  check("export: an older first record does not move the read back",
        minimed_export_next_window(&e, 5000, &lo, &hi) && lo == 901);
  minimed_export_abort(&e);

  // The numbers wrap at the top without trouble.
  minimed_export_set_cursor(&e, 0xFFFFFFF0u);
  check("export: the window does not wrap",
        minimed_export_next_window(&e, 0xFFFFFFFFu, &lo, &hi) && lo == 0xFFFFFFF1u &&
            hi == 0xFFFFFFFCu);
}

static void section_glucose_format(void) {
  printf("--- glucose format ---\n");
  char out[12];
  minimed_glucose_format(out, sizeof(out), 96, false);
  check("glucose format: 96 mg/dL is 5.3 mmol/L", strcmp(out, "5.3") == 0);
  minimed_glucose_format(out, sizeof(out), 100, false);
  check("glucose format: 100 mg/dL is 5.5 like the pump, not 5.6", strcmp(out, "5.5") == 0);
  minimed_glucose_format(out, sizeof(out), 70, false);
  check("glucose format: 70 mg/dL is 3.9 mmol/L", strcmp(out, "3.9") == 0);
  minimed_glucose_format(out, sizeof(out), 400, false);
  check("glucose format: a high value keeps its tens", strcmp(out, "22.2") == 0);
  minimed_glucose_format(out, sizeof(out), 96, true);
  check("glucose format: mg/dL is a whole number", strcmp(out, "96") == 0);
  minimed_glucose_format(out, sizeof(out), 54, true);
  check("glucose format: a low mg/dL value", strcmp(out, "54") == 0);
  check("glucose format: tenths of mmol/L", minimed_glucose_mmol_tenths(180) == 100);
}

static void section_status(void) {
  printf("--- pump status ---\n");
  char out[20];

  // Parse: therapy RUN, op READY, reservoir 140 IU (medfloat32 8c 00 00 00), flags 0x01
  // (reservoir attached), connectivity 0x03 (on+paired), message NO_MESSAGE.
  const uint8_t idd_normal[] = {0x55, 0x96, 0x8c, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00};
  MinimedIddStatus st;
  check("IDD status parses", minimed_status_parse_idd(idd_normal, sizeof(idd_normal), &st));
  check("IDD fields decoded", st.valid && st.therapy == 0x55 && st.operational == 0x96 &&
                                  st.flags == 0x01 && st.sensor_conn == 0x03 &&
                                  st.sensor_msg == 0x00 && st.reservoir_mu == 140000);
  check("IDD wrong length rejected", !minimed_status_parse_idd(idd_normal, 8, &st));

  // TAS: opcode 0x03FE, flags auto-mode only, shield AUTO_BASAL, readiness NO_ACTION.
  const uint8_t tas_normal[] = {0xFE, 0x03, 0x01, 0x00, 0x02, 0x00};
  MinimedTas tas;
  check("TAS parses", minimed_status_parse_tas(tas_normal, sizeof(tas_normal), &tas));
  check("TAS fields decoded", tas.valid && tas.has_auto_mode && tas.shield == 0x02 &&
                                  tas.readiness == 0x00 && tas.temp_target_min == 0);
  const uint8_t tas_bad_op[] = {0xFC, 0x03, 0x01, 0x00, 0x02, 0x00};
  check("TAS wrong opcode rejected",
        !minimed_status_parse_tas(tas_bad_op, sizeof(tas_bad_op), &tas));
  // Field-order check: flags auto+LGS+PLGM+temp-target (0x0F). tas.py consumption order is
  // auto(2B), plgm(1B), lgs(1B), then temp target (2B LE) -- so tt must be read at offset 8.
  const uint8_t tas_order[] = {0xFE, 0x03, 0x0F, 0x00, 0x02, 0x00, 0x11, 0x22, 0x3C, 0x00};
  check("TAS flag-gated field order (tt=60 at offset 8)",
        minimed_status_parse_tas(tas_order, sizeof(tas_order), &tas) && tas.temp_target_min == 60);
  // Trailing bytes tolerated (bridge behaviour; a stray E2E trailer must not kill the parse).
  const uint8_t tas_trail[] = {0xFE, 0x03, 0x01, 0x00, 0x02, 0x00, 0xAA, 0xBB, 0xCC};
  check("TAS trailing bytes tolerated",
        minimed_status_parse_tas(tas_trail, sizeof(tas_trail), &tas));

  // Mapping: normal -> "" (nothing shown).
  minimed_status_reset();
  minimed_status_parse_idd(idd_normal, sizeof(idd_normal), &st);
  minimed_status_parse_tas(tas_normal, sizeof(tas_normal), &tas);
  minimed_status_update(&st, &tas, 1000);
  check("normal composes to empty", minimed_status_compose(out, sizeof(out)) && out[0] == '\0');
  MinimedStatusTimers timers = minimed_status_get_timers();
  check("normal does not tick", timers.start == 0 && timers.end == 0);
  check("normal BG valid", !minimed_status_bg_invalid());

  // Sensor recovery latch: fires once on invalid -> valid, and is consumed by the read.
  // The pump can resume showing glucose without setting its "new CGM" push bit, so this is what
  // makes the watch fetch a reading instead of waiting out the 6-minute fallback.
  minimed_status_reset();
  minimed_status_parse_tas(tas_normal, sizeof(tas_normal), &tas);
  MinimedIddStatus gone = st;
  gone.sensor_conn = 0x07; // on + paired + signal lost
  minimed_status_update(&gone, &tas, 1000);
  check("signal lost -> BG invalid", minimed_status_bg_invalid());
  check("no recovery latch while still invalid", !minimed_status_take_bg_became_valid());
  minimed_status_update(&st, &tas, 1060); // sensor back
  check("recovery latches", minimed_status_bg_invalid() == false);
  check("recovery latch reads true once", minimed_status_take_bg_became_valid());
  check("recovery latch is consumed", !minimed_status_take_bg_became_valid());
  minimed_status_update(&st, &tas, 1120); // still valid: no new transition
  check("no latch without a transition", !minimed_status_take_bg_became_valid());

  // Suspended: therapy STOP + op READY -> "SUSPENDED", count-up from entry.
  minimed_status_reset();
  MinimedIddStatus sus = st;
  sus.therapy = 0x33;
  minimed_status_update(&sus, &tas, 1000);
  minimed_status_compose(out, sizeof(out));
  check("suspend at entry", strcmp(out, "SUSPENDED") == 0);
  minimed_status_update(&sus, &tas, 1000 + 300); // still suspended 5 min later
  minimed_status_compose(out, sizeof(out));
  check("suspend label remains stable", strcmp(out, "SUSPENDED") == 0);
  timers = minimed_status_get_timers();
  check("suspend timer starts at entry", timers.start == 1000 && timers.end == 0);

  // Load reservoir outranks plain suspend: therapy STOP but op mid-procedure.
  MinimedIddStatus load = sus;
  load.operational = 0x5A; // PRIMING
  minimed_status_update(&load, &tas, 2000);
  minimed_status_compose(out, sizeof(out));
  check("load reservoir label", strcmp(out, "LOAD RESERVOIR") == 0);

  // Warm-up: the pump does not say when it ends, so no countdown, only the label.
  minimed_status_reset();
  MinimedIddStatus warm = st;
  warm.sensor_msg = 0x08; // WARM_UP
  minimed_status_update(&warm, &tas, 10000);
  minimed_status_compose(out, sizeof(out));
  check("warm-up label", strcmp(out, "WARM-UP") == 0);
  timers = minimed_status_get_timers();
  check("warm-up has no countdown", timers.start == 0 && timers.end == 0);
  minimed_status_update(&warm, &tas, 10000 + 600); // re-read 10 min in
  minimed_status_compose(out, sizeof(out));
  check("warm-up label remains stable", strcmp(out, "WARM-UP") == 0);
  timers = minimed_status_get_timers();
  check("warm-up still has no countdown", timers.start == 0 && timers.end == 0);
  check("warm-up means BG invalid", minimed_status_bg_invalid());
  minimed_status_update(&st, &tas, 10000 + 700); // sensor live again
  check("warm-up exit clears BG-invalid", !minimed_status_bg_invalid());
  minimed_status_update(&warm, &tas, 20000); // re-enter: fresh 2 h
  minimed_status_compose(out, sizeof(out));
  check("warm-up re-entry", strcmp(out, "WARM-UP") == 0);

  // "Sensor updating" (Do Not Calibrate): the pump shows no SG, so the BG must not stay on screen.
  minimed_status_reset();
  MinimedIddStatus updating = st;
  updating.sensor_msg = 0x02; // DO_NOT_CALIBRATE
  minimed_status_update(&updating, &tas, 2000);
  minimed_status_compose(out, sizeof(out));
  check("sensor updating label", strcmp(out, "SENSOR UPDATING") == 0);
  check("sensor updating means BG invalid", minimed_status_bg_invalid());
  minimed_status_update(&st, &tas, 2100);
  check("sensor updating exit clears BG-invalid", !minimed_status_bg_invalid());
  check("sensor updating exit latches recovery", minimed_status_take_bg_became_valid());

  // GST signal lost (connectivity bit 2) invalidates BG even with no sensor message.
  minimed_status_reset();
  MinimedIddStatus lost = st;
  lost.sensor_conn = 0x07; // on + paired + signal lost
  minimed_status_update(&lost, &tas, 3000);
  check("GST signal lost means BG invalid", minimed_status_bg_invalid());

  // SG off-scale: no band (the BG shows LO/HI instead, so the band would only cover the graph);
  // the accessors report which side; BG stays valid so LO/HI isn't blanked to "---".
  MinimedIddStatus low = st;
  low.sensor_msg = 0x09; // SG_BELOW_LOWER_LIMIT
  minimed_status_update(&low, &tas, 3100);
  minimed_status_compose(out, sizeof(out));
  check("SG below composes to empty", out[0] == '\0');
  check("SG below reported", minimed_status_sg_below() && !minimed_status_sg_above());
  check("SG below keeps BG valid", !minimed_status_bg_invalid());
  MinimedIddStatus high = st;
  high.sensor_msg = 0x0A; // SG_ABOVE_UPPER_LIMIT
  minimed_status_update(&high, &tas, 3200);
  minimed_status_compose(out, sizeof(out));
  check("SG above composes to empty", out[0] == '\0');
  check("SG above reported", minimed_status_sg_above() && !minimed_status_sg_below());
  minimed_status_update(&st, &tas, 3300);
  check("off-scale clears on return to normal",
        !minimed_status_sg_below() && !minimed_status_sg_above());

  // Temp target: restamped from the pump's live minutes each read; counts down.
  minimed_status_reset();
  MinimedTas tt = tas;
  tt.temp_target_min = 60;
  minimed_status_update(&st, &tt, 5000);
  minimed_status_compose(out, sizeof(out));
  check("temp target label", strcmp(out, "TEMP TARGET") == 0);
  timers = minimed_status_get_timers();
  check("temp target timer has an end", timers.start == 0 && timers.end == 5000 + 60 * 60);

  // SmartGuard off / safe basal from the shield; BG REQUIRED outranks them.
  minimed_status_reset();
  MinimedTas open = tas;
  open.shield = 0x01; // OPEN_LOOP
  minimed_status_update(&st, &open, 6000);
  minimed_status_compose(out, sizeof(out));
  check("open loop -> SMARTGUARD OFF", strcmp(out, "SMARTGUARD OFF") == 0);
  open.readiness = 1; // BG_REQUIRED
  minimed_status_update(&st, &open, 6100);
  minimed_status_compose(out, sizeof(out));
  check("BG required outranks loop state", strcmp(out, "BG REQUIRED") == 0);

  // Both reads failed: previous state survives untouched.
  MinimedIddStatus bad_st = {.valid = false};
  MinimedTas bad_tas = {.valid = false};
  minimed_status_update(&bad_st, &bad_tas, 6200);
  minimed_status_compose(out, sizeof(out));
  check("double read failure keeps last label", strcmp(out, "BG REQUIRED") == 0);

  // TAS-only (IDD read failed): loop-state clauses still fire.
  minimed_status_reset();
  minimed_status_update(&bad_st, &open, 6300);
  minimed_status_compose(out, sizeof(out));
  check("TAS-only read still maps", strcmp(out, "BG REQUIRED") == 0);

  // Nothing ever seen: compose refuses.
  minimed_status_reset();
  check("compose refuses before first data", !minimed_status_compose(out, sizeof(out)));
  printf("\n");
}

// --- Section 8: pump annunciations (history record parse + name table) ---
// Record layout and the consolidated-event fields follow PythonPumpConnector history/data.py
// (AnnunciationData); vectors are synthetic per that format. The one field-confirmed code is
// 0x054 = insert battery (bridge capture 2026-07-20, status=0x0f while raised).

static void section_annunciation(void) {
  printf("--- annunciations ---\n");
  MinimedAnnunciation a;

  // Consolidated LOW_SG_SUSPEND_ALERT (raw type 0xf323): header(8) + flags/id/type/status/
  // timestamp(10) + aux sg+time(4). Flags 0x0f = auxinfo1-4 present, not silenced.
  const uint8_t low_sg[] = {0x10, 0xf0, 0x40, 0xe2, 0x01, 0x00, 0x58, 0x02, 0x0f, 0x42, 0x00,
                            0x23, 0xf3, 0x33, 0x78, 0x56, 0x34, 0x12, 0x2c, 0x01, 0x05, 0x02};
  check("consolidated parses",
        minimed_annunciation_parse_record(low_sg, sizeof(low_sg), &a) == MinimedAnnuncRecordYes);
  check("consolidated fields",
        a.seq == 123456 && a.type == 0x323 && a.id == 0x42 && a.status == 0x33 && !a.silenced);

  // Silenced INSERT_BATTERY_ALERT (flags bit 6), no aux beyond the timestamp, len exactly 18.
  const uint8_t silenced[] = {0x10, 0xf0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43,
                              0x07, 0x00, 0x54, 0xf0, 0x0f, 0x00, 0x00, 0x00, 0x00};
  check("silenced flag decoded", minimed_annunciation_parse_record(silenced, sizeof(silenced),
                                                                   &a) == MinimedAnnuncRecordYes &&
                                     a.type == 0x054 && a.status == 0x0f && a.silenced);

  // "Sensor updating" (0x321) with AuxInfo 1 to 3: timestamp, then the Wait Duration (5 = 1 h).
  const uint8_t updating[] = {0x10, 0xf0, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x09,
                              0x00, 0x21, 0xf3, 0x33, 0x01, 0x02, 0x03, 0x04, 0x05, 0x00};
  check("aux data kept", minimed_annunciation_parse_record(updating, sizeof(updating), &a) ==
                                 MinimedAnnuncRecordYes &&
                             a.type == 0x321 && a.aux_len == 2 && a.aux[0] == 5 && a.aux[1] == 0);
  check("0x321 named updating", strcmp(minimed_annunciation_name(0x321), "Sensor updating") == 0);
  check("wait duration 5 reads up to 1 h",
        strcmp(minimed_annunciation_wait_text(a.aux[0]), "up to 1 h") == 0);
  check("unknown wait duration has no text", minimed_annunciation_wait_text(99) == NULL);
  // Flags say AuxInfo 3 is there but the record stops early: only what arrived is kept.
  check("short aux is cut",
        minimed_annunciation_parse_record(updating, 19, &a) == MinimedAnnuncRecordYes &&
            a.aux_len == 1);
  // Timestamp only: no type data.
  check(
      "no aux behind the timestamp",
      minimed_annunciation_parse_record(silenced, sizeof(silenced), &a) == MinimedAnnuncRecordYes &&
          a.aux_len == 0);

  // Minimum-length consolidated: complete through the status byte (14 bytes), timestamp absent.
  const uint8_t min_len[] = {0x10, 0xf0, 0x05, 0x00, 0x00, 0x00, 0x00,
                             0x00, 0x03, 0x01, 0x00, 0x54, 0xf0, 0x33};
  check("14-byte consolidated parses",
        minimed_annunciation_parse_record(min_len, sizeof(min_len), &a) == MinimedAnnuncRecordYes &&
            a.seq == 5 && a.type == 0x054);
  check("13 bytes is bad",
        minimed_annunciation_parse_record(min_len, 13, &a) == MinimedAnnuncRecordBad);
  check("bad still yields seq", a.seq == 5);

  // Another event type (SG Measurement 0xf00c): skipped, but its seq still advances the cursor.
  const uint8_t sg_meas[] = {0x0c, 0xf0, 0x99, 0x00, 0x00, 0x00, 0x00, 0x00,
                             0x05, 0x00, 0x7a, 0x00, 0xff, 0x03, 0x01, 0x00};
  check(
      "other event type is Other",
      minimed_annunciation_parse_record(sg_meas, sizeof(sg_meas), &a) == MinimedAnnuncRecordOther &&
          a.seq == 0x99);

  // Annunciation Cleared (0xf00f) is deliberately Other: raise-only notifications.
  const uint8_t cleared[] = {0x0f, 0xf0, 0x9a, 0x00, 0x00, 0x00,
                             0x00, 0x00, 0x54, 0xf0, 0x07, 0x00};
  check("cleared event is Other", minimed_annunciation_parse_record(cleared, sizeof(cleared), &a) ==
                                          MinimedAnnuncRecordOther &&
                                      a.seq == 0x9a);

  // Consolidated whose type field lacks the 0xf000 nibble: misaligned/garbled, rejected.
  const uint8_t bad_nibble[] = {0x10, 0xf0, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03,
                                0x01, 0x00, 0x54, 0x00, 0x33, 0x00, 0x00, 0x00, 0x00};
  check("type without 0xf000 nibble is bad",
        minimed_annunciation_parse_record(bad_nibble, sizeof(bad_nibble), &a) ==
            MinimedAnnuncRecordBad);

  check("shorter than a header is bad",
        minimed_annunciation_parse_record(low_sg, 7, &a) == MinimedAnnuncRecordBad);

  // Name table: the field-confirmed code, the one alert Morten cares most about, and a resume.
  check("0x054 named", minimed_annunciation_name(0x054) != NULL &&
                           strcmp(minimed_annunciation_name(0x054), "Insert battery") == 0);
  check("0x323 named", minimed_annunciation_name(0x323) != NULL &&
                           strcmp(minimed_annunciation_name(0x323), "Low SG suspend") == 0);
  // Pump wording, confirmed on HW 2026-08-19 (two real alerts): the pump calls 0x325
  // "Alert before low", not the table's earlier "Low predicted".
  check("0x325 uses pump wording",
        minimed_annunciation_name(0x325) != NULL &&
            strcmp(minimed_annunciation_name(0x325), "Alert before low") == 0);
  check("0x33b named", minimed_annunciation_name(0x33b) != NULL &&
                           strcmp(minimed_annunciation_name(0x33b), "Severe low SG") == 0);
  // Confirmed on HW 2026-08-30: 0x31a = sensor expired, 0x33f = SmartGuard calibration timeout,
  // 0x071 = reservoir empty.
  check("0x31a named", minimed_annunciation_name(0x31a) != NULL &&
                           strcmp(minimed_annunciation_name(0x31a), "Sensor expired") == 0);
  check("0x33f named",
        minimed_annunciation_name(0x33f) != NULL &&
            strcmp(minimed_annunciation_name(0x33f), "SmartGuard calibration timeout") == 0);
  check("0x071 named", minimed_annunciation_name(0x071) != NULL &&
                           strcmp(minimed_annunciation_name(0x071), "Reservoir empty") == 0);
  // Reported (not our own HW confirmation): times out a started bolus without delivering it.
  check("0x064 named", minimed_annunciation_name(0x064) != NULL &&
                           strcmp(minimed_annunciation_name(0x064), "Bolus not delivered") == 0);
  check("unknown code has no name", minimed_annunciation_name(0x999) == NULL);

  // BG-suffix predicate: only the predicted/impending-low family says yes.
  check("0x325 (alert before low) shows BG", minimed_annunciation_shows_bg(0x325));
  check("0x32b (suspend before low) shows BG", minimed_annunciation_shows_bg(0x32b));
  check("0x323 (already-low suspend) does not show BG", !minimed_annunciation_shows_bg(0x323));
  check("0x068 (low battery, unrelated to BG) does not show BG",
        !minimed_annunciation_shows_bg(0x068));

  // Low-BG family (MINIMED_ALERT_LOW): broader than shows_bg -- includes the two already-a-low
  // alerts shows_bg deliberately excludes.
  check("0x322 (Low SG/PLGM) is low", minimed_annunciation_is_low(0x322));
  check("0x323 (Low SG suspend) is low", minimed_annunciation_is_low(0x323));
  check("0x325 (alert before low) is low", minimed_annunciation_is_low(0x325));
  check("0x329 (threshold suspend) is low", minimed_annunciation_is_low(0x329));
  check("0x32a (suspend before low, quiet) is low", minimed_annunciation_is_low(0x32a));
  check("0x32b (suspend before low) is low", minimed_annunciation_is_low(0x32b));
  check("0x33b (severe low SG) is low", minimed_annunciation_is_low(0x33b));
  check("0x068 (low battery) is not low", !minimed_annunciation_is_low(0x068));
  check("0x330 (high SG) is not low", !minimed_annunciation_is_low(0x330));
  printf("\n");
}

// --- Section 9: glucose-protocol capability announcement ------------------
// Doubles as the "is this watchface one of ours?" test: we must claim a watchface's UUID before
// we can receive anything from it, so the claim is provisional and this parse confirms it.

// Build a serialized dictionary the way dict.c does: [u8 count] then per tuple
// [u32 key][u8 type][u16 len][value].
static uint8_t g_dict[128];
static uint16_t g_dict_len;

static void dict_begin(uint8_t count) {
  g_dict[0] = count;
  g_dict_len = 1;
}

static void dict_put(uint32_t key, uint8_t type, uint16_t len, const uint8_t *val) {
  uint8_t *p = g_dict + g_dict_len;
  p[0] = (uint8_t)key;
  p[1] = (uint8_t)(key >> 8);
  p[2] = (uint8_t)(key >> 16);
  p[3] = (uint8_t)(key >> 24);
  p[4] = type;
  p[5] = (uint8_t)len;
  p[6] = (uint8_t)(len >> 8);
  memcpy(p + 7, val, len);
  g_dict_len += 7 + len;
}

static void dict_put_uint(uint32_t key, uint32_t value, uint16_t width) {
  uint8_t v[4] = {
    (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)
  };
  dict_put(key, 2 /* TUPLE_UINT */, width, v);
}

// What pebble-glucose-watchface actually sends (main.c: uint8 version, uint32 caps, uint8 hours).
static void dict_real_announce(void) {
  dict_begin(3);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG | CAP_IOB | CAP_STATUS, 4);
  dict_put_uint(KEY_GRAPH_HOURS, 24, 1);
}

static void section_announce(void) {
  printf("  Section 9: capability announcement parse\n");
  MinimedGlucoseAnnounce a;

  dict_real_announce();
  check("real watchface announcement accepted",
        minimed_glucose_parse_announce(g_dict, g_dict_len, &a));
  check("caps decoded", a.caps == (CAP_BG | CAP_IOB | CAP_STATUS));
  check("graph hours decoded", a.graph_hours == 24);
  check("version decoded", a.version == PROTOCOL_VERSION);

  // GRAPH_HOURS is optional; its absence means no graph rather than a parse failure.
  dict_begin(2);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 4);
  check("announcement without GRAPH_HOURS accepted",
        minimed_glucose_parse_announce(g_dict, g_dict_len, &a) && a.graph_hours == 0);

  // The capabilities the glucose watchface announces, every protocol bit it understands.
  {
    const uint32_t all = CAP_BG | CAP_TREND_ARROW | CAP_DELTA | CAP_IOB | CAP_STATUS |
                         CAP_SENDER_BATTERY | CAP_PUMP_CONNECTED | CAP_MEAL | CAP_PREDICTION |
                         CAP_IOB_TOTAL | CAP_HYPO | CAP_MEAL_LIST | CAP_PUMP_LINK_STATE |
                         CAP_BG_ENTRIES;
    dict_begin(2);
    dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
    dict_put_uint(KEY_CAPABILITIES, all, 4);
    check("an announcement with every capability bit is accepted",
          minimed_glucose_parse_announce(g_dict, g_dict_len, &a) && a.caps == all);
    dict_begin(2);
    dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
    dict_put_uint(KEY_CAPABILITIES, CAP_BG | CAP_PUMP_LINK_STATE | CAP_BG_ENTRIES, 4);
    check("the pump-link-state and fingerstick bits are accepted",
          minimed_glucose_parse_announce(g_dict, g_dict_len, &a));
  }

  // The history server's answer rides on the announcement keys.
  dict_begin(3);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG | CAP_HISTORY_EXPORT, 4);
  dict_put_uint(KEY_EXPORT_CURSOR, 740793, 4);
  check("export cursor is read",
        minimed_glucose_parse_announce(g_dict, g_dict_len, &a) && a.has_export_cursor &&
            a.export_cursor == 740793 && (a.caps & CAP_HISTORY_EXPORT));
  dict_begin(3);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 4);
  dict_put_uint(KEY_EXPORT_CURSOR, 5, 4);
  check("export cursor without the capability is ignored",
        minimed_glucose_parse_announce(g_dict, g_dict_len, &a) && !a.has_export_cursor);
  dict_begin(2);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG | CAP_HISTORY_EXPORT, 4);
  check("an announcement without cursor has none",
        minimed_glucose_parse_announce(g_dict, g_dict_len, &a) && !a.has_export_cursor &&
            a.export_cursor == 0);
  dict_begin(3);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG | CAP_HISTORY_EXPORT, 4);
  dict_put_uint(KEY_EXPORT_CURSOR, 1, 3);
  check("a cursor of a bad width is not an announcement",
        !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  // Narrower encodings of the same number are the same number.
  dict_begin(2);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 1);
  check("uint8 capabilities accepted",
        minimed_glucose_parse_announce(g_dict, g_dict_len, &a) && a.caps == CAP_BG);

  // A newer watchface may ask for more than this sender knows: it still gets what can be provided.
  dict_begin(2);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG | CAP_IOB | 0x80000000u, 4);
  check("unknown capability bits ignored",
        minimed_glucose_parse_announce(g_dict, g_dict_len, &a) && a.caps == (CAP_BG | CAP_IOB));

  // Unknown keys must not break us, or the protocol can never grow.
  dict_begin(3);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 4);
  dict_put_uint(7 /* reserved */, 1234, 4);
  check("unknown key ignored", minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  // --- Rejections: these are foreign watchfaces, not ours.
  dict_begin(1);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  check("version alone rejected", !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  dict_begin(1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 4);
  check("capabilities alone rejected", !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  dict_begin(2);
  dict_put_uint(KEY_PROTOCOL_VERSION, 2, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 4);
  check("wrong protocol version rejected", !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  dict_begin(2);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, 0, 4);
  check("zero capabilities rejected", !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  dict_begin(2);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, 0x200, 4); // bit 9 is not a defined capability
  check("only undefined capability bits rejected",
        !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  // A plausible foreign watchface: low raw keys, but strings rather than our value shapes.
  dict_begin(2);
  dict_put(KEY_PROTOCOL_VERSION, 1 /* TUPLE_CSTRING */, 4, (const uint8_t *)"abc");
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 4);
  check("cstring in key 0 rejected", !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  // Truncation must not read past the buffer.
  dict_real_announce();
  check("truncated dictionary rejected",
        !minimed_glucose_parse_announce(g_dict, (uint16_t)(g_dict_len - 3), &a));
  check("empty buffer rejected", !minimed_glucose_parse_announce(g_dict, 0, &a));

  // A count that overstates the tuples present.
  dict_begin(5);
  dict_put_uint(KEY_PROTOCOL_VERSION, PROTOCOL_VERSION, 1);
  dict_put_uint(KEY_CAPABILITIES, CAP_BG, 4);
  check("overstated tuple count rejected", !minimed_glucose_parse_announce(g_dict, g_dict_len, &a));

  printf("\n");
}

// --- Section 6: 30-minute glucose predictor ---------------------------------
// The C port against the numpy model on recorded vectors (cheap_testvec.bin, written by
// sugar_predictor/metabonet/export_cheap_fw.py), and the state builder against hand-made timelines.

// Two blocks, each "int32 count" then count records of one MinimedPredictCheapIn and the expected
// forecast: random held-out windows with their states as they stood, then a day of consecutive
// ticks whose states the C carries itself.
static int read_cheap_record(FILE *f, MinimedPredictCheapIn *in, float *want) {
  return fread(in, sizeof *in, 1, f) == 1 && fread(want, sizeof *want, 1, f) == 1;
}

static void check_cheap_vectors(void) {
  // Recorded from held-out MetaboNet windows and not committed; without the file the check is
  // skipped. CHEAP_TESTVEC overrides the path (sugar_predictor/firmware/cheap_testvec.bin).
  const char *path = getenv("CHEAP_TESTVEC");
  FILE *f = fopen(path ? path : "cheap_testvec.bin", "rb");
  if (!f) {
    printf("    [skip] cheap_testvec.bin not present: numpy vector check not run\n");
    return;
  }
  int n = 0, bad = 0, bad_stream = 0, bad_state = 0, ok = fread(&n, sizeof n, 1, f) == 1;
  const int n_point = n;
  double worst = 0.0;
  for (int i = 0; ok && i < n_point; i++) {
    MinimedPredictCheapIn in;
    float want;
    if (!read_cheap_record(f, &in, &want)) {
      ok = 0;
      break;
    }
    const double e = fabs((double)minimed_predict_cheap(&in) - want);
    if (e > worst)
      worst = e;
    if (e > 0.05)
      bad++;
  }
  check("point vectors read", ok && n_point == 2000);
  check("C forecast matches numpy on every point vector (worst < 0.05 mg/dL)", ok && bad == 0);

  int n_stream = 0;
  ok = ok && fread(&n_stream, sizeof n_stream, 1, f) == 1;
  MinimedPredictCheapIn dev;
  memset(&dev, 0, sizeof dev);
  double worst_stream = 0.0;
  for (int i = 0; ok && i < n_stream; i++) {
    MinimedPredictCheapIn rec;
    float want;
    if (!read_cheap_record(f, &rec, &want)) {
      ok = 0;
      break;
    }
    if (i == 0) {
      dev = rec; // seed the states once
    } else {
      for (int k = 0; k < 4; k++) { // the state the C left must be the one numpy had here
        const double e = fabs(dev.ema[k] - rec.ema[k]) / (fabs(rec.ema[k]) + 1e-3);
        if (e > 1e-4)
          bad_state++;
      }
      memcpy(dev.bg, rec.bg, sizeof dev.bg); // new readings in; dev.ema stays the C's own
      dev.tod_sin = rec.tod_sin;
      dev.tod_cos = rec.tod_cos;
      dev.ins_prev = rec.ins_prev;
      dev.carb_prev = rec.carb_prev;
    }
    const double e = fabs((double)minimed_predict_cheap(&dev) - want);
    if (e > worst_stream)
      worst_stream = e;
    if (e > 0.05)
      bad_stream++;
  }
  fclose(f);
  check("stream vectors read", ok && n_stream == 288);
  check("a day of carried states keeps matching numpy", ok && bad_stream == 0 && bad_state == 0);
  printf("    (point worst %.5f mg/dL, stream worst %.5f mg/dL)\n", worst, worst_stream);
}

static void section_predict(void) {
  printf("  Section 10: glucose predictor\n");
  check_cheap_vectors();

  // State builder. 2026-06-26 (a Friday) 10:00:00 local, in a zone 2 h east of UTC.
  const int32_t tz = 2 * 3600;
  const uint32_t now = 1782460800u; // 2026-06-26 08:00:00 UTC
  MinimedPredictState st;
  MinimedPrediction p;
  minimed_predict_reset(&st);
  check("no readings, no prediction", !minimed_predict_run(&st, now, tz, &p));
  for (int i = 47; i >= 0; i--) {
    minimed_predict_add_bg(&st, now - (uint32_t)i * 300, 120);
  }
  check("a flat 4 h history predicts something near flat",
        minimed_predict_run(&st, now, tz, &p) && p.mgdl > 90.0f && p.mgdl < 150.0f);
  check("a stale newest reading gives no prediction",
        !minimed_predict_run(&st, now + 20 * 60, tz, &p));

  // A sensor that samples on the middle of the 5-minute marks: the timestamps jitter around
  // 150 s past the mark, and no reading may share a cell with another.
  {
    MinimedPredictState mid;
    minimed_predict_reset(&mid);
    static const int jitter[] = {0, -1, 1, -2, 0, 2, -1, 1, 0, -3, 3, -1};
    const uint32_t base = now + 150;
    for (int i = 47; i >= 0; i--) {
      minimed_predict_add_bg(&mid, (uint32_t)((int32_t)(base - (uint32_t)i * 300) + jitter[i % 12]),
                             120);
    }
    check("readings on the middle of the marks fill every cell",
          minimed_predict_run(&mid, base, tz, &p) && p.bg_cells == 48);
  }

  // Shape checks only: the model is mean-reverting, so a rise does not simply continue. A steep
  // fall must forecast lower than a rise.
  MinimedPrediction rising, falling;
  MinimedPredictState r, fl;
  minimed_predict_reset(&r);
  minimed_predict_reset(&fl);
  for (int i = 47; i >= 0; i--) {
    minimed_predict_add_bg(&r, now - (uint32_t)i * 300, 100 + (47 - i) * 2);
    minimed_predict_add_bg(&fl, now - (uint32_t)i * 300, 194 - (47 - i) * 2);
  }
  check("a rise and a fall predict differently", minimed_predict_run(&r, now, tz, &rising) &&
                                                     minimed_predict_run(&fl, now, tz, &falling) &&
                                                     rising.mgdl != falling.mgdl);
  MinimedPredictState lo;
  minimed_predict_reset(&lo);
  for (int i = 47; i >= 0; i--) {
    minimed_predict_add_bg(&lo, now - (uint32_t)i * 300, 200 - (47 - i) * 3);
  }
  MinimedPrediction plo;
  check("a steep fall forecasts lower than a rise",
        minimed_predict_run(&lo, now, tz, &plo) && plo.mgdl < rising.mgdl);
  MinimedPredictState g = r; // the same rise, with a gap of missing readings
  minimed_predict_reset(&g);
  for (int i = 47; i >= 0; i--) {
    if (i >= 20 && i <= 30)
      continue;
    minimed_predict_add_bg(&g, now - (uint32_t)i * 300, 100 + (47 - i) * 3);
  }
  MinimedPrediction gap;
  check("gaps are carried forward and still predict",
        minimed_predict_run(&g, now, tz, &gap) && gap.mgdl > 100.0f);

  // Insulin and carbs are read from cells strictly before the newest, so an entry in the newest
  // cell must not move the prediction, and one earlier must.
  MinimedPredictState a = st, b = st;
  minimed_predict_add_insulin(&a, now, 5.0f);
  MinimedPrediction pa, pb, p0;
  minimed_predict_run(&st, now, tz, &p0);
  check("insulin in the newest cell is ignored",
        minimed_predict_run(&a, now, tz, &pa) && pa.mgdl == p0.mgdl);
  minimed_predict_add_insulin(&b, now - 3600, 5.0f);
  minimed_predict_add_carbs(&b, now - 1800, 60.0f);
  check("an earlier bolus and meal change the prediction",
        minimed_predict_run(&b, now, tz, &pb) && pb.mgdl != p0.mgdl);

  // The cells older than the 4 h window, still in the ring, seed the net's decaying sums. Compare
  // with a plain replay of every ring cell, oldest first, through the model itself.
  MinimedPredictState ring, ring_no_old;
  minimed_predict_reset(&ring);
  minimed_predict_reset(&ring_no_old);
  for (int k = MINIMED_PREDICT_CELLS - 1; k >= 0; k--) {
    minimed_predict_add_bg(&ring, now - (uint32_t)k * 300, 120);
    minimed_predict_add_bg(&ring_no_old, now - (uint32_t)k * 300, 120);
  }
  float ins_at[MINIMED_PREDICT_CELLS] = {0}, carb_at[MINIMED_PREDICT_CELLS] = {0};
  ins_at[55] = 3.0f; // 4.6 h ago: outside the window, inside the ring
  ins_at[20] = 1.5f;
  carb_at[52] = 40.0f;
  carb_at[9] = 25.0f;
  for (int k = 0; k < MINIMED_PREDICT_CELLS; k++) {
    if (ins_at[k] > 0)
      minimed_predict_add_insulin(&ring, now - (uint32_t)k * 300, ins_at[k]);
    if (carb_at[k] > 0)
      minimed_predict_add_carbs(&ring, now - (uint32_t)k * 300, carb_at[k]);
    if (k < 48 && ins_at[k] > 0) {
      minimed_predict_add_insulin(&ring_no_old, now - (uint32_t)k * 300, ins_at[k]);
    }
    if (k < 48 && carb_at[k] > 0) {
      minimed_predict_add_carbs(&ring_no_old, now - (uint32_t)k * 300, carb_at[k]);
    }
  }
  MinimedPredictCheapIn ref;
  memset(&ref, 0, sizeof ref);
  for (int i = 0; i < MINIMED_PREDICT_CGM_CELLS; i++)
    ref.bg[i] = 120.0f;
  const float minutes = (float)((int64_t)(now + (uint32_t)tz) % 86400) / 60.0f;
  ref.tod_sin = sinf(6.28318530717958647692f * minutes / 1440.0f);
  ref.tod_cos = cosf(6.28318530717958647692f * minutes / 1440.0f);
  for (int k = MINIMED_PREDICT_CELLS - 1; k >= 2; k--) { // every cell that ended before the last
    ref.ema[0] = ref.ema[0] * ch_ema_decay[0] + ins_at[k];
    ref.ema[1] = ref.ema[1] * ch_ema_decay[1] + ins_at[k];
    ref.ema[2] = ref.ema[2] * ch_ema_decay[2] + carb_at[k];
    ref.ema[3] = ref.ema[3] * ch_ema_decay[3] + carb_at[k];
  }
  ref.ins_prev = ins_at[1];
  ref.carb_prev = carb_at[1];
  const float want_ring = minimed_predict_cheap(&ref);
  MinimedPrediction pr, pn;
  check("the run equals a straight replay of the whole ring",
        minimed_predict_run(&ring, now, tz, &pr) && fabsf(pr.mgdl - want_ring) < 1e-3f);
  check("a bolus older than the window still reaches the forecast",
        minimed_predict_run(&ring_no_old, now, tz, &pn) && pn.mgdl != pr.mgdl);

  // An event in a cell newer than anything so far advances the ring and clears what it passes.
  MinimedPredictState w;
  minimed_predict_reset(&w);
  minimed_predict_add_bg(&w, now, 110);
  minimed_predict_add_bg(&w, now + 64 * 300, 130);
  check("advancing past the ring drops the old reading",
        minimed_predict_run(&w, now + 64 * 300, tz, &p) && p.mgdl > 0.0f);
  minimed_predict_add_bg(&w, now, 90); // far older than the ring: ignored
  check("a reading older than the ring is ignored",
        minimed_predict_run(&w, now + 64 * 300, tz, &p));

  // The net knows the time of day, not the weekday: the same time a week apart forecasts the same.
  MinimedPredictState d1, d2;
  minimed_predict_reset(&d1);
  minimed_predict_reset(&d2);
  for (int i = 47; i >= 0; i--) {
    minimed_predict_add_bg(&d1, now - (uint32_t)i * 300, 120);
    minimed_predict_add_bg(&d2, now - (uint32_t)i * 300 + 7 * 86400, 120);
  }
  MinimedPrediction q1, q2;
  check("the same weekday a week apart predicts the same",
        minimed_predict_run(&d1, now, tz, &q1) &&
            minimed_predict_run(&d2, now + 7 * 86400, tz, &q2) && q1.mgdl == q2.mgdl);

  // The net's iob/cob sums want up to 15 h to settle (cheap.h), far beyond the ring's 64-cell,
  // 5.33 h depth. A bolus must still nudge the forecast long after its own cell has aged out of
  // the ring, as long as the device kept running in between -- this is what minimed_predict_state's
  // settled ema is for; it must not reset to zero just because the ring moved on.
  MinimedPredictState warm, cold;
  minimed_predict_reset(&warm);
  minimed_predict_reset(&cold);
  const int gap_cells = MINIMED_PREDICT_CELLS + 20; // 7 h: past the ring, short of full settling
  const uint32_t start = now - (uint32_t)(gap_cells) * 300;
  for (int i = MINIMED_PREDICT_CELLS - 1; i >= 0; i--) {
    minimed_predict_add_bg(&warm, start - (uint32_t)i * 300, 120);
    minimed_predict_add_bg(&cold, start - (uint32_t)i * 300, 120);
  }
  minimed_predict_add_insulin(&warm, start, 8.0f); // a big bolus, only in `warm`
  // Run both rings forward one cell at a time, as the live device does, well past the point
  // where the bolus's own cell is evicted.
  for (uint32_t ts = start + 300; ts <= now; ts += 300) {
    minimed_predict_add_bg(&warm, ts, 120);
    minimed_predict_add_bg(&cold, ts, 120);
  }
  MinimedPrediction pw, pc;
  check("a bolus long evicted from the ring still nudges the forecast",
        minimed_predict_run(&warm, now, tz, &pw) && minimed_predict_run(&cold, now, tz, &pc) &&
            pw.mgdl != pc.mgdl);
}

static void section_basal_iob(void) {
  printf("-- Basal IOB --\n");
  const uint32_t now = 1800000000u;
  MinimedBasalIobState st;
  minimed_basal_iob_reset(&st);
  check("empty state: 0", minimed_basal_iob_mu(&st, now) == 0);

  minimed_basal_iob_add_micro(&st, now, 0.5f);
  check("a microbolus just given counts in full", minimed_basal_iob_mu(&st, now) == 500);
  check("half of it is left after half of the active time",
        minimed_basal_iob_mu(&st, now + MINIMED_IOB_AIT_SECS / 2) == 250);
  check("none is left after the active time",
        minimed_basal_iob_mu(&st, now + MINIMED_IOB_AIT_SECS) == 0);

  MinimedBasalIobState m;
  minimed_basal_iob_reset(&m);
  minimed_basal_iob_set_basal(&m, now - 3600, 1.2f);
  const int32_t manual = minimed_basal_iob_mu(&m, now);
  check("manual 1.2 U/h for an hour leaves 0.8 to 0.95 U", manual > 800 && manual < 950);
  minimed_basal_iob_set_basal(&m, now - 3600, 0.0f);
  check("a suspended pump (rate 0) adds none", minimed_basal_iob_mu(&m, now) == 0);

  MinimedBasalIobState old;
  minimed_basal_iob_reset(&old);
  minimed_basal_iob_add_micro(&old, now - 3 * 3600, 1.0f);
  check("delivery from 3 h ago is spent", minimed_basal_iob_mu(&old, now) == 0);
  minimed_basal_iob_add_micro(&old, now, 0.2f);
  minimed_basal_iob_add_micro(&old, now - 3 * 3600, 1.0f);
  check("a microbolus older than the ring is dropped", minimed_basal_iob_mu(&old, now) == 200);
}

static void section_predict_score(void) {
  printf("-- Forecast score --\n");
  MinimedPredictScore sc;
  minimed_predict_score_reset(&sc);
  int32_t err = 0;
  check("nothing scored yet", minimed_predict_score_rmse_x10(&sc, false) == 0);

  minimed_predict_score_note(&sc, 1000, 150, 140); // due 2800
  minimed_predict_score_note(&sc, 1300, 120, 130); // due 3100
  check("too early: not scored", !minimed_predict_score_actual(&sc, 2500, 100, &err));
  check("in tolerance: scored", minimed_predict_score_actual(&sc, 2900, 140, &err) && err == 10);
  check("count is 1", sc.count == 1);
  check("rmse 10.0, baseline 0.0", minimed_predict_score_rmse_x10(&sc, false) == 100 &&
                                       minimed_predict_score_rmse_x10(&sc, true) == 0);
  check("the second forecast is still pending", sc.pending == 1);
  check("a forecast whose reading was missed is dropped",
        !minimed_predict_score_actual(&sc, 3300, 100, &err) && sc.pending == 0);
  minimed_predict_score_note(&sc, 4000, 100, 100);
  minimed_predict_score_actual(&sc, 5800, 90, &err);
  check("two scored: rmse sqrt((100+100)/2) = 10.0",
        minimed_predict_score_rmse_x10(&sc, false) == 100);
  for (int i = 0; i < 20; i++)
    minimed_predict_score_note(&sc, 10000 + i, 100, 100);
  check("pending stays bounded", sc.pending == MINIMED_SCORE_PENDING);
}

// --- Section 12: hypo (treat-or-wait) model ------------------------------------------------------
// The C port against the numpy model on recorded test-split vectors (hypo_testvec.bin, written by
// sugar_predictor/export_hypo_trunk_c.py). Reuses the predictor's own MinimedPredictWindow.
static void section_hypo(void) {
  printf("  Section 12: hypo treat-or-wait model\n");
  // hypo_testvec.bin is recorded from one wearer's data; without it the vector check is skipped
  // (regenerate with sugar_predictor/export_hypo_trunk_c.py and copy it here).
  FILE *f = fopen("hypo_testvec.bin", "rb");
  if (!f)
    printf("    [skip] hypo_testvec.bin not present: numpy vector check not run\n");
  if (f) {
    // Per record: bg, ins, carb (48 floats each), then 11 reference floats: [0] unused, [1] time of
    // day in radians, [2..10] the nine outputs in MinimedHypoPrediction order.
    enum {
      NOUT = 9
    };
    static const double tol[NOUT] = {1e-2, 1e-2, 1e-2, 1e-2, 1e-2, 1e-3, 1e-3, 1e-3, 1e-1};
    uint32_t n = 0, hist = 0;
    int got = fread(&n, 4, 1, f) == 1 && fread(&hist, 4, 1, f) == 1;
    double worst[NOUT] = {0};
    for (uint32_t r = 0; got && r < n; r++) {
      MinimedPredictWindow in;
      float ref[11];
      if (fread(in.bg, 4, MINIMED_PREDICT_WINDOW, f) != MINIMED_PREDICT_WINDOW ||
          fread(in.ins, 4, MINIMED_PREDICT_WINDOW, f) != MINIMED_PREDICT_WINDOW ||
          fread(in.carb, 4, MINIMED_PREDICT_WINDOW, f) != MINIMED_PREDICT_WINDOW ||
          fread(ref, 4, 11, f) != 11) {
        got = 0;
        break;
      }
      in.tod_sin = sinf(ref[1]);
      in.tod_cos = cosf(ref[1]);
      MinimedHypoPrediction out;
      minimed_hypo_eval(&in, 0.3f, &out);
      const double have[NOUT] = {out.nadir_untreated, out.nadir_treated, out.mins_untreated,
                                 out.mins_treated,    out.mins_saved,    out.p_low,
                                 out.p_severe,        out.p_over,        out.treat_pct};
      for (int k = 0; k < NOUT; k++) {
        const double d = fabs(have[k] - (double)ref[2 + k]);
        if (d > worst[k])
          worst[k] = d;
      }
    }
    fclose(f);
    check("hypo vectors read", got && hist == MINIMED_PREDICT_WINDOW && n > 0);
    check("C nadir_untreated matches numpy (worst < 0.01 mg/dL)", worst[0] < tol[0]);
    check("C nadir_treated matches numpy (worst < 0.01 mg/dL)", worst[1] < tol[1]);
    check("C mins_untreated and mins_treated match numpy (worst < 0.01 min)",
          worst[2] < tol[2] && worst[3] < tol[3] && worst[4] < tol[4]);
    check("C p_low and p_severe match numpy (worst < 0.001)",
          worst[5] < tol[5] && worst[6] < tol[6]);
    check("C p_over matches numpy (worst < 0.001)", worst[7] < tol[7]);
    check("C treat_pct matches numpy (worst < 0.1)", worst[8] < tol[8]);
  }

  // should_evaluate gate: hand-made timelines.
  MinimedPredictWindow flat;
  memset(&flat, 0, sizeof(flat));
  for (int i = 0; i < MINIMED_PREDICT_WINDOW; i++)
    flat.bg[i] = 120.0f;
  flat.tod_cos = 1.0f;
  check("a flat trace above the trigger is not evaluated", !minimed_hypo_should_evaluate(&flat));

  MinimedPredictWindow falling;
  memset(&falling, 0, sizeof(falling));
  for (int i = 0; i < MINIMED_PREDICT_WINDOW; i++)
    falling.bg[i] = 200.0f - (float)i * 3.0f;
  falling.tod_cos = 1.0f;
  check("a steep fall through the trigger is evaluated", minimed_hypo_should_evaluate(&falling));

  MinimedPredictWindow early;
  memset(&early, 0, sizeof(early));
  for (int i = 0; i < MINIMED_PREDICT_WINDOW; i++)
    early.bg[i] = 120.0f;
  early.bg[47] = 105.0f; // 5.8 mmol/L and falling: inside the 6.0 early band
  early.tod_cos = 1.0f;
  check("a fall under 6.0 mmol/L is evaluated", minimed_hypo_should_evaluate(&early));
  early.bg[47] = 110.0f;
  check("a fall still above 6.0 mmol/L is not", !minimed_hypo_should_evaluate(&early));

  MinimedHypoPrediction out;
  minimed_hypo_eval(&falling, 0.3f, &out);
  check("treat_pct is a percentage", out.treat_pct >= 0.0f && out.treat_pct <= 100.0f);
  check("p_low is a probability", out.p_low >= 0.0f && out.p_low <= 1.0f);
  check("mins_saved = untreated - treated",
        fabsf(out.mins_saved - (out.mins_untreated - out.mins_treated)) < 1e-3f);
  check("carbs cannot lower the treated nadir below the untreated one",
        out.nadir_treated >= out.nadir_untreated - 1e-3f);
  check("carbs cannot lengthen the treated low beyond the untreated one",
        out.mins_treated <= out.mins_untreated + 1e-3f);

  // falling_fast: the early gate for a reading still above the trigger but dropping at the
  // physiological worst-case rate (>=3 mg/dL/min) and projected to cross the low line within 30
  // min.
  check("already at/below the trigger is should_evaluate's job, not this gate",
        !minimed_hypo_falling_fast(&falling)); // falling.bg[47] is well under 90

  MinimedPredictWindow flat_high;
  memset(&flat_high, 0, sizeof(flat_high));
  for (int i = 0; i < MINIMED_PREDICT_WINDOW; i++)
    flat_high.bg[i] = 120.0f;
  flat_high.tod_cos = 1.0f;
  check("flat above the trigger is not a fast fall", !minimed_hypo_falling_fast(&flat_high));

  MinimedPredictWindow slow_fall;
  memset(&slow_fall, 0, sizeof(slow_fall));
  for (int i = 0; i < MINIMED_PREDICT_WINDOW; i++)
    slow_fall.bg[i] = 150.0f;
  slow_fall.bg[45] = 140.0f;
  slow_fall.bg[46] = 130.0f;
  slow_fall.bg[47] = 120.0f; // -30 over 15 min = -2 mg/dL/min: an ordinary decline
  slow_fall.tod_cos = 1.0f;
  check("an ordinary (sub-3 mg/dL/min) decline does not trigger the early gate",
        !minimed_hypo_falling_fast(&slow_fall));

  MinimedPredictWindow fast_fall;
  memset(&fast_fall, 0, sizeof(fast_fall));
  for (int i = 0; i < MINIMED_PREDICT_WINDOW; i++)
    fast_fall.bg[i] = 170.0f;
  fast_fall.bg[45] = 150.0f;
  fast_fall.bg[46] = 130.0f;
  fast_fall.bg[47] = 115.0f; // -55 over 15 min = -3.67 mg/dL/min, still above 108
  fast_fall.tod_cos = 1.0f;
  check("a >=3 mg/dL/min fall projected under 70 within 30 min triggers the early gate",
        minimed_hypo_falling_fast(&fast_fall));

  MinimedPredictWindow fast_fall_high;
  memcpy(&fast_fall_high, &fast_fall, sizeof(fast_fall_high));
  for (int i = 0; i < MINIMED_PREDICT_WINDOW; i++)
    fast_fall_high.bg[i] += 40.0f; // now 155: past the ceiling
  check("the same fast fall does not fire once the reading is too far above the trigger",
        !minimed_hypo_falling_fast(&fast_fall_high));
}

static void section_inventory(void) {
  printf("\n== inventory ==\n");
  MinimedInventory inv;
  minimed_inventory_init(&inv);
  check("a new inventory is not configured", !minimed_inventory_configured(&inv));
  check("it has no low items", minimed_inventory_low_mask(&inv) == 0);
  check("there is nothing to suggest",
        minimed_inventory_suggest(&inv, MINIMED_INV_EVENT_RESERVOIR) == MINIMED_INV_NO_PLACE);
  check("fixed place names", strcmp(minimed_inventory_place_name(0), "Home") == 0 &&
                                 strcmp(minimed_inventory_place_name(1), "Darling") == 0 &&
                                 strcmp(minimed_inventory_place_name(2), "Stash") == 0 &&
                                 minimed_inventory_place_name(3)[0] == '\0');

  check("switch a place on", minimed_inventory_set_active(&inv, 0, true));
  check("one place on is the only place", minimed_inventory_only_place(&inv) == 0 &&
                                              minimed_inventory_configured(&inv) &&
                                              minimed_inventory_num_active(&inv) == 1);
  check("a place that is not there is refused", !minimed_inventory_set_active(&inv, 3, true));
  minimed_inventory_set_active(&inv, 1, true);
  check("two places on have no only place",
        minimed_inventory_only_place(&inv) == MINIMED_INV_NO_PLACE &&
            minimed_inventory_num_active(&inv) == 2);

  minimed_inventory_set_count(&inv, 0, MINIMED_INV_INSULIN, 20);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_RESERVOIR, 5);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_SET, 4);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_SENSOR, 1);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_INSULIN, 10);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_RESERVOIR, 3);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SET, 0);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SENSOR, 2);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_SET, 9);
  check("a count is cut at the maximum",
        minimed_inventory_set_count(&inv, 2, MINIMED_INV_SENSOR, 5000) &&
            minimed_inventory_count(&inv, 2, MINIMED_INV_SENSOR) == 999);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_SENSOR, 7);
  check("a place that is not there is refused for a count",
        !minimed_inventory_set_count(&inv, 5, MINIMED_INV_SET, 1) &&
            minimed_inventory_count(&inv, 5, MINIMED_INV_SET) == 0);
  check("the total counts the places that are on", minimed_inventory_total(&inv, MINIMED_INV_INSULIN) == 30 &&
                                                       minimed_inventory_total(&inv, MINIMED_INV_SET) == 4 &&
                                                       minimed_inventory_total(&inv, MINIMED_INV_SENSOR) == 3);
  check("adjust does not go below zero", minimed_inventory_adjust(&inv, 1, MINIMED_INV_SET, -3) &&
                                             minimed_inventory_count(&inv, 1, MINIMED_INV_SET) == 0);
  check("adjust is cut at the maximum", minimed_inventory_adjust(&inv, 1, MINIMED_INV_SET, 5000) &&
                                            minimed_inventory_count(&inv, 1, MINIMED_INV_SET) ==
                                                999);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SET, 0);

  // A new reservoir: only place 0 holds all three items, and place 2 is off.
  check("suggest the one place that holds everything",
        minimed_inventory_suggest(&inv, MINIMED_INV_EVENT_RESERVOIR) == 0);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_RESERVOIR);
  check("the reservoir items are pending",
        minimed_inventory_pending_mask(&inv) == MINIMED_INV_EVENT_RESERVOIR);
  check("booking from a stocked place is not short",
        minimed_inventory_book(&inv, 0, MINIMED_INV_EVENT_RESERVOIR) == 0);
  check("insulin booked", minimed_inventory_count(&inv, 0, MINIMED_INV_INSULIN) == 10);
  check("reservoir booked", minimed_inventory_count(&inv, 0, MINIMED_INV_RESERVOIR) == 4);
  check("set booked", minimed_inventory_count(&inv, 0, MINIMED_INV_SET) == 3);
  check("sensor not touched", minimed_inventory_count(&inv, 0, MINIMED_INV_SENSOR) == 1);
  check("nothing is pending after booking", minimed_inventory_pending_mask(&inv) == 0);
  check("the place is remembered", inv.last_place[MINIMED_INV_RESERVOIR] == 0);

  // The last place wins while it holds everything, and an off place is never offered.
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SET, 9);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_INSULIN, 40);
  check("the last place wins over more stock",
        minimed_inventory_suggest(&inv, MINIMED_INV_EVENT_RESERVOIR) == 0);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_SET, 0);
  check("another place is offered when the last one is out",
        minimed_inventory_suggest(&inv, MINIMED_INV_EVENT_RESERVOIR) == 1);
  minimed_inventory_set_active(&inv, 1, false);
  check("a place that is off is never offered",
        minimed_inventory_suggest(&inv, MINIMED_INV_EVENT_RESERVOIR) == MINIMED_INV_NO_PLACE);
  check("a place that is off keeps its counts",
        minimed_inventory_count(&inv, 1, MINIMED_INV_SET) == 9);
  minimed_inventory_set_active(&inv, 1, true);

  // A booking from a place that is short.
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_RESERVOIR);
  check("a short place is reported",
        minimed_inventory_book(&inv, 0, MINIMED_INV_EVENT_RESERVOIR) == MINIMED_INV_BIT(MINIMED_INV_SET));
  check("a short count stops at zero", minimed_inventory_count(&inv, 0, MINIMED_INV_SET) == 0);

  // Two missed events are booked together, a skipped one books nothing.
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SENSOR, 3);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_SENSOR);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_SENSOR);
  check("both sensor uses are booked", minimed_inventory_book(&inv, 1, MINIMED_INV_EVENT_SENSOR) == 0 &&
                                           minimed_inventory_count(&inv, 1, MINIMED_INV_SENSOR) == 1);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_SENSOR);
  minimed_inventory_skip(&inv, MINIMED_INV_EVENT_SENSOR);
  check("a skipped use books nothing", minimed_inventory_pending_mask(&inv) == 0 &&
                                           minimed_inventory_count(&inv, 1, MINIMED_INV_SENSOR) == 1);
  check("booking from a place that is not there does nothing",
        minimed_inventory_book(&inv, 7, MINIMED_INV_EVENT_SENSOR) == 0);

  // Low stock.
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_SENSOR, 0);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SENSOR, 1);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_SENSOR, 0);
  check("one sensor left is low",
        (minimed_inventory_low_mask(&inv) & MINIMED_INV_BIT(MINIMED_INV_SENSOR)) != 0);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SENSOR, 4);
  check("four sensors are not low",
        (minimed_inventory_low_mask(&inv) & MINIMED_INV_BIT(MINIMED_INV_SENSOR)) == 0);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_SENSOR, 0);
  minimed_inventory_set_count(&inv, 1, MINIMED_INV_SENSOR, 0);
  minimed_inventory_set_active(&inv, 0, false);
  minimed_inventory_set_active(&inv, 1, false);
  check("with every place off nothing is low", minimed_inventory_low_mask(&inv) == 0);

  // Storage.
  minimed_inventory_init(&inv);
  minimed_inventory_set_active(&inv, 0, true);
  minimed_inventory_set_active(&inv, 2, true);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_INSULIN, 35);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_SENSOR, 258);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_SENSOR);
  minimed_inventory_touch(&inv, 2, 1796253185);
  inv.last_place[MINIMED_INV_SET] = 2;
  uint8_t blob[MINIMED_INV_BLOB_SIZE];
  const size_t size = minimed_inventory_serialize(&inv, blob, sizeof(blob));
  check("stored size", size == MINIMED_INV_BLOB_SIZE && size == 2 + 16 + 48 + 12);
  check("a small buffer is refused", minimed_inventory_serialize(&inv, blob, size - 1) == 0);
  MinimedInventory back;
  minimed_inventory_init(&back);
  check("load", minimed_inventory_deserialize(&back, blob, size));
  check("loaded places", back.active == 5 && minimed_inventory_is_active(&back, 2) &&
                             !minimed_inventory_is_active(&back, 1));
  check("loaded counts", minimed_inventory_count(&back, 0, MINIMED_INV_INSULIN) == 35 &&
                             minimed_inventory_count(&back, 2, MINIMED_INV_SENSOR) == 258);
  check("the time of the last change is one stored field",
        minimed_inventory_updated(&back, 2) == 1796253185 && minimed_inventory_updated(&back, 0) == 0 &&
            minimed_inventory_updated(&back, 7) == 0);
  check("loaded pending and last place",
        back.pending[MINIMED_INV_SENSOR] == 1 && back.last_place[MINIMED_INV_SET] == 2);
  uint8_t bad[MINIMED_INV_BLOB_SIZE];
  memcpy(bad, blob, size);
  bad[0] = 9;
  check("a wrong version is refused", !minimed_inventory_deserialize(&back, bad, size));
  check("a cut blob is refused", !minimed_inventory_deserialize(&back, blob, size - 1));
  {
    // A v4 blob, from before Tape: seven items, so every table is one entry narrower.
    enum { OLD = MINIMED_INV_ITEM_COUNT - 1 };
    uint8_t old[2 + 2 * OLD + 2 * MINIMED_INV_PLACES * OLD + 4 * MINIMED_INV_PLACES] = {0};
    old[0] = 4;
    old[1] = 5;
    for (int item = 0; item < OLD; item++) {
      old[2 + item] = MINIMED_INV_NO_PLACE;
    }
    old[2 + MINIMED_INV_SET] = 2;
    old[2 + OLD + MINIMED_INV_SENSOR] = 1;
    const size_t cnt = 2 + 2 * OLD + 2 * OLD * 2 + 2 * MINIMED_INV_NEEDLE; // place 2, needle
    old[cnt] = 20;
    MinimedInventory mig;
    minimed_inventory_init(&mig);
    check("a v4 blob loads", minimed_inventory_deserialize(&mig, old, sizeof(old)));
    check("a v4 blob keeps its counts and places",
          minimed_inventory_count(&mig, 2, MINIMED_INV_NEEDLE) == 20 && mig.active == 5 &&
              mig.last_place[MINIMED_INV_SET] == 2 && mig.pending[MINIMED_INV_SENSOR] == 1);
    check("a v4 blob has no tape", minimed_inventory_count(&mig, 2, MINIMED_INV_TAPE) == 0 &&
                                       mig.last_place[MINIMED_INV_TAPE] == MINIMED_INV_NO_PLACE);
    check("a cut v4 blob is refused",
          !minimed_inventory_deserialize(&mig, old, sizeof(old) - 1));
  }
  memcpy(bad, blob, size);
  bad[1] = 0xFF;                      // places that do not exist
  bad[2 + MINIMED_INV_SET] = 7;       // last place out of range
  bad[2 + 2 * MINIMED_INV_ITEM_COUNT] = 0xFF; // count 0xFFFF
  bad[3 + 2 * MINIMED_INV_ITEM_COUNT] = 0xFF;
  // The items counted by hand, and the decimals.
  minimed_inventory_init(&inv);
  minimed_inventory_set_active(&inv, 0, true);
  check("an empty hand-counted item does not warn",
        (minimed_inventory_low_mask(&inv) &
         (MINIMED_INV_BIT(MINIMED_INV_PEN) | MINIMED_INV_BIT(MINIMED_INV_NEEDLE) |
          MINIMED_INV_BIT(MINIMED_INV_SOLVENT) | MINIMED_INV_BIT(MINIMED_INV_TAPE))) == 0);
  minimed_inventory_set_active(&inv, 2, true);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_NEEDLE, 50);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_NEEDLE, 20);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_SOLVENT, 15);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_SOLVENT, 12);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_TAPE, 8);
  minimed_inventory_set_count(&inv, 2, MINIMED_INV_TAPE, 4);
  check("the hand-counted items add up over the places",
        minimed_inventory_total(&inv, MINIMED_INV_NEEDLE) == 70 &&
            minimed_inventory_total(&inv, MINIMED_INV_SOLVENT) == 27 &&
            minimed_inventory_total(&inv, MINIMED_INV_TAPE) == 12);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_RESERVOIR | MINIMED_INV_EVENT_SENSOR);
  minimed_inventory_book(&inv, 0, MINIMED_INV_EVENT_RESERVOIR | MINIMED_INV_EVENT_SENSOR);
  check("no event uses a hand-counted item",
        minimed_inventory_count(&inv, 0, MINIMED_INV_NEEDLE) == 50 &&
            minimed_inventory_count(&inv, 0, MINIMED_INV_SOLVENT) == 15 &&
            minimed_inventory_count(&inv, 0, MINIMED_INV_TAPE) == 8);

  // Decimals: stored in tenths.
  check("the items with a decimal are scaled by ten",
        minimed_inventory_item_scale(MINIMED_INV_INSULIN) == 10 &&
            minimed_inventory_item_scale(MINIMED_INV_PEN) == 10 &&
            minimed_inventory_item_scale(MINIMED_INV_SOLVENT) == 10 &&
            minimed_inventory_item_scale(MINIMED_INV_SENSOR) == 1 &&
            minimed_inventory_item_scale(MINIMED_INV_NEEDLE) == 1 &&
            minimed_inventory_item_scale(MINIMED_INV_TAPE) == 1);
  check("the maximum is 999 pieces or 999.9",
        minimed_inventory_item_max(MINIMED_INV_SENSOR) == 999 &&
            minimed_inventory_item_max(MINIMED_INV_SOLVENT) == 9999);
  char text[12];
  minimed_inventory_format(MINIMED_INV_INSULIN, 25, text, sizeof(text));
  check("a decimal is written with one place", strcmp(text, "2.5") == 0);
  minimed_inventory_format(MINIMED_INV_INSULIN, 3, text, sizeof(text));
  check("a part under one is written with a zero", strcmp(text, "0.3") == 0);
  minimed_inventory_format(MINIMED_INV_PEN, 100, text, sizeof(text));
  check("a whole decimal item keeps its place", strcmp(text, "10.0") == 0);
  minimed_inventory_format(MINIMED_INV_SENSOR, 25, text, sizeof(text));
  check("an item without a decimal is written whole", strcmp(text, "25") == 0);
  check("an item has a name", strcmp(minimed_inventory_item_name(MINIMED_INV_PEN), "Prefilled pens") == 0 &&
                                  minimed_inventory_item_name(MINIMED_INV_ITEM_COUNT)[0] == '\0');
  check("a count with a decimal is cut at 999.9",
        minimed_inventory_set_count(&inv, 0, MINIMED_INV_INSULIN, 60000) &&
            minimed_inventory_count(&inv, 0, MINIMED_INV_INSULIN) == 9999);

  // A part of a vial: a reservoir takes one whole piece.
  minimed_inventory_init(&inv);
  minimed_inventory_set_active(&inv, 0, true);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_INSULIN, 25);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_RESERVOIR, 5);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_SET, 5);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_RESERVOIR);
  minimed_inventory_book(&inv, 0, MINIMED_INV_EVENT_RESERVOIR);
  check("a reservoir takes one whole insulin piece off 2.5",
        minimed_inventory_count(&inv, 0, MINIMED_INV_INSULIN) == 15);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_RESERVOIR);
  minimed_inventory_add_pending(&inv, MINIMED_INV_EVENT_RESERVOIR);
  check("a part left short of the use is reported and emptied",
        minimed_inventory_book(&inv, 0, MINIMED_INV_EVENT_RESERVOIR) ==
                MINIMED_INV_BIT(MINIMED_INV_INSULIN) &&
            minimed_inventory_count(&inv, 0, MINIMED_INV_INSULIN) == 0);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_INSULIN, 10);
  check("a whole piece of insulin left is low", (minimed_inventory_low_mask(&inv) &
                                                  MINIMED_INV_BIT(MINIMED_INV_INSULIN)) != 0);
  minimed_inventory_set_count(&inv, 0, MINIMED_INV_INSULIN, 11);
  check("1.1 pieces of insulin is not low", (minimed_inventory_low_mask(&inv) &
                                              MINIMED_INV_BIT(MINIMED_INV_INSULIN)) == 0);

  check("a stored form that is wrong is repaired",
        minimed_inventory_deserialize(&back, bad, size) && back.active == 7 &&
            back.last_place[MINIMED_INV_SET] == MINIMED_INV_NO_PLACE &&
            minimed_inventory_count(&back, 0, MINIMED_INV_INSULIN) == 9999);
}
// --- Section 13: meal detector -------------------------------------------------------------------
// The C port against the numpy model on recorded test-subject windows (meal_testvec.bin, written
// by sugar_predictor/meal/export_meal_c.py), then the alert gate on hand-made windows.
static void section_meal(void) {
  printf("  Section 13: meal detector\n");
  FILE *f = fopen("meal_testvec.bin", "rb");
  if (!f) {
    printf("    [skip] meal_testvec.bin not present: numpy vector check not run\n");
  } else {
    // Per record: bg and ins (48 floats each), then the time of day in radians and the logit.
    uint32_t n = 0, hist = 0;
    int got = fread(&n, 4, 1, f) == 1 && fread(&hist, 4, 1, f) == 1;
    double worst = 0;
    for (uint32_t r = 0; got && r < n; r++) {
      MinimedPredictWindow in;
      float ref[2];
      memset(&in, 0, sizeof(in));
      if (fread(in.bg, 4, MINIMED_PREDICT_WINDOW, f) != MINIMED_PREDICT_WINDOW ||
          fread(in.ins, 4, MINIMED_PREDICT_WINDOW, f) != MINIMED_PREDICT_WINDOW ||
          fread(ref, 4, 2, f) != 2) {
        got = 0;
        break;
      }
      in.tod_sin = sinf(ref[0]);
      in.tod_cos = cosf(ref[0]);
      const double d = fabs((double)minimed_meal_score(&in) - (double)ref[1]);
      if (d > worst) {
        worst = d;
      }
    }
    fclose(f);
    check("meal vectors read", got && hist == MINIMED_PREDICT_WINDOW && n > 0);
    check("C meal logit matches numpy (worst < 0.01)", worst < 0.01);
  }

  check("score 0 is 50 percent", fabsf(minimed_meal_percent(0.0f) - 50.0f) < 1e-3f);
  check("the default level 21 percent sits at logit -1.3",
        minimed_meal_above_threshold(-1.3f, 21) && !minimed_meal_above_threshold(-1.4f, 21));
  check("level 0 always alerts, level 100 never", minimed_meal_above_threshold(-9.0f, 0) &&
        !minimed_meal_above_threshold(9.0f, 100));

  MinimedPredictWindow w;
  memset(&w, 0, sizeof(w));
  for (int k = 0; k < MINIMED_PREDICT_WINDOW; k++) {
    w.bg[k] = 130.0f;
  }
  check("a flat trace is open to an alert", minimed_meal_gate_open(&w));
  w.bg[47] = 125.0f;
  check("a newest reading under 7.0 mmol/L (126 mg/dL) closes the gate",
        !minimed_meal_gate_open(&w));
  w.bg[47] = 126.0f;
  check("126 mg/dL (7.0 mmol/L) does not", minimed_meal_gate_open(&w));
  w.bg[47] = 130.0f;
  w.bg[46] = 100.0f;
  check("a lower reading before the newest does not", minimed_meal_gate_open(&w));
  w.bg[46] = 130.0f;
  w.ins[46] = 4.0f;
  check("a bolus alone does not close the gate (the pump corrects a rise)",
        minimed_meal_gate_open(&w));
  w.ins[46] = 0.0f;
  w.carb[47] = 40.0f;
  check("a carb entry now closes the gate", !minimed_meal_gate_open(&w));
  w.carb[47] = 0.0f;
  w.carb[38] = 40.0f; // 45 minutes ago
  check("a carb entry 45 minutes ago closes the gate", !minimed_meal_gate_open(&w));
  w.carb[38] = 0.0f;
  w.carb[37] = 15.0f; // 50 minutes ago
  check("a snack of 15 g 50 minutes ago does not", minimed_meal_gate_open(&w));
  w.carb[37] = 16.0f;
  check("a meal above 15 g 50 minutes ago closes the gate", !minimed_meal_gate_open(&w));
  w.carb[37] = 0.0f;
  w.carb[0] = 65.0f; // 3 h 55 min ago, the oldest cell of the window
  check("a meal at the far end of the 4 h window closes the gate", !minimed_meal_gate_open(&w));
  w.carb[0] = 10.0f;
  check("a snack there does not", minimed_meal_gate_open(&w));
  w.carb[0] = 0.0f;
  w.carb[45] = 10.0f; // 10 minutes ago
  check("a snack in the last 45 minutes closes the gate", !minimed_meal_gate_open(&w));
  w.carb[45] = 0.0f;
  w.bg[43] = 65.0f;
  check("a reading under 70 in the last 30 minutes closes the gate", !minimed_meal_gate_open(&w));
  w.bg[43] = 69.0f;
  check("69 mg/dL (3.8 mmol/L) closes the gate", !minimed_meal_gate_open(&w));
  w.bg[43] = 70.0f;
  check("70 mg/dL (3.9 mmol/L) does not", minimed_meal_gate_open(&w));
  w.bg[43] = 130.0f;
  w.bg[41] = 65.0f; // 30 minutes ago
  check("a low 30 minutes ago closes the gate", !minimed_meal_gate_open(&w));
  w.bg[41] = 130.0f;
  w.bg[40] = 65.0f; // 35 minutes ago
  check("a low 35 minutes ago does not", minimed_meal_gate_open(&w));
  w.bg[40] = 130.0f;
  w.bg[30] = 65.0f;
  check("a low older than that does not", minimed_meal_gate_open(&w));

  // A steep rise scores above a flat trace.
  MinimedPredictWindow flat = w, rise = w;
  flat.bg[30] = 120.0f;
  rise.bg[30] = 120.0f;
  for (int k = 0; k < 6; k++) {
    rise.bg[42 + k] = 120.0f + 14.0f * (float)k;
  }
  check("a rise scores higher than a flat trace",
        minimed_meal_score(&rise) > minimed_meal_score(&flat));
}

static MinimedStatsSummary face_input(uint16_t n, uint16_t in_x10, uint16_t mean, uint16_t cv_x10) {
  MinimedStatsSummary s;
  memset(&s, 0, sizeof(s));
  s.glucose_n = n;
  s.in_x10 = in_x10;
  s.high_x10 = (uint16_t)(1000 - in_x10);
  s.mean_mgdl = mean;
  s.cv_x10 = cv_x10;
  return s;
}

static void add_readings(MinimedDays *days, uint16_t day, int from, int to, int32_t mgdl) {
  for (int slot = from; slot < to; slot++) {
    minimed_days_add(days, day, (uint16_t)slot, mgdl);
  }
}

static void section_days(void) {
  MinimedStatsSummary s = face_input(288, 500, 200, 400);
  check("face: no target met", minimed_face(&s, 1) == 0);
  s = face_input(288, 700, 200, 400);
  check("face: 70 % in range is one target", minimed_face(&s, 1) == 1);
  s = face_input(288, 699, 154, 360);
  check("face: mean and CV at their limits are two", minimed_face(&s, 1) == 2);
  s = face_input(288, 990, 130, 250);
  check("face: all three targets", minimed_face(&s, 1) == 3);
  s = face_input(288, 100, 60, 200);
  check("face: a mean under 3.9 misses the mean target", minimed_face(&s, 1) == 1);
  s = face_input(288, 1000, 120, 200);
  check("face: all in range is the fifth", minimed_face(&s, 1) == MINIMED_FACE_PERFECT);
  s = face_input(MINIMED_FACE_PERFECT_MIN_N - 1, 1000, 120, 200);
  check("face: not the fifth with too little data", minimed_face(&s, 1) == 3);
  s = face_input(11, 1000, 120, 200);
  check("face: none under the minimum",
        minimed_face(&s, MINIMED_FACE_NOW_MIN_N) == MINIMED_FACE_NONE);

  MinimedDays days;
  memset(&days, 0, sizeof(days));
  add_readings(&days, 20000, 0, 288, 120);
  check("days: a flat day in range is perfect",
        minimed_days_face(&days, 20000) == MINIMED_FACE_PERFECT);
  add_readings(&days, 20000, 0, 288, 250);
  check("days: a slot read again is not counted twice",
        days.d[20000 % MINIMED_DAYS_KEPT].n == 288 && days.d[20000 % MINIMED_DAYS_KEPT].high == 0);
  add_readings(&days, 20001, 0, MINIMED_FACE_DAY_MIN_N - 1, 120);
  check("days: under 70 % of a day has no face",
        minimed_days_face(&days, 20001) == MINIMED_FACE_NONE);
  add_readings(&days, 20001, 200, 288, 250);
  check("days: the gap filled, with highs", minimed_days_face(&days, 20001) < 3);
  add_readings(&days, 20008, 0, 288, 120);
  check("days: the ninth day takes the first one's place",
        minimed_days_face(&days, 20000) == MINIMED_FACE_NONE &&
            minimed_days_face(&days, 20008) == MINIMED_FACE_PERFECT);
  check("days: a day never seen has no face", minimed_days_face(&days, 20005) == MINIMED_FACE_NONE);
  MinimedDayFigures fig;
  minimed_days_figures(&days, 20005, &fig);
  check("days: figures of a day never seen are empty", fig.n == 0 && fig.face == MINIMED_FACE_NONE);
  minimed_days_figures(&days, 20008, &fig);
  check("days: figures of a flat day in range", fig.n == 288 && fig.in_x10 == 1000 &&
                                                    fig.cv_x10 == 0 && fig.mean_mgdl == 120 &&
                                                    fig.face == MINIMED_FACE_PERFECT);
  minimed_days_figures(&days, 20001, &fig);
  check("days: figures of a day with too few readings still count them",
        fig.n > 0 && fig.face == minimed_days_face(&days, 20001));

  check("popup: the first one is due", minimed_face_popup_due(0, 1000000));
  check("popup: not again within 24 h",
        !minimed_face_popup_due(1000000, 1000000 + MINIMED_FACE_POPUP_GAP_SECS - 1));
  check("popup: due after 24 h",
        minimed_face_popup_due(1000000, 1000000 + MINIMED_FACE_POPUP_GAP_SECS));
  check("popup: a last time far ahead is a wrong clock",
        minimed_face_popup_due(1000000 + MINIMED_FACE_POPUP_GAP_SECS, 1000000));
}

static void section_gauge(void) {
  printf("-- gauge --\n");
  check("gauge: tank full is 0 used", minimed_gauge_tank_pct(300000) == 0);
  check("gauge: tank half", minimed_gauge_tank_pct(150000) == 50);
  check("gauge: tank empty is 100", minimed_gauge_tank_pct(0) == 100);
  check("gauge: tank above full is 0", minimed_gauge_tank_pct(310000) == 0);
  check("gauge: tank unknown", minimed_gauge_tank_pct(-1) == MINIMED_GAUGE_UNKNOWN);
  check("gauge: nothing used", minimed_gauge_pct(0, 4320) == 0);
  check("gauge: half used", minimed_gauge_pct(2160, 4320) == 50);
  check("gauge: rounded to the percent", minimed_gauge_pct(43, 4320) == 1 &&
                                             minimed_gauge_pct(42, 4320) == 1 &&
                                             minimed_gauge_pct(21, 4320) == 0);
  check("gauge: all used", minimed_gauge_pct(4320, 4320) == 100);
  check("gauge: over the life stays at 100", minimed_gauge_pct(99999, 4320) == 100);
  check("gauge: a negative time is nothing used", minimed_gauge_pct(-5, 4320) == 0);
  check("gauge: no life is unknown", minimed_gauge_pct(10, 0) == MINIMED_GAUGE_UNKNOWN &&
                                         minimed_gauge_pct(10, -1) == MINIMED_GAUGE_UNKNOWN);
  check("gauge: a week does not overflow", minimed_gauge_pct(10079, 10080) == 100);

  char left[16];
  minimed_gauge_format_left(left, sizeof(left), 6 * 24 * 60 + 4 * 60 + 30);
  check("gauge: days and hours left", strcmp(left, "6d 4h") == 0);
  minimed_gauge_format_left(left, sizeof(left), 3 * 60 + 5);
  check("gauge: hours and minutes under a day", strcmp(left, "3h 05m") == 0);
  minimed_gauge_format_left(left, sizeof(left), 24 * 60);
  check("gauge: exactly a day", strcmp(left, "1d 0h") == 0);
  minimed_gauge_format_left(left, sizeof(left), -7);
  check("gauge: nothing left is 0h 00m", strcmp(left, "0h 00m") == 0);

  uint8_t c[3], p[3];
  minimed_gauge_rgb(0, c);
  check("gauge: starts green", c[0] == 0 && c[1] > 0 && c[2] == 0);
  minimed_gauge_rgb(50, p);
  check("gauge: still plain green at 50", p[0] == c[0] && p[1] == c[1] && p[2] == c[2]);
  minimed_gauge_rgb(80, c);
  check("gauge: yellow at 80", c[0] == 255 && c[1] == 255 && c[2] == 0);
  minimed_gauge_rgb(100, c);
  check("gauge: red at 100", c[0] == 255 && c[1] == 0 && c[2] == 0);
  minimed_gauge_rgb(200, c);
  check("gauge: over 100 is red", c[0] == 255 && c[1] == 0 && c[2] == 0);
  // One step per percent, and never a jump: a channel moves 13 units at most.
  bool smooth = true, moves = true;
  uint8_t prev[3];
  minimed_gauge_rgb(0, prev);
  for (int pct = 1; pct <= 100; pct++) {
    minimed_gauge_rgb((uint8_t)pct, c);
    for (int i = 0; i < 3; i++) {
      const int d = c[i] - prev[i];
      if (d > 13 || d < -13) {
        smooth = false;
      }
    }
    if (pct > 50 && pct < 100 && c[0] == prev[0] && c[1] == prev[1] && c[2] == prev[2]) {
      moves = false;
    }
    memcpy(prev, c, 3);
  }
  check("gauge: no jump between neighbouring percents", smooth);
  check("gauge: every percent from 51 to 99 has its own colour", moves);
}

// --- Section: the sensor debug store and its pages ---

static const char *dbg_find(const MinimedDbgLine *lines, int n, const char *title) {
  for (int i = 0; i < n; i++) {
    if (strcmp(lines[i].t, title) == 0)
      return lines[i].v;
  }
  return NULL;
}

// Some row with this title has `part` in its value (a title can repeat, one per alarm).
static bool dbg_has(const MinimedDbgLine *lines, int n, const char *title, const char *part) {
  for (int i = 0; i < n; i++) {
    if (strcmp(lines[i].t, title) == 0 && strstr(lines[i].v, part) != NULL)
      return true;
  }
  return false;
}

static void section_debug(void) {
  printf("--- sensor debug ---\n");
  static MinimedDbgView view;
  static MinimedDbgLine lines[MINIMED_DBG_MAX_LINES];
  MinimedDebug *d = &view.d;
  minimed_debug_init(d);
  view.now = 100000;

  // Status: the first read starts the clock, a change of the sensor message is a timeline entry.
  MinimedIddStatus st = {
    .valid = true,
    .therapy = 0x55,
    .operational = 0x96,
    .sensor_conn = 0x03,
    .sensor_msg = 0x00,
    .flags = 0x01
  };
  MinimedTas tas = {
    .valid = true,
    .has_auto_mode = true,
    .shield = 0x02,
    .readiness = 0x00,
    .temp_target_min = 0
  };
  minimed_debug_status(d, &st, &tas, false, 99000);
  check("debug: first status adds no timeline entry", d->tl_n == 0 && d->msg_since == 99000);
  st.sensor_msg = 0x02; // Do Not Calibrate, the pump's "Sensor updating"
  minimed_debug_status(d, &st, &tas, true, 99300);
  check("debug: message change is on the timeline", d->tl_n == 2 && d->msg_since == 99300);
  st.sensor_conn = 0x07; // signal lost
  minimed_debug_status(d, &st, &tas, true, 99600);
  check("debug: connectivity change is on the timeline", d->tl_n == 3);
  minimed_debug_status(d, &st, &tas, true, 99900);
  check("debug: an unchanged status adds nothing", d->tl_n == 3);
  snprintf(view.label, sizeof(view.label), "SENSOR UPDATING");
  int n = minimed_debug_page_lines(&view, MinimedDbgPageState, lines, MINIMED_DBG_MAX_LINES);
  check("debug: state page names the message", dbg_has(lines, n, "Sensor msg", "02 updating"));
  check("debug: state page shows how long", dbg_has(lines, n, "  for", "11m"));
  check("debug: state page shows the connection bits", dbg_has(lines, n, "Connection", "OPL-"));
  check("debug: state page leaves the pump's own state out",
        !dbg_has(lines, n, "SmartGuard", "auto") && !dbg_has(lines, n, "Therapy", "run"));
  check("debug: state page shows the label", dbg_has(lines, n, "Label", "SENSOR UPDATING"));
  check("debug: state page shows no glucose", dbg_has(lines, n, "No glucose", "yes"));
  n = minimed_debug_page_lines(&view, MinimedDbgPageTimeline, lines, MINIMED_DBG_MAX_LINES);
  check("debug: timeline lists newest first, with names",
        n == 3 && strstr(lines[0].v, "conn OP-- > OPL-") != NULL &&
            strstr(lines[2].v, "msg none > updating") != NULL);

  // A real CGM record (PythonPumpConnector): 249 mg/dL, offset 3060, trend 1.16, quality 10.
  static const uint8_t rec[] = {0x0e, 0xc3, 0xf9, 0x00, 0xf4, 0x0b, 0x00,
                                0x00, 0x74, 0xe0, 0x0a, 0x00, 0xe0, 0xf1};
  minimed_debug_cgm(d, rec, sizeof(rec), 99950);
  check("debug: first record is new", d->n_new == 1 && d->n_same == 0 && d->last_mgdl == 249);
  minimed_debug_cgm(d, rec, sizeof(rec), 99960);
  check("debug: the same offset again is a re-poll", d->n_new == 1 && d->n_same == 1);
  n = minimed_debug_page_lines(&view, MinimedDbgPageCgm, lines, MINIMED_DBG_MAX_LINES);
  check("debug: record bytes shown",
        strcmp(lines[0].v, "0ec3f900f40b0000") == 0 && strcmp(lines[1].v, "74e00a00e0f1") == 0);
  check("debug: record glucose", dbg_has(lines, n, "Glucose", "249 mg/dL"));
  check("debug: record offset", dbg_has(lines, n, "Time offset", "3060 min"));
  check("debug: record trend and quality",
        dbg_has(lines, n, "Trend", "1.16") && dbg_has(lines, n, "Quality", "10"));
  check("debug: record status octets",
        dbg_has(lines, n, "Status", "00 none") && dbg_has(lines, n, "Cal/temp", "00 none"));
  check("debug: no warning octet when the flags do not carry one",
        dbg_find(lines, n, "Warning") == NULL);

  // A run of records without a value: a 0 marker, then a sentinel, then a real value again.
  uint8_t marker[] = {0x0e, 0xc3, 0x00, 0x00, 0xf9, 0x0b, 0x08, 0x40, 0x74, 0xe0, 0x0a, 0x00, 0, 0};
  minimed_debug_cgm(d, marker, sizeof(marker), 100000);
  marker[4] = 0xfe; // the next minute counter, sentinel NaN as the glucose
  marker[2] = 0xff;
  marker[3] = 0x07;
  minimed_debug_cgm(d, marker, sizeof(marker), 100300);
  check("debug: records without a value are counted", d->marker_run == 2 && d->n_nosg == 2);
  n = minimed_debug_page_lines(&view, MinimedDbgPageCgm, lines, MINIMED_DBG_MAX_LINES);
  check("debug: the run is shown", dbg_has(lines, n, "No-SG run", "2 records"));
  check("debug: the marker record shows its status octet",
        dbg_has(lines, n, "Status", "08 >hyper") || dbg_has(lines, n, "Status", "08"));
  uint8_t value[sizeof(rec)];
  memcpy(value, rec, sizeof(rec));
  value[4] = 0xff;
  value[5] = 0x0b;
  minimed_debug_cgm(d, value, sizeof(value), 100600);
  check("debug: a value ends the run", d->marker_run == 0 && d->marker_last == 2);

  // SG history with the raw signal, the codes by name.
  MinimedHistSg sg =
      {.seq = 12345, .offset_min = 4, .sg = 0x0303, .has_isig = true, .isig = 87, .v_counter = -57};
  minimed_debug_sg(d, &sg, 99000);
  sg.seq = 12346;
  sg.sg = 132;
  sg.isig = 1265;
  minimed_debug_sg(d, &sg, 99300);
  n = minimed_debug_page_lines(&view, MinimedDbgPageSg, lines, MINIMED_DBG_MAX_LINES);
  check("debug: SG page lists two samples, newest first",
        n == 2 && strcmp(lines[0].v, "132 i 1265 v -57") == 0 &&
            strstr(lines[1].v, "0303 updating") != NULL && strstr(lines[1].v, "i 87") != NULL);
  for (int i = 0; i < MINIMED_DBG_SG_N + 3; i++) {
    sg.seq = (uint32_t)(20000 + i);
    minimed_debug_sg(d, &sg, 99400 + 300 * (uint32_t)i);
  }
  n = minimed_debug_page_lines(&view, MinimedDbgPageSg, lines, MINIMED_DBG_MAX_LINES);
  check("debug: the SG page lists the newest eight", n == MINIMED_DBG_SG_ROWS);
  check("debug: the samples keep the newest 48, oldest first",
        d->sg_n == MINIMED_DBG_SG_N && d->sg[0].seq == 20003 &&
            d->sg[MINIMED_DBG_SG_N - 1].seq == 20000 + MINIMED_DBG_SG_N + 2);
  const uint32_t t_late = 99400 + 300 * 10 + 20;
  minimed_debug_sg(d, &sg, t_late); // within 150 s of a kept sample: the same one
  check("debug: a sample at the same time is not added twice", d->sg_n == MINIMED_DBG_SG_N);
  minimed_debug_sg(d, &sg, 1000); // older than all kept
  check("debug: a sample older than everything kept is dropped", d->sg[0].when > 1000);

  // Pushes, with the bit names.
  minimed_debug_push(d, (1ULL << 17) | (1ULL << 18) | (1ULL << 21) | (1ULL << 15), 99800);
  minimed_debug_push(d, (1ULL << 9), 99900);
  minimed_debug_push(d, (1ULL << 22), 99950);
  n = minimed_debug_page_lines(&view, MinimedDbgPagePush, lines, MINIMED_DBG_MAX_LINES);
  check("debug: pushes keep the sensor bits only, newest first",
        n == 2 && strcmp(lines[0].v, "sconn") == 0 && strcmp(lines[1].v, "cgm smsg") == 0);

  // Alarms: the name, the wait duration and the raw aux data.
  MinimedAnnunciation a = {
    .seq = 9,
    .type = 0x321,
    .id = 7,
    .status = 0x33,
    .silenced = false,
    .aux_len = 2,
    .aux = {5, 0}
  };
  minimed_debug_alarm(d, &a, 99700);
  a.type = 0x310;
  a.aux_len = 0;
  minimed_debug_alarm(d, &a, 99800);
  a.type = 0x322; // a low SG alert is not about the sensor
  minimed_debug_alarm(d, &a, 99850);
  a.type = 0x069; // a pump alert
  minimed_debug_alarm(d, &a, 99860);
  n = minimed_debug_page_lines(&view, MinimedDbgPageAlarm, lines, MINIMED_DBG_MAX_LINES);
  check("debug: only sensor alarms are kept", d->alarm_n == 2);
  check("debug: an unnamed alarm shows its type", strstr(lines[0].v, "310 0x310") != NULL);
  check("debug: the updating alarm shows its wait", dbg_has(lines, n, "  wait", "up to 1 h"));
  check("debug: the alarm aux bytes show", dbg_has(lines, n, "  status", "aux 0500"));

  // Extra reads: not read, an error, and the algorithm data decoded.
  n = minimed_debug_page_lines(&view, MinimedDbgPageExtra, lines, MINIMED_DBG_MAX_LINES);
  check("debug: an unread characteristic says so", dbg_has(lines, n, "0x0205 algo", "not read"));
  minimed_debug_raw(d, MinimedDbgRawCgmStatus, NULL, 0, false, 0x0106, 99900);
  static const uint8_t algo[] = {0x03, 0x08, 0x00, 0x40, 0x00};
  minimed_debug_raw(d, MinimedDbgRawAlgorithm, algo, sizeof(algo), true, 0, 99900);
  n = minimed_debug_page_lines(&view, MinimedDbgPageExtra, lines, MINIMED_DBG_MAX_LINES);
  check("debug: a failed read shows the code", dbg_has(lines, n, "CGM status", "0x0106"));
  check("debug: the algorithm bytes show", dbg_has(lines, n, "0x0205 algo", "d 5: 0308004000"));
  check("debug: the sensor error word is decoded", dbg_has(lines, n, "  sensor err", "noisy"));
  check("debug: the change-sensor word is decoded", dbg_has(lines, n, "  change err", "eol"));
  check("debug: a long read is cut to what is kept",
        (minimed_debug_raw(d, MinimedDbgRawMeasExt, rec, 40, false, 0, 99900),
         d->raw[MinimedDbgRawMeasExt].len == MINIMED_DBG_RAW_MAX));

  // The session page.
  view.now = 1000000;
  view.sensor_start = view.now - 2 * 86400 - 3 * 3600;
  view.sensor_end = view.now + 4 * 86400 + 2 * 3600;
  view.gst_batt_pct = 76;
  view.pump_batt_pct = MINIMED_DBG_UNKNOWN;
  n = minimed_debug_page_lines(&view, MinimedDbgPageSession, lines, MINIMED_DBG_MAX_LINES);
  check("debug: session start and end",
        dbg_has(lines, n, "Started", "2d03h ago") && dbg_has(lines, n, "Ends", "in 4d02h"));
  check("debug: transmitter battery, none of the pump's",
        dbg_has(lines, n, "Transmitter", "76 %") && !dbg_has(lines, n, "Pump battery", "-"));

  // The health page: noise, falling current, the V counter against the sensor's age.
  static MinimedDbgView hv;
  minimed_debug_init(&hv.d);
  hv.now = 1000000;
  hv.sensor_start = hv.now - 6 * 86400; // six days in, of seven
  hv.sensor_end = hv.now + 86400;
  for (int i = 0; i < 24; i++) { // a steady current: 1 % steps
    MinimedHistSg h = {
      .seq = (uint32_t)i,
      .sg = 120,
      .has_isig = true,
      .isig = (uint16_t)(2400 + (i & 1) * 24),
      .v_counter = -62
    };
    minimed_debug_sg(&hv.d, &h, hv.now - (uint32_t)(24 - i) * 300);
  }
  n = minimed_debug_page_lines(&hv, MinimedDbgPageHealth, lines, MINIMED_DBG_MAX_LINES);
  check("health: a steady current is good", dbg_has(lines, n, "Verdict", "good"));
  check("health: noise is low", dbg_has(lines, n, "Noise", "low"));
  check("health: life used", dbg_has(lines, n, "Life used", "85 % (6d00h of 7d)"));
  check("health: the V counter is within what its age has",
        dbg_has(lines, n, "V counter", "-62, typical -64"));
  minimed_debug_init(&hv.d);
  for (int i = 0; i < 24; i++) { // big steps, a falling current, a high V counter
    MinimedHistSg h = {
      .seq = (uint32_t)i,
      .sg = 120,
      .has_isig = true,
      .isig = (uint16_t)(2400 - i * 40 + (i & 1) * 200),
      .v_counter = -95
    };
    minimed_debug_sg(&hv.d, &h, hv.now - (uint32_t)(24 - i) * 300);
  }
  n = minimed_debug_page_lines(&hv, MinimedDbgPageHealth, lines, MINIMED_DBG_MAX_LINES);
  check("health: a noisy sensor says so", dbg_has(lines, n, "Noise", "high"));
  check("health: the verdict names every finding", dbg_has(lines, n, "Verdict", "noisy, V high"));
  // A real failure (a sensor's current collapsing while the pump held the glucose back)
  static const uint16_t fail_isig[] = {3661, 3654, 3661, 3577, 3507, 3504, 3477, 3380,
                                       3904, 4055, 2906, 2238, 1821, 1527, 1252, 1097};
  minimed_debug_init(&hv.d);
  for (int i = 0; i < 16; i++) {
    MinimedHistSg h = {
      .seq = (uint32_t)i,
      .sg = (uint16_t)(i < 10 ? 212 : 0x0303),
      .has_isig = true,
      .isig = fail_isig[i],
      .v_counter = (int16_t)(-52 - i)
    };
    minimed_debug_sg(&hv.d, &h, hv.now - (uint32_t)(16 - i) * 300);
  }
  n = minimed_debug_page_lines(&hv, MinimedDbgPageHealth, lines, MINIMED_DBG_MAX_LINES);
  check("health: a collapsing current under held-back glucose is named",
        dbg_has(lines, n, "Verdict", "collapsing"));
  minimed_debug_init(&hv.d);
  n = minimed_debug_page_lines(&hv, MinimedDbgPageHealth, lines, MINIMED_DBG_MAX_LINES);
  check("health: no samples is said", dbg_has(lines, n, "Current", "no samples yet"));
  MinimedDbgLine row;
  check("health: sample rows are readable and end",
        !minimed_debug_sample_row(&view, 99, &row) && minimed_debug_sample_row(&view, 0, &row));

  // Every page fits in the line budget with every ring full.
  for (int i = 0; i < 40; i++) {
    minimed_debug_push(d, 1ULL << 18, 99000 + (uint32_t)i);
    a.type = (uint16_t)((i & 1) ? 0x321 : 0x31e);
    a.aux_len = 8;
    minimed_debug_alarm(d, &a, 99000 + (uint32_t)i);
    st.sensor_msg = (uint8_t)(i & 7);
    minimed_debug_status(d, &st, &tas, (i & 1) != 0, 99000 + (uint32_t)i);
  }
  bool fits = true;
  for (int p = 0; p < MinimedDbgPageCount; p++) {
    n = minimed_debug_page_lines(&view, (MinimedDbgPage)p, lines, MINIMED_DBG_MAX_LINES);
    if (n <= 0 || n >= MINIMED_DBG_MAX_LINES)
      fits = false;
  }
  check("debug: every page fits the line budget when full", fits);
  check("debug: a page asked for with no room gives none",
        minimed_debug_page_lines(&view, MinimedDbgPageState, lines, 0) == 0);
}

int main(void) {
  printf("=== SAKE C port host verification ===\n\n");
  section_primitives();
  section_captured_trace();
  section_seqcrypt();
  section_iob();
  section_graph();
  section_backfill();
  section_idd_flags();
  section_glucose_format();
  section_status();
  section_set_reminder();
  section_sensor_reminder();
  section_expiry_alert();
  section_export();
  section_tank_minutes();
  section_stats();
  section_annunciation();
  section_announce();
  section_predict();
  section_predict_score();
  section_basal_iob();
  section_hypo();
  section_inventory();
  section_meal();
  section_days();
  section_gauge();
  section_debug();
  printf("SUMMARY: %d passed, %d failed -> %s\n", g_pass, g_fail,
         g_fail == 0 ? "ALL CHECKS PASSED" : "FAILURES PRESENT");
  return g_fail == 0 ? 0 : 1;
}
