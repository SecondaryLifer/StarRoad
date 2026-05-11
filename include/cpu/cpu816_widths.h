/* Width-aware memory access helpers -- M1l routes through the smrpg_bus_t.
 *
 * 65c816 little-endian. LOAD16 reads two consecutive bytes; STORE16 writes
 * them. Both go through smrpg_bus_read16/smrpg_bus_write16 so IO trap
 * handlers registered on the bus apply uniformly.
 */
#ifndef SMRPG_CPU_CPU816_WIDTHS_H
#define SMRPG_CPU_CPU816_WIDTHS_H

#include <stdint.h>
#include "cpu/cpu816_bus.h"

#define LOAD16(mem, addr)        smrpg_bus_read16((mem), (uint32_t)(addr))
#define STORE16(mem, addr, v)    smrpg_bus_write16((mem), (uint32_t)(addr), (uint16_t)(v))

#endif /* SMRPG_CPU_CPU816_WIDTHS_H */
