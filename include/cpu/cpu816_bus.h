/* SNES memory bus for transpiled M1l+ code.
 *
 * Replaces the flat uint8_t array previously passed as `mem`. Reads and
 * writes flow through bus_read8/bus_write8/bus_read16/bus_write16. IO
 * ranges ($2100-$21FF PPU, $2200-$22FF SA-1, $4200-$43FF CPU IO) trap
 * to registered handlers; everything else hits a flat byte buffer.
 */
#ifndef SMRPG_CPU_CPU816_BUS_H
#define SMRPG_CPU_CPU816_BUS_H

#include <stdint.h>

#define SMRPG_BUS_SIZE   (1u << 24)   /* 24-bit address space */

typedef struct smrpg_bus smrpg_bus_t;

typedef uint8_t (*smrpg_io_read_fn) (smrpg_bus_t *bus, uint32_t addr);
typedef void    (*smrpg_io_write_fn)(smrpg_bus_t *bus, uint32_t addr, uint8_t v);

struct smrpg_bus {
    uint8_t *ram;   /* Flat byte buffer; size SMRPG_BUS_SIZE. Owned by caller. */

    /* IO handler tables. Each address range $2100-$21FF, $2200-$22FF,
     * $4200-$43FF gets one slot per byte (0x100 + 0x100 + 0x200 = 0x400
     * total). NULL means "use ram[addr]" (default no-op). */
    smrpg_io_read_fn  io_read [0x400];
    smrpg_io_write_fn io_write[0x400];

    /* Optional opaque user context for the handler implementations. */
    void *user;
};

/* Initialise -- zeroes handler tables, points ram at the caller's buffer. */
static inline void smrpg_bus_init(smrpg_bus_t *bus, uint8_t *ram) {
    bus->ram = ram;
    for (int i = 0; i < 0x400; i++) {
        bus->io_read [i] = 0;
        bus->io_write[i] = 0;
    }
    bus->user = 0;
}

/* Map a 24-bit address to an IO slot index, or -1 if not in IO range.
 * IO ranges are mirrored across banks $00-$3F and $80-$BF (LoROM mirror
 * region). For addresses outside those banks, returns -1. */
static inline int smrpg_bus_io_slot(uint32_t addr) {
    uint32_t bank = (addr >> 16) & 0xFF;
    uint32_t off  = addr & 0xFFFF;
    if (bank < 0x40 || (bank >= 0x80 && bank < 0xC0)) {
        if (off >= 0x2100 && off < 0x2200) return (int)(off - 0x2100);              /* 0x000-0x0FF */
        if (off >= 0x2200 && off < 0x2300) return (int)(off - 0x2200) + 0x100;      /* 0x100-0x1FF */
        if (off >= 0x4200 && off < 0x4400) return (int)(off - 0x4200) + 0x200;      /* 0x200-0x3FF */
    }
    return -1;
}

/* M2e-trace: optional external read-trace hook. If the host (source/main.c)
 * defines this symbol, every non-IO bus read calls it. Used to detect
 * boot-time poll loops by counting consecutive reads of the same address.
 * Default no-op when unused. */
__attribute__((weak)) void smrpg_bus_trace_read(uint32_t addr);

static inline uint8_t smrpg_bus_read8(smrpg_bus_t *bus, uint32_t addr) {
    addr &= (SMRPG_BUS_SIZE - 1);
    int slot = smrpg_bus_io_slot(addr);
    if (slot >= 0 && bus->io_read[slot]) {
        return bus->io_read[slot](bus, addr);
    }
    if (smrpg_bus_trace_read) smrpg_bus_trace_read(addr);
    return bus->ram[addr];
}

static inline void smrpg_bus_write8(smrpg_bus_t *bus, uint32_t addr, uint8_t v) {
    addr &= (SMRPG_BUS_SIZE - 1);
    int slot = smrpg_bus_io_slot(addr);
    if (slot >= 0 && bus->io_write[slot]) {
        bus->io_write[slot](bus, addr, v);
        return;
    }
    bus->ram[addr] = v;
}

/* 16-bit helpers (little-endian). */
static inline uint16_t smrpg_bus_read16(smrpg_bus_t *bus, uint32_t addr) {
    return (uint16_t)smrpg_bus_read8(bus, addr) |
           ((uint16_t)smrpg_bus_read8(bus, (addr + 1) & (SMRPG_BUS_SIZE - 1)) << 8);
}

static inline void smrpg_bus_write16(smrpg_bus_t *bus, uint32_t addr, uint16_t v) {
    smrpg_bus_write8(bus, addr, (uint8_t)v);
    smrpg_bus_write8(bus, (addr + 1) & (SMRPG_BUS_SIZE - 1), (uint8_t)(v >> 8));
}

#endif /* SMRPG_CPU_CPU816_BUS_H */
