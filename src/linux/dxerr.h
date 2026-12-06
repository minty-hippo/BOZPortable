#pragma once
extern "C" {
    const char* DXGetErrorStringA(long hr);
    const char* DXGetErrorDescriptionA(long hr);
}
#define DXGetErrorString      DXGetErrorStringA
#define DXGetErrorDescription DXGetErrorDescriptionA