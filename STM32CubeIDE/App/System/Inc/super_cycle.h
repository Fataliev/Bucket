#ifndef SUPER_CYCLE_H
#define SUPER_CYCLE_H

#include <stdint.h>

void     SuperCycle_Init(void);
void     SuperCycle_Run(void);              /* один проход, никогда не блокирует */

uint32_t SuperCycle_GetCycleCount(void);    /* сколько прошло 6-с циклов        */
uint32_t SuperCycle_GetMaxLoopUs(void);     /* худшая длительность прохода, мкс */
void     SuperCycle_PrintRaw(void);         /* печать сырых кодов в USB (отладка) */
void        SuperCycle_BuildRawCache(void); /* пересборка готового ответа */
const char *SuperCycle_GetRawCache(uint16_t *len); /* буфер + длина, статический */
/* Блоки диагностики: 0=[M0], 1=[M1], 2=[C], 3=[K], 4=[H]. */
const char *SuperCycle_GetRawBlock(uint8_t block, uint16_t *len);
uint32_t    SuperCycle_GetCacheBuilds(void);       /* диагностика: число сборок */

#endif /* SUPER_CYCLE_H */
