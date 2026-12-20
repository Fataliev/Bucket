#ifndef PROTO_SDI12_H
#define PROTO_SDI12_H

#include <stdint.h>
#include "proto_parser.h"

/* SDI-12 (протокол Pluvio2, глава 6 руководства):
   - основные команды a!, aI!, aAb!, ?!, aM!/aM1!, aMC!/aMC1!, aC!/aC1!,
     aCC!/aCC1!, aD0!/aD1!/aD2!/aD01!;
   - расширенные команды aOOV!, aOUT!, aOUI!, aOCI!, aOSI!, aOCH*,
     aOCL!, aOCM!, aOCR!, aOMR!.
   Строки приходят с завершающим '!'. Возврат 1 — строка обработана
   (в т.ч. молча проигнорирована как SDI-12), 0 — не SDI-12 команда. */
void     Proto_Sdi12_Init(void);
uint8_t  Proto_Sdi12_Handle(Proto_Port_t port, const char *line);

/* Версия встроенного ПО для aOOV!/ASCII I (совпадает с протоколом ASCII). */
#define PROTO_SDI12_VERSION  "V1.00.00"

#endif /* PROTO_SDI12_H */
