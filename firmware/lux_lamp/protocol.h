/*
 * Telemetry line frame: error detection for the serial link.
 *
 * The line has the form
 *     pir,light,brightness,target,state,voltage_mV,current_mA,power_mW,seq*HH
 * where seq grows on every line (0–255, wraps around) and HH is a checksum
 * as two hex characters: the XOR of all bytes before the '*' character, as in the NMEA
 * sentences of GPS receivers. The dashboard rejects a line whose sum does not match, and
 * infers lost lines from the gaps in the sequence numbers.
 *
 * The file is plain C, so it can be tested on a PC (test/test_protocol.c).
 */
#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdint.h>
#include <string.h>

/* XOR of all bytes of the string. Even one changed bit changes the sum. */
static inline uint8_t frame_xor(const char *s) {
    uint8_t x = 0;
    while (*s) x ^= (uint8_t)*s++;
    return x;
}

/* Appends '*' and the checksum to the line. The buffer must have room for 3 more characters. */
static inline void frame_close(char *line) {
    static const char hex[] = "0123456789ABCDEF";
    uint8_t x = frame_xor(line);
    char *p = line + strlen(line);
    p[0] = '*';
    p[1] = hex[x >> 4];
    p[2] = hex[x & 0x0F];
    p[3] = '\0';
}

#endif
