// XN297 / XN297L (Panchip PAN1xx) sniffer for the nRF52840 Dongle (PCA10059).
//
// The nRF52840 radio is set to Nordic 1M/2M GFSK, syncs on the XN297 sync word
// 71 0F 55, captures the next 32 bytes without hardware CRC, and the XN297
// descrambling + CRC check is done in software (xn297.c).
// Output and commands go over a USB CDC serial port. Type "help".
//
// SPDX-License-Identifier: GPL-3.0-or-later  (decoder ported from DIY-Multiprotocol-TX-Module)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

#include "bsp/board_api.h"
#include "tusb.h"
#include "nrf.h"
#include "xn297.h"

#define MAX_CH      100   // FREQUENCY register: 2400 + ch MHz, 0..100
#define SCAN_MAX_CH 84
#define MAX_ADDRS   16

typedef enum { RATE_1M = 0, RATE_2M = 1 } rate_t;
static const char *rate_name[] = { "1M", "2M" };

// ---- settings
static bool    scanning = false;  // default: stay on ch 8 (best channel for the PAN125 pad); "scan" to hop
static rate_t  rate = RATE_1M;
static bool    scan_both_rates = true;
static uint8_t addr_len = 5;
static bool    show_raw = false;   // also print packets that fail the CRC
static bool    quiet = false;      // only collect stats
static uint32_t dwell_ms = 40;
static bool    dedup = true;       // print a decoded packet only when its payload changes
static bool    rssi_mode = false;
static int     min_rssi = -127;    // ignore frames weaker than this (noise filter)

// ---- state
static uint8_t  cur_ch = 8;
#define RAW_MAX 255
static uint8_t  rx_buf[RAW_MAX];
static uint8_t  raw_len = XN297_RAW_LEN;   // bytes captured after the sync word
static uint32_t ch_hits[2][MAX_CH + 1];
static uint32_t total_sync, total_ok;

typedef struct {
  uint8_t  len;
  uint8_t  addr[5];
  bool     enhanced, scrambled;
  uint8_t  rate;
  uint32_t count;
  uint32_t ch_mask[4];
  uint8_t  last_payload_len;
} addr_entry_t;
static addr_entry_t addrs[MAX_ADDRS];
static uint8_t n_addrs;

// ---------------------------------------------------------------- output
static void out_write(const char *s, int n) {
  if (!tud_cdc_connected()) return;
  while (n > 0) {
    uint32_t avail = tud_cdc_write_available();
    if (avail == 0) {             // let USB drain; drop if host is not reading
      tud_task();
      if (tud_cdc_write_available() == 0) { tud_cdc_write_flush(); return; }
      continue;
    }
    uint32_t k = (uint32_t) n < avail ? (uint32_t) n : avail;
    tud_cdc_write(s, k);
    s += k; n -= (int) k;
  }
}

__attribute__((format(printf, 1, 2)))
static void outf(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n > (int) sizeof(buf) - 1) n = sizeof(buf) - 1;
  if (n > 0) out_write(buf, n);
}

// ---------------------------------------------------------------- timer (1 MHz free running)
static void timer_init(void) {
  NRF_TIMER1->TASKS_STOP = 1;
  NRF_TIMER1->MODE = TIMER_MODE_MODE_Timer;
  NRF_TIMER1->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
  NRF_TIMER1->PRESCALER = 4;  // 16 MHz / 16
  NRF_TIMER1->TASKS_CLEAR = 1;
  NRF_TIMER1->TASKS_START = 1;
}
static uint32_t micros(void) {
  NRF_TIMER1->TASKS_CAPTURE[0] = 1;
  return NRF_TIMER1->CC[0];
}

// ---------------------------------------------------------------- radio
static uint8_t rbit8(uint8_t b) {
  return (uint8_t) (__RBIT(b) >> 24);
}

static void radio_disable(void) {
  NRF_RADIO->SHORTS = 0;
  NRF_RADIO->EVENTS_DISABLED = 0;
  NRF_RADIO->TASKS_DISABLE = 1;
  while (!NRF_RADIO->EVENTS_DISABLED) {}
  NRF_RADIO->EVENTS_DISABLED = 0;
}

static void radio_start_rx(void) {
  NRF_RADIO->MODE = (rate == RATE_2M) ? RADIO_MODE_MODE_Nrf_2Mbit : RADIO_MODE_MODE_Nrf_1Mbit;
  NRF_RADIO->FREQUENCY = cur_ch;
  NRF_RADIO->EVENTS_END = 0;
  NRF_RADIO->EVENTS_READY = 0;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_START_Msk |
                      RADIO_SHORTS_ADDRESS_RSSISTART_Msk | RADIO_SHORTS_DISABLED_RSSISTOP_Msk;
  NRF_RADIO->TASKS_RXEN = 1;
}

static void radio_retune(void) {
  radio_disable();
  radio_start_rx();
}

// XN297 on-air sync word 71 0F 55, sent MSB first like an nRF24L01 address.
// nRF52: PREFIX goes on air first, then BASE0[31:16] (BALEN=2) starting from bit 16,
// all LSB first. Variant 0 is the expected mapping; 1-3 are fallbacks selectable
// with the "sync" command in case the on-air bit/byte order differs.
static uint8_t sync_variant = 0;
static uint8_t sync_bytes[3] = { 0x71, 0x0F, 0x55 };
static bool    custom_sync = false;
static const char *sync_desc[] = {
  "0: 71 0F 55 MSB-first (nRF24 style, default)",
  "1: 71 55 0F MSB-first",
  "2: 71 0F 55 LSB-first (payload LSB-first)",
  "3: 71 55 0F LSB-first (payload LSB-first)",
};

