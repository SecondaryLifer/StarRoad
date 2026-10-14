#include "dbg.h"

#include <3ds.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void dbg_log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof buf) n = (int)sizeof buf - 1;
    svcOutputDebugString(buf, n);
}

static u8 s_exc_stack[0x2000] __attribute__((aligned(8)));

static const char *exc_name(u32 type) {
    switch (type) {
    case ERRF_EXCEPTION_PREFETCH_ABORT: return "prefetch abort";
    case ERRF_EXCEPTION_DATA_ABORT:     return "data abort";
    case ERRF_EXCEPTION_UNDEFINED:      return "undefined instruction";
    case ERRF_EXCEPTION_VFP:            return "VFP";
    default:                            return "unknown";
    }
}

static void exc_handler(ERRF_ExceptionInfo *e, CpuRegisters *r) {
    dbg_log("[FATAL] ARM exception: %s (type %u)", exc_name(e->type), (unsigned)e->type);
    dbg_log("[FATAL] pc=%08lx lr=%08lx sp=%08lx cpsr=%08lx",
            (unsigned long)r->pc, (unsigned long)r->lr,
            (unsigned long)r->sp, (unsigned long)r->cpsr);
    dbg_log("[FATAL] far=%08lx fsr=%08lx fpexc=%08lx",
            (unsigned long)e->far, (unsigned long)e->fsr,
            (unsigned long)e->fpexc);
    for (int i = 0; i < 12; i += 4) {
        dbg_log("[FATAL] r%d=%08lx r%d=%08lx r%d=%08lx r%d=%08lx",
                i,     (unsigned long)r->r[i],
                i + 1, (unsigned long)r->r[i + 1],
                i + 2, (unsigned long)r->r[i + 2],
                i + 3, (unsigned long)r->r[i + 3]);
    }
    dbg_log("[FATAL] r12=%08lx", (unsigned long)r->r[12]);
    svcBreak(USERBREAK_PANIC);
    for (;;) svcSleepThread(1000000000LL);
}

void dbg_install_exception_handler(void) {
    threadOnException(exc_handler, s_exc_stack + sizeof s_exc_stack,
                      WRITE_DATA_TO_HANDLER_STACK);
}
