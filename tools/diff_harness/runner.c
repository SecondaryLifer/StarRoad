/* M1a diff-harness runner.
 *
 * Reads an initial CPU + memory state from stdin, invokes the generated
 * routine SMRPG_ENTRY (set via -D at compile time), and writes the final
 * state to stdout. The pytest diff test compares this byte-for-byte
 * against the Python reference interpreter.
 *
 * Stdin format (one field per line):
 *   A <hex>          ; initial accumulator (0..FFFF)
 *   X <hex>
 *   Y <hex>
 *   SP <hex>
 *   DP <hex>
 *   DB <hex>
 *   PB <hex>
 *   P <hex>
 *   E <0|1>
 *   M <addr> <byte>  ; preseed memory cell; may repeat
 *   GO               ; run the routine
 *
 * Stdout: register lines (same shape, current values), then "M <addr> <byte>"
 * for every nonzero cell in 0..0xFFFF.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "runtime.h"
#include "smrpg_generated.h"

#define MEM_SIZE (1u << 24)

static uint8_t g_mem[MEM_SIZE];

int main(void) {
    cpu816_t cpu;
    cpu816_reset(&cpu);

    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        if (line[0] == 0) continue;
        if (strcmp(line, "GO") == 0) break;
        char tag[16]; unsigned long v1 = 0, v2 = 0;
        int n = sscanf(line, "%15s %lx %lx", tag, &v1, &v2);
        if (n < 2) continue;
        if      (!strcmp(tag, "A"))  cpu.a  = (uint16_t)v1;
        else if (!strcmp(tag, "X"))  cpu.x  = (uint16_t)v1;
        else if (!strcmp(tag, "Y"))  cpu.y  = (uint16_t)v1;
        else if (!strcmp(tag, "SP")) cpu.sp = (uint16_t)v1;
        else if (!strcmp(tag, "DP")) cpu.dp = (uint16_t)v1;
        else if (!strcmp(tag, "DB")) cpu.db = (uint8_t)v1;
        else if (!strcmp(tag, "PB")) cpu.pb = (uint8_t)v1;
        else if (!strcmp(tag, "P"))  cpu.p  = (uint8_t)v1;
        else if (!strcmp(tag, "E"))  cpu.e  = (uint8_t)v1;
        else if (!strcmp(tag, "M")) {
            if (n == 3 && v1 < MEM_SIZE) g_mem[v1] = (uint8_t)v2;
        }
    }

    SMRPG_ENTRY(&cpu, g_mem);

    printf("A %X\nX %X\nY %X\nSP %X\nDP %X\nDB %X\nPB %X\nP %X\nE %u\n",
           cpu.a, cpu.x, cpu.y, cpu.sp, cpu.dp, cpu.db, cpu.pb, cpu.p, cpu.e);
    for (uint32_t i = 0; i <= 0xFFFF; i++) {
        if (g_mem[i]) printf("M %X %X\n", i, g_mem[i]);
    }
    return 0;
}