static void radio_set_sync(void) {
  bool msb = sync_variant < 2;
  uint8_t a = sync_bytes[0], b = sync_bytes[1], c = sync_bytes[2];
  if (sync_variant & 1) { uint8_t t = b; b = c; c = t; }
  if (msb) { a = rbit8(a); b = rbit8(b); c = rbit8(c); }
  NRF_RADIO->PREFIX0 = a;
  // first base byte on air sits in BASE0[23:16], second in BASE0[31:24]
  NRF_RADIO->BASE0 = ((uint32_t) c << 24) | ((uint32_t) b << 16);
  NRF_RADIO->PCNF1 = ((uint32_t) raw_len << RADIO_PCNF1_MAXLEN_Pos) |
                     ((uint32_t) raw_len << RADIO_PCNF1_STATLEN_Pos) |
                     (2 << RADIO_PCNF1_BALEN_Pos) |
                     ((msb ? RADIO_PCNF1_ENDIAN_Big : RADIO_PCNF1_ENDIAN_Little) << RADIO_PCNF1_ENDIAN_Pos) |
                     (RADIO_PCNF1_WHITEEN_Disabled << RADIO_PCNF1_WHITEEN_Pos);
}

static void radio_init(void) {
  // radio needs the crystal oscillator
  NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
  NRF_CLOCK->TASKS_HFCLKSTART = 1;
  while (!NRF_CLOCK->EVENTS_HFCLKSTARTED) {}

  NRF_RADIO->POWER = 1;
  radio_disable();

  radio_set_sync();
  NRF_RADIO->TXADDRESS = 0;
  NRF_RADIO->RXADDRESSES = 1;

  NRF_RADIO->PCNF0 = (0 << RADIO_PCNF0_LFLEN_Pos) | (0 << RADIO_PCNF0_S0LEN_Pos) |
                     (0 << RADIO_PCNF0_S1LEN_Pos) |
                     (RADIO_PCNF0_PLEN_8bit << RADIO_PCNF0_PLEN_Pos);
  NRF_RADIO->CRCCNF = 0;   // no hardware CRC: we want every frame
  NRF_RADIO->MODECNF0 = (RADIO_MODECNF0_RU_Fast << RADIO_MODECNF0_RU_Pos);
  NRF_RADIO->PACKETPTR = (uint32_t) rx_buf;

  radio_start_rx();
}

// ---------------------------------------------------------------- stats
static void record(const xn297_packet_t *p) {
  ch_hits[rate][cur_ch]++;
  total_ok++;
  for (int i = 0; i < n_addrs; i++) {
    addr_entry_t *e = &addrs[i];
    if (e->len == p->addr_len && !memcmp(e->addr, p->addr, p->addr_len) &&
        e->enhanced == p->enhanced && e->scrambled == p->scrambled && e->rate == rate) {
      e->count++;
      e->ch_mask[cur_ch / 32] |= 1u << (cur_ch % 32);
      e->last_payload_len = p->payload_len;
      return;
    }
  }
  if (n_addrs < MAX_ADDRS) {
    addr_entry_t *e = &addrs[n_addrs++];
    memset(e, 0, sizeof(*e));
    e->len = p->addr_len;
    memcpy(e->addr, p->addr, p->addr_len);
    e->enhanced = p->enhanced;
    e->scrambled = p->scrambled;
    e->rate = rate;
    e->count = 1;
    e->ch_mask[cur_ch / 32] |= 1u << (cur_ch % 32);
    e->last_payload_len = p->payload_len;
  }
}

static void print_stats(void) {
  outf("\r\n== stats: %lu sync, %lu valid XN297 ==\r\n", (unsigned long) total_sync, (unsigned long) total_ok);
  for (int r = 0; r < 2; r++) {
    bool any = false;
    for (int c = 0; c <= MAX_CH; c++) if (ch_hits[r][c]) any = true;
    if (!any) continue;
    outf("%s channels:", rate_name[r]);
    for (int c = 0; c <= MAX_CH; c++)
      if (ch_hits[r][c]) outf(" %d(%lu)", c, (unsigned long) ch_hits[r][c]);
    outf("\r\n");
  }
  // most frequent first
  for (int i = 0; i < n_addrs; i++) {
    int best = i;
    for (int j = i + 1; j < n_addrs; j++) if (addrs[j].count > addrs[best].count) best = j;
    if (best != i) { addr_entry_t t = addrs[i]; addrs[i] = addrs[best]; addrs[best] = t; }
    addr_entry_t *e = &addrs[i];
    outf("addr");
    for (int k = 0; k < e->len; k++) outf(" %02X", e->addr[k]);
    outf("  %s %s S=%c count=%lu plen=%u ch:", rate_name[e->rate], e->enhanced ? "ENH" : "NRM",
         e->scrambled ? 'Y' : 'N', (unsigned long) e->count, e->last_payload_len);
    for (int c = 0; c <= MAX_CH; c++)
      if (e->ch_mask[c / 32] & (1u << (c % 32))) outf(" %d", c);
    outf("\r\n");
  }
  outf("(addresses seen only once or twice are usually noise)\r\n");
}

static void clear_stats(void) {
  memset(ch_hits, 0, sizeof(ch_hits));
  memset(addrs, 0, sizeof(addrs));
  n_addrs = 0;
  total_sync = total_ok = 0;
}

// ---------------------------------------------------------------- 1M via 2M oversampling
// Real XN297 transmitters (seen on PAN125) send a long unmodulated carrier and no
// 0101 preamble before 71 0F 55, so the nRF52 1M receiver never locks. At 2M the
// carrier demodulates as 0101..., which triggers a 55 55 55 sync; the 1M packet that
// follows is then decimated (every 2nd bit, both phases) and searched for 71 0F 55.
static bool os_mode = true;
#define OS_RAW_LEN 160

