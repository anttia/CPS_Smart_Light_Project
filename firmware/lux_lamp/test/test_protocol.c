/*
 * Test of protocol.h on a PC: the checksum format and the detection of errors.
 *
 *   gcc -std=c99 -Wall -Wextra -I.. test_protocol.c -o test_protocol && ./test_protocol
 *
 * Finally prints an example line, which the dashboard's test checks in the same way.
 */
#include <stdio.h>
#include <string.h>
#include "protocol.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("  ERROR: %s\n", msg); failures++; } } while (0)

int main(void) {
    char line[80] = "1,150,42,150,1,4987,412,2050,17";
    uint8_t x = frame_xor(line);
    frame_close(line);
    char expected[8];
    snprintf(expected, sizeof expected, "*%02X", x);
    printf("frame: %s\n", line);
    CHECK(strstr(line, expected) == line + strlen(line) - 3, "the checksum is not at the end of the line");

    /* Every single bit error in the data changes the sum. */
    int flips = 0, caught = 0;
    const char *data = "1,150,42,150,1,4987,412,2050,17";
    for (size_t i = 0; i < strlen(data); i++)
        for (int b = 0; b < 7; b++) {             // ASCII: bits 0–6
            char bad[80];
            strcpy(bad, data);
            bad[i] ^= (char)(1 << b);
            if (bad[i] == '\0') continue;
            flips++;
            if (frame_xor(bad) != x) caught++;
        }
    printf("single bit errors %d, detected %d\n", flips, caught);
    CHECK(flips == caught, "not all single bit errors were detected");

    /* Two identical bits in different bytes cancel each other out: XOR does not detect this. */
    char two[80];
    strcpy(two, data);
    two[0] ^= 2; two[2] ^= 2;
    printf("two identical bits in different bytes: %s\n", frame_xor(two) == x ? "not detected (XOR limitation)" : "detected");

    printf(failures ? "\n%d tests failed\n" : "\nAll tests passed\n", failures);
    return failures ? 1 : 0;
}
