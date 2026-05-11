/* Width-aware memory access helpers for transpiled M1d code.
 *
 * 65c816 little-endian. LOAD16 reads two consecutive bytes; STORE16 writes
 * them. Both go through the existing flat byte bus so any future SA-1 / IO
 * wrappers around bus_read/bus_write apply uniformly.
 */
#ifndef SMRPG_CPU_CPU816_WIDTHS_H
#define SMRPG_CPU_CPU816_WIDTHS_H

#include <stdint.h>

#define LOAD16(mem, addr) \
    ((uint16_t)((uint16_t)(mem)[(addr)] | ((uint16_t)(mem)[(addr) + 1] << 8)))

#define STORE16(mem, addr, v)            \
    do {                                  \
        uint16_t _v16 = (uint16_t)(v);    \
        (mem)[(addr)]     = (uint8_t)_v16;        \
        (mem)[(addr) + 1] = (uint8_t)(_v16 >> 8); \
    } while (0)

#endif /* SMRPG_CPU_CPU816_WIDTHS_H */
