/* cmd_usb.h */
#ifndef CMD_USB_H
#define CMD_USB_H
#include "proto_parser.h"
/* Диагностика RK0..RK3 (USB): раздельные блоки последнего цикла. */
void CmdUsb_RK(Proto_Port_t port, const char *args);   /* алиас RK0 */
void CmdUsb_RK0(Proto_Port_t port, const char *args);  /* [M0]+[M1] */
void CmdUsb_RK1(Proto_Port_t port, const char *args);  /* [C] */
void CmdUsb_RK2(Proto_Port_t port, const char *args);  /* [K] */
void CmdUsb_RK3(Proto_Port_t port, const char *args);  /* [H] */
/* TARE — запомнить текущий вес как тару (целые граммы) и сохранить в EEPROM. */
void CmdUsb_Tare(Proto_Port_t port, const char *args);
/* ACC — данные акселерометра и флаг наклона. */
void CmdUsb_Acc(Proto_Port_t port, const char *args);
/* TILT — только флаг наклона. */
void CmdUsb_Tilt(Proto_Port_t port, const char *args);
/* COMPASS — данные магнетометра LSM303DLHC (диагностика). */
void CmdUsb_Mag(Proto_Port_t port, const char *args);
/* HELP — краткий список доступных команд (на английском). */
void CmdUsb_Help(Proto_Port_t port, const char *args);
#endif
