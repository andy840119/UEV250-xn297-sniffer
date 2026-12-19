// XN297 / XN297L packet decoder.
// Ported from DIY-Multiprotocol-TX-Module (XN297Dump_nrf24l01.ino, XN297_EMU.ino), GPLv3.
#include <string.h>
#include "xn297.h"

#define SCRAMBLE_SEED 0xE3B14BE0u  // whitening x^7 + x^3 + 1, seed 0x71: first 28 bits
#define CRC_LEN 2

static uint16_t crc;

static void crc16_update(uint8_t a, uint8_t bits) {
  crc ^= (uint16_t) a << 8;
  while (bits--) {
    if (crc & 0x8000) crc = (uint16_t) ((crc << 1) ^ 0x1021);
    else crc = (uint16_t) (crc << 1);
  }
}

static uint8_t bit_reverse(uint8_t b) {
  uint8_t o = 0;
  for (int i = 0; i < 8; i++) { o = (uint8_t) ((o << 1) | (b & 1)); b >>= 1; }
  return o;
}

static uint16_t crc_xorout(bool scramble, uint16_t bits) {
  uint16_t xorout = 0xFFFF ^ 0xB5D2;
  uint8_t lfsr = 0x71, s;
  for (uint16_t i = 0; i < bits + 16; i++) {
    s = scramble ? lfsr >> 6 : 0;
    lfsr = (uint8_t) (((lfsr << 1) | (((lfsr >> 6) ^ (lfsr >> 2)) & 1)) & 0x7F);
    if (i < bits) {
      if ((xorout >> 15) ^ s) xorout = (uint16_t) ((xorout << 1) ^ 0x1021);
      else xorout = (uint16_t) (xorout << 1);
    } else {
      xorout ^= (uint16_t) ((uint16_t) s << (bits + 15 - i));
    }
  }
  return (uint16_t) ~xorout;
}

static uint8_t scr[XN297_RAW_LEN];
static uint16_t xorout_tab[2][XN297_RAW_LEN * 8 + 10 + 1];
static bool tables_ready;

static void init_tables(void) {
  uint32_t lfsr = SCRAMBLE_SEED;
  for (int i = 0; i < XN297_RAW_LEN; i++) {
    uint8_t s = (uint8_t) (lfsr >> 24);
    lfsr = (lfsr << 8) | (uint32_t) ((uint8_t) (s ^ (lfsr >> 8))) << 4;
    scr[i] = s;
  }
  for (int sc = 0; sc < 2; sc++)
    for (int b = 0; b < (int) (sizeof(xorout_tab[0]) / 2); b++)
      xorout_tab[sc][b] = crc_xorout(sc, (uint16_t) b);
  tables_ready = true;
}

// Enhanced PCF: first 6 bits after the address hold the payload length.
static bool pcf_consistent(const uint8_t *un, uint8_t plen, uint8_t *addr_len) {
  if ((un[*addr_len] >> 1) == plen - *addr_len) return true;
  for (uint8_t a = 3; a <= 5; a++)
    if (plen >= a && (un[a] >> 1) == plen - a) { *addr_len = a; return true; }
  return false;
}

bool xn297_decode(const uint8_t raw[XN297_RAW_LEN], uint8_t addr_len, xn297_packet_t *out) {
  uint8_t sc[XN297_RAW_LEN], un[XN297_RAW_LEN];
  uint16_t c;
  if (!tables_ready) init_tables();
  if (addr_len < 3 || addr_len > 5) addr_len = 5;
  memset(out, 0, sizeof(*out));

  // ---- enhanced packet first (its PCF length field gives a consistency check) (9-bit PCF: 6-bit length, 2-bit pid, no_ack)
  uint16_t crc_save = 0xB5D2;
  uint8_t plen = 0;
  bool scrambled = false;
  for (uint8_t i = 0; i < XN297_RAW_LEN - 3; i++) {
    sc[i] = raw[i] ^ scr[i];
    crc = crc_save;
    crc16_update(raw[i], 8);
    crc_save = crc;
    crc16_update(raw[i + 1] & 0xC0, 2);
    c = (uint16_t) ((raw[i + 1] << 10) | (raw[i + 2] << 2) | (raw[i + 3] >> 6));
    if (i >= 3) {
      if ((crc ^ xorout_tab[1][8 * i + 10]) == c) {
        sc[i + 1] = raw[i + 1] ^ scr[i + 1];
        if (pcf_consistent(sc, i, &addr_len)) { plen = i; scrambled = true; memcpy(un, sc, plen + 2); break; }
      }
      if ((crc ^ xorout_tab[0][8 * i + 10]) == c) {
        if (pcf_consistent(raw, i, &addr_len)) { plen = i; scrambled = false; memcpy(un, raw, plen + 2); break; }
      }
    }
  }
  if (plen != 0) {
    out->enhanced = true;
    out->scrambled = scrambled;
    out->addr_len = addr_len;
    out->pid = (uint8_t) (((un[addr_len] & 0x01) << 1) | (un[addr_len + 1] >> 7));
    out->ack = (un[addr_len + 1] >> 6) & 0x01;
    for (uint8_t i = 0; i < addr_len; i++) out->addr[addr_len - 1 - i] = un[i];
    out->payload_len = (uint8_t) (plen - addr_len);
    for (uint8_t i = addr_len; i < plen; i++)
      out->payload[i - addr_len] = bit_reverse((uint8_t) ((un[i + 1] << 2) | (un[i + 2] >> 6)));
    return true;
  }

  // ---- normal (non-enhanced) packet
  crc = 0xB5D2;
  for (uint8_t i = 0; i < addr_len; i++) {
    crc16_update(raw[i], 8);
    un[addr_len - 1 - i] = raw[i];
    sc[addr_len - 1 - i] = raw[i] ^ scr[i];
  }
  for (uint8_t i = addr_len; i < XN297_RAW_LEN - CRC_LEN; i++) {
    crc16_update(raw[i], 8);
    sc[i] = bit_reverse(raw[i] ^ scr[i]);
    un[i] = bit_reverse(raw[i]);
    for (int s = 0; s < 2; s++) {
      c = crc ^ xorout_tab[s][8 * (i + 1)];
      if ((c >> 8) == raw[i + 1] && (c & 0xff) == raw[i + 2]) {
        const uint8_t *src = s ? sc : un;
        out->scrambled = s;
        out->addr_len = addr_len;
        memcpy(out->addr, src, addr_len);
        out->payload_len = (uint8_t) (i + 1 - addr_len);
        memcpy(out->payload, src + addr_len, out->payload_len);
        return true;
      }
    }
  }

  return false;
}

int xn297_encode(const uint8_t *addr, uint8_t addr_len, const uint8_t *payload, uint8_t len,
                 bool scrambled, uint8_t *out) {
  uint32_t lfsr = scrambled ? SCRAMBLE_SEED : 0;
  int n = 0;
  crc = 0xFFFF;
  for (uint8_t i = 0; i < addr_len + len; i++) {
    uint8_t b = i < addr_len ? addr[addr_len - 1 - i] : bit_reverse(payload[i - addr_len]);
    crc16_update(b, 8);
    uint8_t s = (uint8_t) (lfsr >> 24);
    lfsr = (lfsr << 8) | (uint32_t) ((uint8_t) (s ^ (lfsr >> 8))) << 4;
    out[n++] = b ^ s;
  }
  uint16_t c = (uint16_t) (~crc ^ (lfsr >> 16));
  out[n++] = (uint8_t) (c >> 8);
  out[n++] = (uint8_t) c;
  return n;
}