static void apply_mode(void) {
  if (os_mode) {
    rate = RATE_2M; scan_both_rates = false;
    sync_bytes[0] = sync_bytes[1] = sync_bytes[2] = 0x55;
    raw_len = OS_RAW_LEN; custom_sync = false; sync_variant = 0;
  } else {
    sync_bytes[0] = 0x71; sync_bytes[1] = 0x0F; sync_bytes[2] = 0x55;
    raw_len = XN297_RAW_LEN; custom_sync = false;
  }
}

static inline int getbit(const uint8_t *b, int i) { return (b[i >> 3] >> (7 - (i & 7))) & 1; }

static bool os_decode(const uint8_t *raw, int len, xn297_packet_t *p) {
  static uint8_t dec[OS_RAW_LEN / 2 + 1];
  int nbits = len * 8 / 2;
  for (int ph = 0; ph < 2; ph++) {
    memset(dec, 0, sizeof(dec));
    for (int i = 0; i < nbits; i++)
      if (getbit(raw, 2 * i + ph)) dec[i >> 3] |= (uint8_t) (0x80 >> (i & 7));
    uint32_t w = 0;
    for (int i = 0; i < nbits; i++) {
      w = ((w << 1) | (uint32_t) getbit(dec, i)) & 0xFFFFFF;
      if (i < 23 || w != 0x710F55) continue;
      int start = i + 1;                       // first bit after the sync word
      if (start + XN297_RAW_LEN * 8 > nbits + 64) break;
      uint8_t pkt[XN297_RAW_LEN];
      for (int k = 0; k < XN297_RAW_LEN; k++) {
        uint8_t v = 0;
        for (int j = 0; j < 8; j++) {
          int bi = start + k * 8 + j;
          v = (uint8_t) ((v << 1) | (bi < nbits ? getbit(dec, bi) : 0));
        }
        pkt[k] = v;
      }
      if (xn297_decode(pkt, addr_len, p)) return true;
    }
  }
  return false;
}

static void remote_seen(const xn297_packet_t *p);

// ---------------------------------------------------------------- PAN125 pad view
// Payload layout seen on the user's pad (10 bytes):
//   [0..6] fixed id, [7] key code, [8] sequence number, [9] sum of bytes 0..8.
// Print one line per key change; seq/checksum changes are ignored.
static bool     pad_view = true;
static bool     pad_active;
static uint8_t  pad_key, pad_id[7];
static uint32_t pad_last_ms;
#define PAD_RELEASE_MS 500

// Key byte: low 6 bits = key, top 2 bits = press state
//   00 = short press, 40 = long press detected, C0 = long press held
static const char *pad_key_name(uint8_t code) {
  switch (code & 0x3F) {
    case 0x00: return "ON";
    case 0x01: return "OFF";
    case 0x05: return "NIGHT";
    case 0x06: return "UP";
    case 0x07: return "LEFT";
    case 0x08: return "DOWN";
    case 0x09: return "RIGHT";
    case 0x0D: return "CENTER";
    default:   return "?";
  }
}

static const char *pad_press_name(uint8_t code) {
  switch (code & 0xC0) {
    case 0x00: return "short";
    case 0x40: return "long";
    case 0xC0: return "hold";
    default:   return "0x80?";
  }
}

static bool pad_packet(const xn297_packet_t *p, int8_t rssi) {
  if (p->payload_len != 10) return false;
  uint8_t sum = 0;
  for (int i = 0; i < 9; i++) sum = (uint8_t) (sum + p->payload[i]);
  if (sum != p->payload[9]) return false;
  pad_last_ms = tusb_time_millis_api();
  remote_seen(p);
  bool changed = !pad_active || pad_key != p->payload[7] || memcmp(pad_id, p->payload, 7);
  pad_active = true;
  pad_key = p->payload[7];
  memcpy(pad_id, p->payload, 7);
  if (changed && !quiet) {
    outf("KEY %02X  %-6s %-5s (id", pad_key, pad_key_name(pad_key), pad_press_name(pad_key));
    for (int i = 0; i < 7; i++) outf(" %02X", pad_id[i]);
    outf(", seq %02X, ch %u, rssi %d)\r\n", p->payload[8], cur_ch, rssi);
  }
  return true;
}

static void pad_task(void) {
  if (pad_active && tusb_time_millis_api() - pad_last_ms > PAD_RELEASE_MS) {
    pad_active = false;
    if (pad_view && !quiet) outf("KEY --   (released / no packets for %d ms)\r\n", PAD_RELEASE_MS);
  }
}

// ---------------------------------------------------------------- remote profile, learn, send, export
// A profile is everything that can differ between two remotes of this kind:
// XN297 address, the 7 fixed id bytes at the start of the payload, and the
// channels the remote hops on. "learn" fills it, "export" prints it as one line,
// "profile ..." loads such a line, "send" transmits with it.
typedef struct {
  bool     valid;
  uint8_t  addr[5];
  uint8_t  id[7];
  bool     scrambled;
  uint32_t ch_mask[4];
} profile_t;
// Default: the remote this tool was developed with (2026-12-19). Channels are left
// empty, so "send" sprays ch 0-80 until "learn" records the real hop set.
static profile_t prof = {
  .valid = true,
  .addr = { 0xCC, 0xCC, 0xCC, 0xCC, 0xCC },
  .id = { 0x42, 0x4B, 0x72, 0x00, 0x07, 0x4E, 0x00 },
  .scrambled = true,
};
static uint32_t  learn_hits[MAX_CH + 1];
static uint8_t   last_seq;
static bool      learning;
static uint32_t  learn_start, learn_hop;
static uint8_t   learn_sweeps;
#define LEARN_DWELL_MS 100
#define LEARN_SWEEPS   2

static bool ch_in(const uint32_t *m, int c) { return (m[c / 32] >> (c % 32)) & 1u; }
static void ch_set(uint32_t *m, int c) { m[c / 32] |= 1u << (c % 32); }
static int  ch_count(const uint32_t *m) { int n = 0; for (int c = 0; c <= MAX_CH; c++) n += ch_in(m, c); return n; }

