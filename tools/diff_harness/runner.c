/* M1a diff-harness runner.
 *
 * Reads an initial CPU + memory state from stdin, invokes the generated
 * routine SMRPG_ENTRY (set via -D at compile time), and writes the final
 * state to stdout. The pytest diff test compares this byte-for-byte
 * against the Python reference interpreter.
 *
 * M1l: the routine now takes an smrpg_bus_t* instead of a raw byte array.
 * The diff harness constructs a stub bus with no IO handlers registered,
 * so all reads/writes fall through to the flat g_ram buffer -- exact-match
 * behaviour with the refsim is preserved.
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
#include "cpu/cpu816_bus.h"
#include "smrpg_generated.h"

static uint8_t g_ram[SMRPG_BUS_SIZE];
static smrpg_bus_t g_bus;

/* M1m-fuse-branches: generated code calls smrpg_fuse_tick on every function
 * entry and every branch taken. The diff harness has no fuse, so this is a
 * no-op stub that satisfies the linker. */
void smrpg_fuse_tick(void) { }

int main(void) {
    cpu816_t cpu;
    cpu816_reset(&cpu);
    smrpg_bus_init(&g_bus, g_ram);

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
            if (n == 3 && v1 < SMRPG_BUS_SIZE) g_ram[v1] = (uint8_t)v2;
        }
    }

    SMRPG_ENTRY(&cpu, &g_bus);

    printf("A %X\nX %X\nY %X\nSP %X\nDP %X\nDB %X\nPB %X\nP %X\nE %u\n",
           cpu.a, cpu.x, cpu.y, cpu.sp, cpu.dp, cpu.db, cpu.pb, cpu.p, cpu.e);
    for (uint32_t i = 0; i <= 0xFFFF; i++) {
        if (g_ram[i]) printf("M %X %X\n", i, g_ram[i]);
    }
    return 0;
}
