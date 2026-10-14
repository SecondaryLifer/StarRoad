/* Debug logging + fault reporting for the 3DS frontend.
 *
 * dbg_log() goes to svcOutputDebugString: visible in Azahar's log
 * (Debug.Emulated category, see tools/azahar/run.sh) and in a GDB/Luma
 * debugger on hardware. Cheap no-op-ish on retail when nobody listens.
 */
#ifndef SMRPG_PLATFORM_DBG_H
#define SMRPG_PLATFORM_DBG_H

void dbg_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Install an ARM exception handler on the calling thread that logs the
 * fault (type, PC, LR, SP, FAR, FSR, r0-r12) via dbg_log and then raises
 * svcBreak(USERBREAK_PANIC) so the OS / Luma error screen still appears. */
void dbg_install_exception_handler(void);

#endif