static void print_ch_list(const uint32_t *m) {
  bool first = true;
  for (int c = 0; c <= MAX_CH; c++) {
    if (!ch_in(m, c)) continue;
    int e = c;
    while (e + 1 <= MAX_CH && ch_in(m, e + 1)) e++;
    if (e > c) outf("%s%d-%d", first ? "" : ",", c, e); else outf("%s%d", first ? "" : ",", c);
    first = false; c = e;
  }
  if (first) outf("none");
}

static void remote_seen(const xn297_packet_t *p) {
  last_seq = p->payload[8];
  if (!learning) return;
  learn_hits[cur_ch]++;
  if (!ch_in(prof.ch_mask, cur_ch)) {
    ch_set(prof.ch_mask, cur_ch);
    outf("  + ch %u\r\n", cur_ch);
  }
  if (!prof.valid) {
    prof.valid = true;
    memcpy(prof.addr, p->addr, 5);
    memcpy(prof.id, p->payload, 7);
    prof.scrambled = p->scrambled;
    outf("  remote found: addr %02X%02X%02X%02X%02X id %02X%02X%02X%02X%02X%02X%02X\r\n",
         p->addr[0], p->addr[1], p->addr[2], p->addr[3], p->addr[4],
         prof.id[0], prof.id[1], prof.id[2], prof.id[3], prof.id[4], prof.id[5], prof.id[6]);
  }
}

static void print_profile(void) {
  if (!prof.valid) { outf("no profile yet: run \"learn\" or paste a \"profile ...\" line\r\n"); return; }
  outf("profile %02X%02X%02X%02X%02X %02X%02X%02X%02X%02X%02X%02X %s ",
       prof.addr[0], prof.addr[1], prof.addr[2], prof.addr[3], prof.addr[4],
       prof.id[0], prof.id[1], prof.id[2], prof.id[3], prof.id[4], prof.id[5], prof.id[6],
       prof.scrambled ? "S" : "N");
  print_ch_list(prof.ch_mask);
  outf("\r\n");
}

static void learn_start_cmd(void) {
  memset(&prof, 0, sizeof(prof));
  memset(learn_hits, 0, sizeof(learn_hits));
  os_mode = true; apply_mode();
  pad_view = true; scanning = false;
  learning = true; learn_sweeps = 0; cur_ch = 0;
  learn_start = learn_hop = tusb_time_millis_api();
  radio_retune();
  outf("\r\n== learn ==\r\n"
       "Hold any button on the remote (keep holding, a long press keeps it sending).\r\n"
       "Scanning ch 0-%d, %d ms per channel, %d sweeps (~%d s)...\r\n",
       MAX_CH, LEARN_DWELL_MS, LEARN_SWEEPS, (MAX_CH + 1) * LEARN_DWELL_MS * LEARN_SWEEPS / 1000);
}

static void learn_finish(void) {
  learning = false;
  int best = 8;
  for (int c = 0; c <= MAX_CH; c++) if (learn_hits[c] > learn_hits[best]) best = c;
  cur_ch = (uint8_t) best;
  radio_retune();
  outf("\r\n== learn done ==\r\n");
  if (!prof.valid) {
    outf("No remote packets seen. Check: remote close to the board (<1 m), button held\r\n"
         "the whole time, battery OK. Then run \"learn\" again.\r\n");
    return;
  }
  outf("channels seen (%d): ", ch_count(prof.ch_mask));
  print_ch_list(prof.ch_mask);
  outf("\r\nlistening on ch %d (most packets). Step 2: press buttons, each change prints a KEY line.\r\n", best);
  outf("Step 3: try \"send ON\" / \"send UP long 2000\".  Step 4: \"export\" prints this profile:\r\n");
  print_profile();
}

static void learn_task(void) {
  if (!learning) return;
  uint32_t now = tusb_time_millis_api();
  if (now - learn_hop < LEARN_DWELL_MS) return;
  learn_hop = now;
  if (++cur_ch > MAX_CH) {
    cur_ch = 0;
    if (++learn_sweeps >= LEARN_SWEEPS) { learn_finish(); return; }
    outf("  sweep %u/%u done\r\n", learn_sweeps, LEARN_SWEEPS);
  }
  radio_retune();
}

// parse "0-50,75-77,90" into a channel mask
static bool parse_ch_list(const char *s, uint32_t *m) {
  memset(m, 0, 16);
  while (*s) {
    char *end;
    long a = strtol(s, &end, 10);
    if (end == s || a < 0 || a > MAX_CH) return false;
    long b = a;
    s = end;
    if (*s == '-') { b = strtol(s + 1, &end, 10); if (end == s + 1 || b < a || b > MAX_CH) return false; s = end; }
    for (long c = a; c <= b; c++) ch_set(m, (int) c);
    if (*s == ',') s++; else if (*s) return false;
  }
  return true;
}

static bool parse_hex(const char *s, uint8_t *out, int n) {
  if ((int) strlen(s) != 2 * n) return false;
  for (int i = 0; i < n; i++) {
    char b[3] = { s[2 * i], s[2 * i + 1], 0 };
    char *e; long v = strtol(b, &e, 16);
    if (*e) return false;
    out[i] = (uint8_t) v;
  }
  return true;
}

static int key_from_name(const char *s) {
  static const struct { const char *n; uint8_t c; } t[] = {
    { "ON", 0x00 }, { "OFF", 0x01 }, { "NIGHT", 0x05 }, { "UP", 0x06 },
    { "LEFT", 0x07 }, { "DOWN", 0x08 }, { "RIGHT", 0x09 }, { "CENTER", 0x0D },
  };
  for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
    const char *a = s, *b = t[i].n;
    while (*a && toupper((unsigned char) *a) == *b) { a++; b++; }
    if (!*a && !*b) return t[i].c;
  }
  char *e; long v = strtol(s, &e, 16);           // raw hex code, e.g. "0D"
  if (*s && !*e && v >= 0 && v <= 0x3F) return (int) v;
  return -1;
}

