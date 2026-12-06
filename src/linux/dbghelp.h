#pragma once
#include "compat.h"

typedef struct _SYMBOL_INFO {
    uint32_t SizeOfStruct;
    uint32_t TypeIndex;
    uint64_t Reserved[2];
    uint32_t Index;
    uint32_t Size;
    uint64_t ModBase;
    uint32_t Flags;
    uint64_t Value;
    uint64_t Address;
    uint32_t Register;
    uint32_t Scope;
    uint32_t Tag;
    uint32_t NameLen;
    uint32_t MaxNameLen;
    char     Name[1];
} SYMBOL_INFO, *PSYMBOL_INFO;

inline int SymInitialize(HANDLE hProcess, const char* UserSearchPath, int fInvadeProcess) {
    (void)hProcess; (void)UserSearchPath; (void)fInvadeProcess; return 0;
}
inline int SymFromAddr(HANDLE hProcess, uint64_t Address, uint64_t* Displacement, PSYMBOL_INFO Symbol) {
    (void)hProcess; (void)Address; (void)Displacement; (void)Symbol; return 0;
}
