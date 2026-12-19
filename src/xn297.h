// XN297 / XN297L packet decoder.
// Ported from DIY-Multiprotocol-TX-Module (XN297Dump_nrf24l01.ino, XN297_EMU.ino), GPLv3.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define XN297_RAW_LEN 32   // bytes captured after the 71 0F 55 sync word

typedef struct {
  bool     scrambled;
  bool     enhanced;
  bool     ack;          // enhanced only: no_ack bit
  uint8_t  pid;          // enhanced only
  uint8_t  addr_len;     // 3..5
  uint8_t  addr[5];      // address, as XN297 registers hold it
  uint8_t  payload_len;
  uint8_t  payload[32];
} xn297_packet_t;

// raw: XN297_RAW_LEN bytes as received MSB-first after the sync word.
// addr_len: expected address length (3..5); enhanced packets auto-correct it.
// Returns true when a valid XN297 CRC is found.
bool xn297_decode(const uint8_t raw[XN297_RAW_LEN], uint8_t addr_len, xn297_packet_t *out);

// Build the on-air bytes that follow the 71 0F 55 sync word for a normal
// (non-enhanced) XN297 packet: address, payload, CRC16.
// Returns the number of bytes written to out (addr_len + len + 2).
int xn297_encode(const uint8_t *addr, uint8_t addr_len, const uint8_t *payload, uint8_t len,
                 bool scrambled, uint8_t *out);