// ---- transmit
// On air: nRF preamble + 3-byte address 55 55 55 (alternating bits, acts as a long
// preamble for the XN297 receiver), then in the payload: 55 55, the XN297 sync
// word 71 0F 55, and the encoded XN297 packet. Payload bit order is MSB first,
// the same as the receive path that was verified against the real remote.
static uint8_t tx_buf[64];
static uint8_t tx_len;

static void tx_build(uint8_t code, uint8_t seq) {
  uint8_t pl[10];
  memcpy(pl, prof.id, 7);
  pl[7] = code; pl[8] = seq;
  uint8_t sum = 0;
  for (int i = 0; i < 9; i++) sum = (uint8_t) (sum + pl[i]);
  pl[9] = sum;
  int n = 0;
  tx_buf[n++] = 0x55; tx_buf[n++] = 0x55;
  tx_buf[n++] = 0x71; tx_buf[n++] = 0x0F; tx_buf[n++] = 0x55;
  n += xn297_encode(prof.addr, 5, pl, 10, prof.scrambled, tx_buf + n);
  tx_len = (uint8_t) n;
}

static void tx_setup(void) {
  radio_disable();
  NRF_RADIO->MODE = RADIO_MODE_MODE_Nrf_1Mbit;
  NRF_RADIO->TXPOWER = RADIO_TXPOWER_TXPOWER_Pos8dBm;
  NRF_RADIO->PREFIX0 = 0x55;
  NRF_RADIO->BASE0 = 0x55550000;
  NRF_RADIO->PCNF1 = ((uint32_t) tx_len << RADIO_PCNF1_MAXLEN_Pos) |
                     ((uint32_t) tx_len << RADIO_PCNF1_STATLEN_Pos) |
                     (2 << RADIO_PCNF1_BALEN_Pos) |
                     (RADIO_PCNF1_ENDIAN_Big << RADIO_PCNF1_ENDIAN_Pos);
  NRF_RADIO->PACKETPTR = (uint32_t) tx_buf;
}

static void tx_once(uint8_t ch) {
  NRF_RADIO->FREQUENCY = ch;
  NRF_RADIO->EVENTS_DISABLED = 0;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
  NRF_RADIO->TASKS_TXEN = 1;
  while (!NRF_RADIO->EVENTS_DISABLED) {}
  NRF_RADIO->EVENTS_DISABLED = 0;
}

static void tx_restore(void) {
  NRF_RADIO->SHORTS = 0;
  NRF_RADIO->PACKETPTR = (uint32_t) rx_buf;
  radio_set_sync();            // PREFIX/BASE/PCNF1 for receiving
  radio_start_rx();
}

// send one sequence number for `ms` milliseconds, cycling through the channels
static uint32_t tx_frames;
static void tx_seq_for(uint8_t code, uint8_t seq, uint32_t ms, const uint32_t *mask) {
  tx_build(code, seq);
  tx_setup();
  uint32_t t0 = tusb_time_millis_api();
  do {
    for (int c = 0; c <= MAX_CH; c++) {
      if (!ch_in(mask, c)) continue;
      tx_once((uint8_t) c);
      tx_frames++;
    }
    tud_task();
  } while (tusb_time_millis_api() - t0 < ms);
}

#define TX_SEQ_MS 90        // the remote advances its sequence number about every 90 ms
#define TX_LONG_PRE 10      // "long detected" (0x40) frames before switching to "hold" (0xC0)

static void send_cmd(char *key, char *mode, char *dur) {
  if (!prof.valid) { outf("no profile: run \"learn\" first (or paste a profile line)\r\n"); return; }
  int k = key ? key_from_name(key) : -1;
  if (k < 0) { outf("usage: send <ON|OFF|NIGHT|UP|DOWN|LEFT|RIGHT|CENTER|hex> [short|long [ms]]\r\n"); return; }
  bool lng = mode && (mode[0] == 'l' || mode[0] == 'L');
  uint32_t hold_ms = dur ? (uint32_t) atoi(dur) : 1500;
  if (hold_ms > 10000) hold_ms = 10000;
  uint32_t all[4] = { 0 };
  const uint32_t *mask = prof.ch_mask;
  if (ch_count(prof.ch_mask) == 0) { for (int c = 0; c <= 80; c++) ch_set(all, c); mask = all; }

  uint8_t seq = (uint8_t) (last_seq + 1);
  tx_frames = 0;
  if (!lng) {
    for (int i = 0; i < 2; i++) tx_seq_for((uint8_t) k, seq++, TX_SEQ_MS, mask);
  } else {
    uint32_t t0 = tusb_time_millis_api();
    int n = 0;
    while (tusb_time_millis_api() - t0 < hold_ms) {
      uint8_t code = (uint8_t) (k | (n < TX_LONG_PRE ? 0x40 : 0xC0));
      tx_seq_for(code, seq++, TX_SEQ_MS, mask);
      n++;
    }
  }
  last_seq = (uint8_t) (seq - 1);
  tx_restore();
  outf("sent %s %s: %lu frames on %d channels, seq up to %02X\r\n",
       pad_key_name((uint8_t) k), lng ? "long" : "short", (unsigned long) tx_frames, ch_count(mask), last_seq);
}

