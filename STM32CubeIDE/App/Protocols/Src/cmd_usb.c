/* cmd_usb.c */
#include "cmd_usb.h"
#include "super_cycle.h"
#include "measure_fsm.h"
#include "weight_math.h"
#include "config_store.h"
#include "lsm303.h"

#include <stddef.h>

static const char s_help_text[] =
    "HELP - this list\r\n"
    "RK / RK0 - raw measurement blocks [M0] + [M1]\r\n"
    "RK1 - calculated block [C]\r\n"
    "RK2 - calibration block [K]\r\n"
    "RK3 - heating block [H]\r\n"
    "TARE - save current weight as tare (EEPROM)\r\n"
    "ACC - read accelerometer (LSM303DLHC 0x19)\r\n"
    "TILT - accelerometer tilt flag/angle\r\n"
    "COMPASS - read magnetometer (LSM303DLHC 0x1E)\r\n"
    "RS-485 ASCII: M E MCRC ECRC RPT R W S I\r\n"
    "SDI-12: a! aI! aAb! aM! aMC! aC! aCC! aD0!..aD2! aO*\r\n";

void CmdUsb_Help(Proto_Port_t port, const char *args)
{
    (void)args;
    Proto_SendBuf(port, (const uint8_t *)s_help_text,
                  (uint16_t)(sizeof(s_help_text) - 1U));
}

static void CmdUsb_RKSendBlock(Proto_Port_t port, uint8_t block)
{
    uint16_t    len = 0U;
    const char *p = SuperCycle_GetRawBlock(block, &len);

    if ((p != NULL) && (len > 0U)) {
        Proto_SendBuf(port, (const uint8_t *)p, len);
    }
}

static void CmdUsb_RKNoData(Proto_Port_t port)
{
    Proto_Printf(port,
        "[E];no_data;builds=%lu;start=%lu;done=%lu;act=%u;ovr=%lu;\r\n",
        (unsigned long)SuperCycle_GetCacheBuilds(),
        (unsigned long)SuperCycle_GetCycleCount(),
        (unsigned long)MeasureFSM_GetCycleCount(),
        (unsigned)MeasureFSM_IsActive(),
        (unsigned long)MeasureFSM_GetOverrunCount());
}

void CmdUsb_RK0(Proto_Port_t port, const char *args)
{
    uint16_t len = 0U;
    (void)args;

    if ((SuperCycle_GetRawBlock(0U, &len) == NULL) || (len == 0U)) {
        CmdUsb_RKNoData(port);
        return;
    }
    CmdUsb_RKSendBlock(port, 0U);
    CmdUsb_RKSendBlock(port, 1U);
}

void CmdUsb_RK1(Proto_Port_t port, const char *args)
{
    uint16_t len = 0U;
    (void)args;

    if ((SuperCycle_GetRawBlock(2U, &len) == NULL) || (len == 0U)) {
        CmdUsb_RKNoData(port);
        return;
    }
    CmdUsb_RKSendBlock(port, 2U);
}

void CmdUsb_RK2(Proto_Port_t port, const char *args)
{
    uint16_t len = 0U;
    (void)args;

    if ((SuperCycle_GetRawBlock(3U, &len) == NULL) || (len == 0U)) {
        CmdUsb_RKNoData(port);
        return;
    }
    CmdUsb_RKSendBlock(port, 3U);
}

void CmdUsb_RK3(Proto_Port_t port, const char *args)
{
    uint16_t len = 0U;
    (void)args;

    if ((SuperCycle_GetRawBlock(4U, &len) == NULL) || (len == 0U)) {
        CmdUsb_RKNoData(port);
        return;
    }
    CmdUsb_RKSendBlock(port, 4U);
}

void CmdUsb_RK(Proto_Port_t port, const char *args)
{
    CmdUsb_RK0(port, args);
}

void CmdUsb_Tare(Proto_Port_t port, const char *args)
{
    const WeightState_t *w = Weight_Get();
    int32_t tare;
    uint8_t ok;
    (void)args;

    if (w == NULL) {
        Proto_SendLine(port, "[E] tare failed");
        return;
    }
    tare = w->w_avg_g;
    ok = Config_SetTare(tare);
    Weight_Init();
    if (ok == 0U) {
        Proto_Printf(port, "[W] tare_g=%ld saved=0\r\n", (long)tare);
        return;
    }
    Proto_Printf(port, "[T] tare_g=%ld\r\n", (long)tare);
}

void CmdUsb_Acc(Proto_Port_t port, const char *args)
{
    const AccelData_t *a;
    (void)args;
    (void)Accel_Read();
    a = Accel_Get();
    Proto_Printf(port, "[ACC];valid=%u;ax=%d;ay=%d;az=%d;tilt=%ld;flag=%u;dbg=0x%02X;sr=%04lX;c1=%02X;c4=%02X;\r\n",
        (unsigned)a->valid, (int)a->ax_mg, (int)a->ay_mg, (int)a->az_mg,
        (long)a->tilt_mdeg, (unsigned)a->tilt_flag,
        (unsigned)a->dbg_step, (unsigned long)a->dbg_sr1,
        (unsigned)a->dbg_ctrl1, (unsigned)a->dbg_ctrl4);
}

void CmdUsb_Tilt(Proto_Port_t port, const char *args)
{
    (void)args;
    (void)Accel_Read();
    Proto_Printf(port, "[TILT];flag=%u;angle_mdeg=%ld;valid=%u;\r\n",
        (unsigned)Accel_GetTiltFlag(), (long)Accel_Get()->tilt_mdeg,
        (unsigned)Accel_Get()->valid);
}

void CmdUsb_Mag(Proto_Port_t port, const char *args)
{
    const MagData_t *m;
    (void)args;
    (void)Mag_Read();
    m = Mag_Get();
    Proto_Printf(port, "[CMP];ok=%u;x=%d;y=%d;z=%d;id=%02X%02X%02X;dbg=0x%02X;\r\n",
        (unsigned)m->ok, (int)m->x, (int)m->y, (int)m->z,
        (unsigned)m->id[0], (unsigned)m->id[1], (unsigned)m->id[2],
        (unsigned)m->dbg_step);
}
