/* 65c816 interpreter conformance test against SingleStepTests/65816.
 *
 * The JSON suites are pre-converted into .cache/sst/<op>.<n|e>.txt by the
 * fetch script (see tools/host/fetch_sst.py). Each test runs exactly one
 * instruction on a flat 16 MB memory and compares registers, touched RAM
 * and the cycle count (every access and internal op = 1 cycle here).
 *
 *   gcc -std=c99 -O2 -Wall -Isource/core tools/host/test_cpu.c \
 *       source/core/cpu65816.c -o .cache/test_cpu && .cache/test_cpu .cache/sst
 */
#include "cpu65816.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *mem;

static uint8_t rd(void *ctx, uint32_t a) { (void)ctx; return mem[a & 0xFFFFFF]; }
static void wr(void *ctx, uint32_t a, uint8_t v) { (void)ctx; mem[a & 0xFFFFFF] = v; }

typedef struct { unsigned pc, s, p, a, x, y, dbr, d, pbr, e; } regs_t;

static int read_regs(FILE *f, regs_t *r) {
    return fscanf(f, "%u %u %u %u %u %u %u %u %u %u", &r->pc, &r->s, &r->p, &r->a,
                  &r->x, &r->y, &r->dbr, &r->d, &r->pbr, &r->e) == 10;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".cache/sst";
    int check_cycles = argc > 2 ? atoi(argv[2]) : 1;
    mem = calloc(1, 0x1000000);
    static cpu65816_t c;
    c.read_io = rd;
    c.write_io = wr;
    cpu_init(&c);
    c.io_cost = 1;
    for (int i = 0; i < CPU_PAGES; i++) {
        c.rpage[i] = mem + ((uint32_t)i << 12);
        c.wpage[i] = mem + ((uint32_t)i << 12);
        c.rcost[i] = 1;
    }
    long total = 0, fails = 0, cyc_fails = 0;
    int op_fail[512] = {0}, op_cyc[512] = {0};
    char name[64], path[512];
    for (int op = 0; op < 256; op++) {
        for (int m = 0; m < 2; m++) {
            snprintf(path, sizeof path, "%s/%02x.%c.txt", dir, op, m ? 'e' : 'n');
            FILE *f = fopen(path, "r");
            if (!f) continue;
            char tag[4];
            while (fscanf(f, "%3s %63s", tag, name) == 2) {
                regs_t ri, rf;
                int n;
                static unsigned ia[64], iv[64], fa[64], fv[64];
                int ni, nf;
                fscanf(f, "%3s", tag); read_regs(f, &ri); fscanf(f, "%d", &ni);
                for (n = 0; n < ni; n++) fscanf(f, "%u %u", &ia[n], &iv[n]);
                fscanf(f, "%3s", tag); read_regs(f, &rf); fscanf(f, "%d", &nf);
                for (n = 0; n < nf; n++) fscanf(f, "%u %u", &fa[n], &fv[n]);
                int ncyc;
                fscanf(f, "%3s %d", tag, &ncyc);

                for (n = 0; n < ni; n++) mem[ia[n]] = (uint8_t)iv[n];
                c.pc = (uint16_t)ri.pc; c.s = (uint16_t)ri.s; c.p = (uint8_t)ri.p;
                c.a = (uint16_t)ri.a; c.x = (uint16_t)ri.x; c.y = (uint16_t)ri.y;
                c.db = (uint8_t)ri.dbr; c.d = (uint16_t)ri.d; c.pb = (uint8_t)ri.pbr;
                c.e = (uint8_t)ri.e;
                if (c.e) c.s = (uint16_t)(0x0100 | (c.s & 0xFF));   /* E mode forces S high */
                c.waiting = c.stopped = 0;
                c.nmi_pending = 0; c.irq_line = 0;
                c.clock = 0;
                if (op == 0x44 || op == 0x54) {
                    /* SingleStepTests caps MVP/MVN at 100 cycles (14 complete
                     * 7-cycle transfers + 2 instruction fetches of the 15th). */
                    int rem = ncyc % 7;
                    cpu_run(&c, ncyc - rem);
                    if (rem && c.a != 0xFFFF) {
                        c.pc = (uint16_t)(c.pc + rem);
                        c.clock += rem;
                    }
                } else {
                    cpu_run(&c, 1);
                }
                int ok = c.pc == rf.pc && c.s == rf.s && c.p == rf.p && c.a == rf.a &&
                         c.x == rf.x && c.y == rf.y && c.db == rf.dbr && c.d == rf.d &&
                         c.pb == rf.pbr && c.e == rf.e;
                for (n = 0; n < nf; n++) if (mem[fa[n]] != fv[n]) ok = 0;
                total++;
                if (!ok) {
                    if (op_fail[op * 2 + m]++ == 0) {
                        printf("FAIL %s: got pc=%04X s=%04X p=%02X a=%04X x=%04X y=%04X db=%02X d=%04X pb=%02X e=%d\n"
                               "      want pc=%04X s=%04X p=%02X a=%04X x=%04X y=%04X db=%02X d=%04X pb=%02X e=%d\n",
                               name, c.pc, c.s, c.p, c.a, c.x, c.y, c.db, c.d, c.pb, c.e,
                               rf.pc, rf.s, rf.p, rf.a, rf.x, rf.y, rf.dbr, rf.d, rf.pbr, rf.e);
                        for (n = 0; n < nf; n++)
                            if (mem[fa[n]] != fv[n]) printf("      mem[%06X]=%02X want %02X\n", fa[n], mem[fa[n]], fv[n]);
                    }
                    fails++;
                } else if (check_cycles && c.clock != ncyc) {
                    if (op_cyc[op * 2 + m]++ == 0)
                        printf("CYC  %s: %lld cycles, want %d\n", name, (long long)c.clock, ncyc);
                    cyc_fails++;
                }
                for (n = 0; n < nf; n++) mem[fa[n]] = 0;
                for (n = 0; n < ni; n++) mem[ia[n]] = 0;
            }
            fclose(f);
        }
    }
    int bad_ops = 0;
    for (int i = 0; i < 512; i++) if (op_fail[i]) bad_ops++;
    printf("%ld tests, %ld state failures (%d opcode/mode files), %ld cycle mismatches\n",
           total, fails, bad_ops, cyc_fails);
    return (fails || (check_cycles && cyc_fails)) ? 1 : 0;
}
