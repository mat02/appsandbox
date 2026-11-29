#ifndef VM_LIFECYCLE_H
#define VM_LIFECYCLE_H

#include <windows.h>

typedef void (*AsbLifecycleLogFn)(const wchar_t *message);

/* Start the one-shot host-start lifecycle pass. VMs marked AutoStart=1 are
   started in AutoStartOrder order; the delay is applied after the previous
   start attempt. This function is asynchronous. */
void asb_lifecycle_set_logger(AsbLifecycleLogFn fn);
void asb_lifecycle_start(void);

/* Cancel a pending lifecycle pass and wait briefly for its worker. */
void asb_lifecycle_stop(void);

/* TRUE while the lifecycle worker is running. */
BOOL asb_lifecycle_active(void);

/* Ask every running VM to shut down, wait up to timeout_ms in total, then
   force-stop anything that ignored the request. Safe to call when no VMs
   are running. */
void asb_shutdown_all_gracefully(DWORD timeout_ms);

#endif /* VM_LIFECYCLE_H */
