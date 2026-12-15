/* cmd_usb.h */
#ifndef CMD_USB_H
#define CMD_USB_H
#include "proto_parser.h"
/* RK — выдача сырых кодов последнего завершённого цикла + расчётный блок. */
void CmdUsb_RK(Proto_Port_t port, const char *args);
#endif
