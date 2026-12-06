#pragma once
// Minimal LLP64-sized Win32 base types for compile-checking only (not for linking).
#include <stdint.h>
#include <stddef.h>
typedef uint8_t BYTE, UCHAR, *PBYTE, *LPBYTE; typedef uint16_t WORD, USHORT, *PWORD; typedef uint32_t DWORD, UINT, ULONG, *PDWORD, *LPDWORD, *PUINT;
typedef int32_t INT, LONG, BOOL, *PLONG, *LPLONG, *PBOOL, *LPBOOL; typedef int16_t SHORT; typedef char CHAR; typedef wchar_t WCHAR;
typedef int64_t LONGLONG; typedef uint64_t ULONGLONG; typedef float FLOAT; typedef void VOID, *PVOID, *LPVOID; typedef const void* LPCVOID;
typedef char *LPSTR, *PSTR; typedef const char *LPCSTR, *PCSTR; typedef wchar_t *LPWSTR; typedef const wchar_t *LPCWSTR;
typedef intptr_t INT_PTR, LONG_PTR; typedef uintptr_t UINT_PTR, ULONG_PTR, SIZE_T; typedef LONG HRESULT;
typedef void* HANDLE; typedef HANDLE HWND, HMONITOR, HDC, HINSTANCE, HMODULE, HKEY, HICON, HCURSOR, HBRUSH, HMENU, HGDIOBJ, HBITMAP, HRGN, HPALETTE;
typedef struct tagRECT { LONG left, top, right, bottom; } RECT, *LPRECT, *PRECT;
typedef struct tagPOINT { LONG x, y; } POINT, *LPPOINT;
typedef struct tagSIZE { LONG cx, cy; } SIZE;
typedef union _ULARGE_INTEGER { struct { DWORD LowPart; DWORD HighPart; }; ULONGLONG QuadPart; } ULARGE_INTEGER;
typedef struct _GUID { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID, IID, CLSID;
typedef const GUID& REFGUID; typedef const IID& REFIID;
typedef struct _RGNDATA { char d[1]; } RGNDATA;
typedef struct _PALETTEENTRY { BYTE peRed, peGreen, peBlue, peFlags; } PALETTEENTRY;
#define TRUE 1
#define FALSE 0
#define S_OK ((HRESULT)0)
#define S_FALSE ((HRESULT)1)
#define E_FAIL ((HRESULT)0x80004005L)
#define E_OUTOFMEMORY ((HRESULT)0x8007000EL)
#define E_INVALIDARG ((HRESULT)0x80070057L)
#define SUCCEEDED(h) (((HRESULT)(h)) >= 0)
#define FAILED(h) (((HRESULT)(h)) < 0)
#define WINAPI
#define CALLBACK
#define APIENTRY
#define STDMETHODCALLTYPE
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define MAKE_HRESULT(s,f,c) ((HRESULT)(((unsigned long)(s)<<31)|((unsigned long)(f)<<16)|((unsigned long)(c))))
#define LOWORD(l) ((WORD)(((DWORD_PTR)(l)) & 0xffff))
#define HIWORD(l) ((WORD)((((DWORD_PTR)(l)) >> 16) & 0xffff))
typedef uintptr_t DWORD_PTR;
#define _DWORD_PTR_DEFINED
typedef union { struct { DWORD LowPart; LONG HighPart; }; LONGLONG QuadPart; } LARGE_INTEGER, *PLARGE_INTEGER;
typedef struct _MEMORYSTATUS { DWORD dwLength, dwMemoryLoad; SIZE_T dwTotalPhys, dwAvailPhys, dwTotalPageFile, dwAvailPageFile, dwTotalVirtual, dwAvailVirtual; } MEMORYSTATUS;
