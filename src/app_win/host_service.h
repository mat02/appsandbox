#ifndef HOST_SERVICE_H
#define HOST_SERVICE_H

#include <windows.h>

/* Return TRUE when the process was launched for service management and the
   result should be returned from wWinMain. Supports --service,
   --install-service, and --uninstall-service. */
BOOL asb_host_service_dispatch(int *result);

#endif /* HOST_SERVICE_H */
