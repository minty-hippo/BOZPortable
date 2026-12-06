#pragma once

#include <cstdint>
#include <string>

// Translates D3D9 Shader Model 1.x/2.x/3.0 bytecode (DWORD token stream) into Vulkan GLSL 450 source.
bool R_Vk_TranslateSM3ToGLSL(const uint32_t *bytecode, std::string &outGlsl, bool &outIsPixelShader);
