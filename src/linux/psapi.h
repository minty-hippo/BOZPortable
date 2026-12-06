#pragma once
#include "compat.h"

typedef struct _PROCESS_MEMORY_COUNTERS {
    uint32_t cb;
    uint32_t PageFaultCount;
    size_t   PeakWorkingSetSize;
    size_t   WorkingSetSize;
    size_t   QuotaPeakPagedPoolUsage;
    size_t   QuotaPagedPoolUsage;
    size_t   QuotaPeakNonPagedPoolUsage;
    size_t   QuotaNonPagedPoolUsage;
    size_t   PagefileUsage;
    size_t   PeakPagefileUsage;
    size_t   PrivateUsage;
} PROCESS_MEMORY_COUNTERS, *PPROCESS_MEMORY_COUNTERS;
typedef PROCESS_MEMORY_COUNTERS PROCESS_MEMORY_COUNTERS_EX;

inline int GetProcessMemoryInfo(HANDLE Process, PPROCESS_MEMORY_COUNTERS ppsmemCounters, uint32_t cb) {
    (void)Process; (void)cb;
    if (ppsmemCounters) memset(ppsmemCounters, 0, sizeof(*ppsmemCounters));
    return 1;
}
#define K32GetProcessMemoryInfo GetProcessMemoryInfo