static void profile_cmd(char *a1, char *a2, char *a3, char *a4) {
  profile_t np = { 0 };
  if (!a1 || !a2 || !parse_hex(a1, np.addr, 5) || !parse_hex(a2, np.id, 7)) {
    outf("usage: profile <addr 10 hex> <id 14 hex> [S|N] [channels e.g. 0-50,75-77]\r\n");
    return;
  }
  np.scrambled = true;
  char *chs = a3;
  if (a3 && (a3[0] == 'S' || a3[0] == 'N') && a3[1] == 0) { np.scrambled = a3[0] == 'S'; chs = a4; }
  if (chs && strcmp(chs, "none") && !parse_ch_list(chs, np.ch_mask)) { outf("bad channel list\r\n"); return; }
  np.valid = true;
  prof = np;
  print_profile();
}

// ---------------------------------------------------------------- packets
static void handle_packet(const uint8_t *raw, int8_t rssi, uint32_t t) {
  static uint32_t last_t;
  xn297_packet_t p;
  if (rssi < min_rssi) return;
  total_sync++;
  bool ok = os_mode ? os_decode(raw, raw_len, &p) : (!custom_sync && xn297_decode(raw, addr_len, &p));
  if (ok) record(&p);
  if (quiet) return;
  if (ok && pad_view && pad_packet(&p, rssi)) return;
  if (ok && dedup) {
    static uint8_t last_addr[5], last_pl[32], last_len = 0xFF;
    if (p.payload_len == last_len && !memcmp(last_addr, p.addr, 5) && !memcmp(last_pl, p.payload, p.payload_len))
      return;
    memcpy(last_addr, p.addr, 5); memcpy(last_pl, p.payload, 32); last_len = p.payload_len;
  }
  if (ok) {
    outf("%10lu +%6lu ch=%3u %s rssi=%4d %s", (unsigned long) t, (unsigned long) (t - last_t),
         cur_ch, os_mode ? "1M" : rate_name[rate], rssi, p.enhanced ? "ENH" : "NRM");
    if (p.enhanced) outf(" pid=%u%s", p.pid, p.ack ? " noack" : "");
    outf(" S=%c A=", p.scrambled ? 'Y' : 'N');
    for (int i = 0; i < p.addr_len; i++) outf("%02X", p.addr[i]);
    outf(" P(%u)=", p.payload_len);
    for (int i = 0; i < p.payload_len; i++) outf(" %02X", p.payload[i]);
    outf("\r\n");
    last_t = t;
  } else if (show_raw) {
    outf("%10lu ch=%3u %s rssi=%4d RAW [%02X %02X %02X]", (unsigned long) t, cur_ch, rate_name[rate], rssi,
         sync_bytes[0], sync_bytes[1], sync_bytes[2]);
    for (int i = 0; i < raw_len; i++) outf(" %02X", raw[i]);
    outf("\r\n");
  }
}

static void radio_poll(void) {
  if (rssi_mode || !NRF_RADIO->EVENTS_END) return;
  NRF_RADIO->EVENTS_END = 0;
  uint8_t pkt[RAW_MAX];
  memcpy(pkt, rx_buf, raw_len);       // copy before the next frame lands (END->START short)
  if (sync_variant >= 2)                  // LSB-first capture: put bytes back in MSB-first order
    for (int i = 0; i < raw_len; i++) pkt[i] = rbit8(pkt[i]);
  int8_t rssi = (int8_t) -(int) NRF_RADIO->RSSISAMPLE;
  handle_packet(pkt, rssi, micros());
}

// ---------------------------------------------------------------- energy scan
// Sweeps 2400-2500 MHz, 1 ms per channel, keeps the peak RSSI per channel and
// prints a one-line map every 2 s. Protocol independent: shows where the
// gamepad actually transmits.
static int8_t rssi_peak[MAX_CH + 1];

static void rssi_print(void) {
  outf("      0         1         2         3         4         5         6         7         8         9         10\r\n");
  outf("      0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789\r\n");
  outf("RSSI  ");
  int best = 0;
  for (int c = 0; c <= MAX_CH; c++) {
    int8_t r = rssi_peak[c];
    char ch = r > -50 ? '#' : r > -60 ? '*' : r > -70 ? '+' : r > -80 ? ':' : r > -88 ? '.' : ' ';
    char e = ch; out_write(&e, 1);
    if (r > rssi_peak[best]) best = c;
  }
  outf("\r\npeak ch %d (%d dBm)   legend: # >-50  * >-60  + >-70  : >-80  . >-88 dBm\r\n\r\n", best, rssi_peak[best]);
}

static void rssi_task(void) {
  static uint8_t ch;
  static uint32_t last_print;
  if (!rssi_mode) return;
  radio_disable();
  NRF_RADIO->FREQUENCY = ch;
  NRF_RADIO->EVENTS_READY = 0;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk;
  NRF_RADIO->TASKS_RXEN = 1;
  while (!NRF_RADIO->EVENTS_READY) {}
  uint32_t t0 = micros();
  int8_t peak = -127;
  while (micros() - t0 < 1000) {
    NRF_RADIO->EVENTS_RSSIEND = 0;
    NRF_RADIO->TASKS_RSSISTART = 1;
    while (!NRF_RADIO->EVENTS_RSSIEND) {}
    int8_t r = (int8_t) -(int) NRF_RADIO->RSSISAMPLE;
    if (r > peak) peak = r;
  }
  if (peak > rssi_peak[ch]) rssi_peak[ch] = peak;
  if (++ch > MAX_CH) ch = 0;
  uint32_t now = tusb_time_millis_api();
  if (now - last_print >= 2000) {
    last_print = now;
    rssi_print();
    memset(rssi_peak, -127, sizeof(rssi_peak));
  }
}

static void rssi_stop(void) {
  if (!rssi_mode) return;
  rssi_mode = false;
  radio_disable();
  radio_start_rx();
}

