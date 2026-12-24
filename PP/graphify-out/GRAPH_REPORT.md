# Graph Report - PP  (2026-12-24)

## Corpus Check
- cluster-only mode — file stats not available

## Summary
- 31 nodes · 69 edges · 5 communities (3 shown, 2 thin omitted)
- Extraction: 97% EXTRACTED · 3% INFERRED · 0% AMBIGUOUS · INFERRED: 2 edges (avg confidence: 0.85)
- Token cost: 0 input · 0 output

## Graph Freshness
- Built from commit: `3995d79b`
- Run `git rev-parse HEAD` and compare to check if the graph is stale.
- Run `graphify update .` after code changes (no API cost).

## Community Hubs (Navigation)
- AD7799_Device_t
- measure_fsm.c
- ad7799.c
- AD7799_MeasureChannel
- AD7799_WriteMode

## God Nodes (most connected - your core abstractions)
1. `AD7799_SelectCS()` - 15 edges
2. `AD7799_MeasureChannel()` - 8 edges
3. `AD7799_WriteMode()` - 5 edges
4. `AD7799_ReadID()` - 4 edges
5. `AD7799_ReadConfig()` - 4 edges
6. `AD7799_ReadData()` - 4 edges
7. `AD7799_WaitRDY()` - 4 edges
8. `AD7799_WriteConfig()` - 4 edges
9. `AD7799_Init()` - 4 edges
10. `AD7799_Reset()` - 4 edges

## Surprising Connections (you probably didn't know these)
- `MeasureFSM_Task()` --calls--> `AD7799_MeasureChannel()`  [INFERRED]
  Диагностика АЦП/measure_fsm.c → Диагностика АЦП/ad7799.c
- `MeasureFSM_Init()` --calls--> `AD7799_Init()`  [INFERRED]
  Диагностика АЦП/measure_fsm.c → Диагностика АЦП/ad7799.c

## Import Cycles
- None detected.

## Communities (5 total, 2 thin omitted)

### Community 0 - "AD7799_Device_t"
Cohesion: 0.46
Nodes (7): AD7799_ReadFullScale(), AD7799_ReadIO(), AD7799_ReadMode(), AD7799_ReadOffset(), AD7799_ReadStatus(), AD7799_SelectCS(), AD7799_SetIdleMode()

### Community 3 - "AD7799_MeasureChannel"
Cohesion: 0.40
Nodes (5): AD7799_MeasureChannel(), AD7799_ReadConfig(), AD7799_ReadData(), AD7799_WaitRDY(), AD7799_WriteConfig()

### Community 4 - "AD7799_WriteMode"
Cohesion: 0.50
Nodes (4): AD7799_Init(), AD7799_Reset(), AD7799_WriteMode(), MeasureFSM_Init()

## Knowledge Gaps
- **2 thin communities (<3 nodes) omitted from report** — run `graphify query` to explore isolated nodes.

## Suggested Questions
_Questions this graph is uniquely positioned to answer:_

- **Why does `AD7799_SelectCS()` connect `AD7799_Device_t` to `ad7799.c`, `AD7799_MeasureChannel`, `AD7799_WriteMode`?**
  _High betweenness centrality (0.059) - this node is a cross-community bridge._
- **Why does `AD7799_MeasureChannel()` connect `AD7799_MeasureChannel` to `AD7799_Device_t`, `measure_fsm.c`, `ad7799.c`, `AD7799_WriteMode`?**
  _High betweenness centrality (0.043) - this node is a cross-community bridge._