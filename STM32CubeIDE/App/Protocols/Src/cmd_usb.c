/* cmd_usb.c */
#include "cmd_usb.h"
#include "super_cycle.h"
#include "measure_fsm.h"
#include <stdio.h>

void CmdUsb_RK(Proto_Port_t port, const char *args)
{
    uint16_t    len = 0U;
    const char *p;
    (void)args;

    /* Ответ собран после последнего измерения: ни форматирования,
       ни обращения к АЦП в момент запроса. Одна посылка всего буфера. */
    p = SuperCycle_GetRawCache(&len);
    if ((len == 0U) || (p == NULL)) {
        Proto_Printf(port, "[M] no data builds=%lu start=%lu done=%lu act=%u ovr=%lu\r\n",
                     (unsigned long)SuperCycle_GetCacheBuilds(),
                     (unsigned long)SuperCycle_GetCycleCount(),
                     (unsigned long)MeasureFSM_GetCycleCount(),
                     (unsigned)MeasureFSM_IsActive(),
                     (unsigned long)MeasureFSM_GetOverrunCount());
    } else {
        Proto_SendBuf(port, (const uint8_t *)p, len);
    }
}