// ---------------------------------------------------------------- scanning
static void scan_task(void) {
  static uint32_t last_hop;
  if (!scanning || rssi_mode) return;
  uint32_t now = tusb_time_millis_api();
  if (now - last_hop < dwell_ms) return;
  last_hop = now;
  cur_ch++;
  if (cur_ch > SCAN_MAX_CH) {
    cur_ch = 0;
    if (scan_both_rates) rate = (rate == RATE_1M) ? RATE_2M : RATE_1M;
    if (!quiet) outf("-- sweep done, now %s --\r\n", rate_name[rate]);
  }
  radio_retune();
}

// ---------------------------------------------------------------- commands
static void print_help(void) {
  outf("\r\n=== XN297 light-remote tool (nRF52840) ===\r\n"
       "Step 1  learn            hold a remote button, finds address / id / channels\r\n"
       "Step 2  press buttons    each change prints e.g. KEY C6  UP     hold\r\n"
       "Step 3  send UP          replay: send <key> [short|long [ms]]\r\n"
       "        keys: ON OFF NIGHT UP DOWN LEFT RIGHT CENTER (or hex code)\r\n"
       "Step 4  export           prints a 'profile ...' line; paste it back to load\r\n"
       "\r\nAdvanced / sniffer commands:\r\n"
       "  scan            hop ch 0-%d (1M/2M alternating when os is off)\r\n"
       "  scan 1 | scan 2 hop at one bitrate only\r\n"
       "  ch <n>          stay on channel n (2400+n MHz)\r\n"
       "  rate 1 | rate 2 set bitrate 1M / 2M\r\n"
       "  alen 3|4|5      XN297 address length (default 5; ENH packets auto-detect)\r\n"
       "  dwell <ms>      time per channel while scanning (now %lu)\r\n"
       "  raw on|off      also show frames failing CRC\r\n"
       "  quiet on|off    don't print packets, only count\r\n"
       "  stats           channel + address summary\r\n"
       "  clear           reset stats\r\n"
       "  sync [0-3]      sync-word bit/byte order variant (try if nothing decodes)\r\n"
       "  rssi            energy scan: which channels are busy (protocol independent)\r\n"
       "  syncword XXXXXX custom 3-byte sync word, raw dump (no arg = back to 710F55)\r\n"
       "  os on|off       1M XN297 via 2M oversampling (default on; needed for PAN125)\r\n"
       "  rawlen <32-255> bytes captured after the sync word\r\n"
       "  minrssi <dBm>   ignore frames weaker than this, e.g. minrssi -60\r\n"
       "  pad on|off      PAN125 pad view: one KEY line per key change (default on)\r\n"
       "  dedup on|off    print packets only when payload changes (default on)\r\n"
       "  status          current settings\r\n"
#ifdef BOARD_NICENANO
       "  bootloader      reboot into the UF2 drive (nice!nano)\r\n"
#endif
       , SCAN_MAX_CH, (unsigned long) dwell_ms);
}

static void print_status(void) {
  outf("os=%s ", os_mode ? "on" : "off");
  outf("mode=%s ch=%u rate=%s alen=%u dwell=%lums raw=%s quiet=%s sync=%u minrssi=%d syncword=%02X%02X%02X\r\n",
       scanning ? (scan_both_rates ? "scan(1M+2M)" : "scan") : "fixed", cur_ch, rate_name[rate],
       addr_len, (unsigned long) dwell_ms, show_raw ? "on" : "off", quiet ? "on" : "off", sync_variant, min_rssi, sync_bytes[0], sync_bytes[1], sync_bytes[2]);
}

static void run_command(char *line) {
  char *cmd = strtok(line, " \t");
  char *arg = strtok(NULL, " \t");
  if (!cmd) return;
  for (char *c = cmd; *c; c++) *c = (char) tolower((unsigned char) *c);
  bool on = arg && (!strcmp(arg, "on") || !strcmp(arg, "1"));
  rssi_stop();
  if (strcmp(cmd, "learn") && learning) { learning = false; outf("(learn stopped)\r\n"); }

  if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) print_help();
  else if (!strcmp(cmd, "scan")) {
    scanning = true;
    if (os_mode) { scan_both_rates = false; rate = RATE_2M; }
    else {
      scan_both_rates = (arg == NULL);
      if (arg) rate = (atoi(arg) == 2) ? RATE_2M : RATE_1M;
    }
    cur_ch = 0; radio_retune(); print_status();
  } else if (!strcmp(cmd, "ch") && arg) {
    int n = atoi(arg);
    if (n < 0 || n > MAX_CH) { outf("channel 0-%d\r\n", MAX_CH); return; }
    scanning = false; cur_ch = (uint8_t) n; radio_retune(); print_status();
  } else if (!strcmp(cmd, "rate") && arg) {
    if (os_mode) { os_mode = false; apply_mode(); radio_disable(); radio_set_sync(); outf("os off\r\n"); }
    rate = (atoi(arg) == 2) ? RATE_2M : RATE_1M;
    scan_both_rates = false; radio_retune(); print_status();
  } else if (!strcmp(cmd, "alen") && arg) {
    int n = atoi(arg);
    if (n >= 3 && n <= 5) addr_len = (uint8_t) n;
    print_status();
  } else if (!strcmp(cmd, "dwell") && arg) {
    int n = atoi(arg);
    if (n >= 1 && n <= 10000) dwell_ms = (uint32_t) n;
    print_status();
  } else if (!strcmp(cmd, "raw")) { show_raw = on; print_status(); }
  else if (!strcmp(cmd, "quiet")) { quiet = on; print_status(); }
  else if (!strcmp(cmd, "stats")) print_stats();
  else if (!strcmp(cmd, "rssi")) {
    memset(rssi_peak, -127, sizeof(rssi_peak));
    rssi_mode = true;
    outf("energy scan 2400-2500 MHz, type any command to stop\r\n");
  }
  else if (!strcmp(cmd, "os")) {
    os_mode = on; apply_mode(); radio_disable(); radio_set_sync(); radio_start_rx(); clear_stats(); print_status();
  }
  else if (!strcmp(cmd, "rawlen")) {
    int n = arg ? atoi(arg) : XN297_RAW_LEN;
    if (n < XN297_RAW_LEN) n = XN297_RAW_LEN;
    if (n > RAW_MAX) n = RAW_MAX;
    raw_len = (uint8_t) n;
    radio_disable(); radio_set_sync(); radio_start_rx();
    outf("capture length %u bytes\r\n", raw_len);
  }
  else if (!strcmp(cmd, "minrssi")) { min_rssi = arg ? atoi(arg) : -127; print_status(); }
  else if (!strcmp(cmd, "learn")) learn_start_cmd();
  else if (!strcmp(cmd, "send")) send_cmd(arg, strtok(NULL, " \t"), strtok(NULL, " \t"));
  else if (!strcmp(cmd, "export")) print_profile();
  else if (!strcmp(cmd, "profile")) {
    char *id = strtok(NULL, " \t"), *sc = strtok(NULL, " \t"), *chs = strtok(NULL, " \t");
    profile_cmd(arg, id, sc, chs);
  }
  else if (!strcmp(cmd, "pad")) { pad_view = on; outf("pad view %s\r\n", on ? "on" : "off"); }
  else if (!strcmp(cmd, "dedup")) { dedup = on; print_status(); }
  else if (!strcmp(cmd, "syncword")) {
    if (os_mode) { os_mode = false; apply_mode(); outf("os off\r\n"); }
    if (arg && strlen(arg) == 6) {
      uint32_t v = strtoul(arg, NULL, 16);
      sync_bytes[0] = (uint8_t) (v >> 16); sync_bytes[1] = (uint8_t) (v >> 8); sync_bytes[2] = (uint8_t) v;
    } else {
      sync_bytes[0] = 0x71; sync_bytes[1] = 0x0F; sync_bytes[2] = 0x55;
    }
    custom_sync = !(sync_bytes[0] == 0x71 && sync_bytes[1] == 0x0F && sync_bytes[2] == 0x55);
    if (custom_sync) show_raw = true;
    radio_disable(); radio_set_sync(); radio_start_rx(); clear_stats();
    outf("sync word %02X %02X %02X%s\r\n", sync_bytes[0], sync_bytes[1], sync_bytes[2],
         custom_sync ? " (custom: raw dump only)" : " (XN297)");
  }
  else if (!strcmp(cmd, "clear")) { clear_stats(); outf("stats cleared\r\n"); }
  else if (!strcmp(cmd, "status")) print_status();
  else if (!strcmp(cmd, "sync")) {
    if (arg) {
      int n = atoi(arg);
      if (n >= 0 && n <= 3) { if (os_mode) { os_mode = false; apply_mode(); } sync_variant = (uint8_t) n; radio_disable(); radio_set_sync(); radio_start_rx(); clear_stats(); }
    }
    for (int i = 0; i < 4; i++) outf("%c sync %s\r\n", i == sync_variant ? '*' : ' ', sync_desc[i]);
  }
#ifdef BOARD_NICENANO
  else if (!strcmp(cmd, "bootloader")) {   // Adafruit UF2 bootloader: GPREGRET 0x57 = stay in UF2 mode
    outf("rebooting into UF2 bootloader...\r\n");
    tud_cdc_write_flush(); tud_task(); board_delay(100);
    NRF_POWER->GPREGRET = 0x57;
    NVIC_SystemReset();
  }
#endif
  else outf("unknown command, type help\r\n");
}

static void cdc_task(void) {
  static char line[200];
  static uint8_t len;
  static bool was_connected;
  bool conn = tud_cdc_connected();
  if (conn && !was_connected) { print_help(); print_status(); }
  was_connected = conn;

  while (tud_cdc_available()) {
    int ch = tud_cdc_read_char();
    if (ch < 0) break;
    if (ch == '\r' || ch == '\n') {
      if (len) { out_write("\r\n", 2); line[len] = 0; run_command(line); len = 0; }
    } else if ((ch == 8 || ch == 127) && len) {
      len--; out_write("\b \b", 3);
    } else if (len < sizeof(line) - 1 && ch >= 32 && ch < 127) {
      line[len++] = (char) ch;
      char e = (char) ch; out_write(&e, 1);   // echo
    }
  }
  tud_cdc_write_flush();
}

// ---------------------------------------------------------------- LED
static void led_task(void) {
  static uint32_t last_ms, last_ok;
  static bool led;
  uint32_t now = tusb_time_millis_api();
  if (total_ok != last_ok) {         // flash on every valid packet
    last_ok = total_ok; board_led_write(true); last_ms = now; led = true;
    return;
  }
  uint32_t period = tud_mounted() ? 1000 : 250;
  if (led && now - last_ms > 30 && total_ok) { board_led_write(false); led = false; last_ms = now; }
  if (now - last_ms >= period) { led = !led; board_led_write(led); last_ms = now; }
}

int main(void) {
  board_init();
  tusb_rhport_init_t dev_init = { .role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_AUTO };
  tusb_init(BOARD_TUD_RHPORT, &dev_init);
  board_init_after_tusb();

  timer_init();
  apply_mode();
  radio_init();

  while (1) {
    tud_task();
    radio_poll();
    scan_task();
    learn_task();
    rssi_task();
    radio_poll();
    pad_task();
    cdc_task();
    led_task();
  }
}

// 1200 bps touch -> bootloader (same as the TinyUSB examples)
void tud_cdc_line_state_cb(uint8_t instance, bool dtr, bool rts) {
  (void) rts;
  if (!dtr && instance == 0) {
    cdc_line_coding_t coding;
    tud_cdc_get_line_coding(&coding);
    if (coding.bit_rate == 1200) board_reset_to_bootloader();
  }
}
