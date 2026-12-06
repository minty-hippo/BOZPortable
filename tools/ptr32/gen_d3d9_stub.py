# Generates minimal, original compile-check-only stand-ins for <windows.h>/<d3d9.h>.
# Not usable for linking; only lets clang -fsyntax-only -m64 reach engine code.
import re,os,glob,sys
root=os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..','src')
txt=''
for f in glob.glob(root+'/**/*.*',recursive=True):
    if f.endswith(('.cpp','.h','.c','.inl')):
        try: txt+=open(f,errors='ignore').read()+'\n'
        except: pass
ids=set(re.findall(r'\b_?D3D[A-Z0-9_]+\b',txt))
types={'D3DFORMAT':'_D3DFORMAT','D3DPOOL':'_D3DPOOL','D3DMULTISAMPLE_TYPE':'_D3DMULTISAMPLE_TYPE','D3DTEXTUREFILTERTYPE':'_D3DTEXTUREFILTERTYPE',
 'D3DDEVTYPE':'_D3DDEVTYPE','D3DCUBEMAP_FACES':'_D3DCUBEMAP_FACES','D3DRESOURCETYPE':'_D3DRESOURCETYPE','D3DSAMPLERSTATETYPE':'_D3DSAMPLERSTATETYPE',
 'D3DRENDERSTATETYPE':'_D3DRENDERSTATETYPE','D3DPRIMITIVETYPE':'_D3DPRIMITIVETYPE','D3DQUERYTYPE':'_D3DQUERYTYPE','D3DXIMAGE_FILEFORMAT':'_D3DXIMAGE_FILEFORMAT',
 'D3DTEXTURESTAGESTATETYPE':'_D3DTEXTURESTAGESTATETYPE','D3DBACKBUFFER_TYPE':'_D3DBACKBUFFER_TYPE','D3DSWAPEFFECT':'_D3DSWAPEFFECT','D3DDECLTYPE':'_D3DDECLTYPE','D3DTRANSFORMSTATETYPE':'_D3DTRANSFORMSTATETYPE'}
structs={
 '_D3DLOCKED_RECT':'INT Pitch; void* pBits;','_D3DLOCKED_BOX':'INT RowPitch; INT SlicePitch; void* pBits;',
 '_D3DSURFACE_DESC':'D3DFORMAT Format; D3DRESOURCETYPE Type; DWORD Usage; D3DPOOL Pool; D3DMULTISAMPLE_TYPE MultiSampleType; DWORD MultiSampleQuality; UINT Width; UINT Height;',
 '_D3DVOLUME_DESC':'D3DFORMAT Format; D3DRESOURCETYPE Type; DWORD Usage; D3DPOOL Pool; UINT Width; UINT Height; UINT Depth;',
 '_D3DPRESENT_PARAMETERS_':'UINT BackBufferWidth; UINT BackBufferHeight; D3DFORMAT BackBufferFormat; UINT BackBufferCount; D3DMULTISAMPLE_TYPE MultiSampleType; DWORD MultiSampleQuality; D3DSWAPEFFECT SwapEffect; HWND hDeviceWindow; BOOL Windowed; BOOL EnableAutoDepthStencil; D3DFORMAT AutoDepthStencilFormat; DWORD Flags; UINT FullScreen_RefreshRateInHz; UINT PresentationInterval;',
 '_D3DDISPLAYMODE':'UINT Width; UINT Height; UINT RefreshRate; D3DFORMAT Format;',
 '_D3DVIEWPORT9':'DWORD X; DWORD Y; DWORD Width; DWORD Height; float MinZ; float MaxZ;',
 '_D3DVERTEXELEMENT9':'WORD Stream; WORD Offset; BYTE Type; BYTE Method; BYTE Usage; BYTE UsageIndex;',
 '_D3DGAMMARAMP':'WORD red[256]; WORD green[256]; WORD blue[256];',
 '_D3DRECT':'LONG x1; LONG y1; LONG x2; LONG y2;',
 '_D3DTLVERTEX':'float sx,sy,sz,rhw; DWORD color,specular; float tu,tv;',
 '_D3DADAPTER_IDENTIFIER9':'char Driver[512]; char Description[512]; char DeviceName[32]; LARGE_INTEGER DriverVersion; DWORD VendorId; DWORD DeviceId; DWORD SubSysId; DWORD Revision; GUID DeviceIdentifier; DWORD WHQLLevel;',
 '_D3DCAPS9':'D3DDEVTYPE DeviceType; UINT AdapterOrdinal; DWORD Caps; DWORD Caps2; DWORD Caps3; DWORD PresentationIntervals; DWORD CursorCaps; DWORD DevCaps; DWORD PrimitiveMiscCaps; DWORD RasterCaps; DWORD ZCmpCaps; DWORD SrcBlendCaps; DWORD DestBlendCaps; DWORD AlphaCmpCaps; DWORD ShadeCaps; DWORD TextureCaps; DWORD TextureFilterCaps; DWORD CubeTextureFilterCaps; DWORD VolumeTextureFilterCaps; DWORD TextureAddressCaps; DWORD VolumeTextureAddressCaps; DWORD LineCaps; DWORD MaxTextureWidth, MaxTextureHeight; DWORD MaxVolumeExtent; DWORD MaxTextureRepeat; DWORD MaxTextureAspectRatio; DWORD MaxAnisotropy; float MaxVertexW; float GuardBandLeft,GuardBandTop,GuardBandRight,GuardBandBottom; float ExtentsAdjust; DWORD StencilCaps; DWORD FVFCaps; DWORD TextureOpCaps; DWORD MaxTextureBlendStages; DWORD MaxSimultaneousTextures; DWORD VertexProcessingCaps; DWORD MaxActiveLights; DWORD MaxUserClipPlanes; DWORD MaxVertexBlendMatrices; DWORD MaxVertexBlendMatrixIndex; float MaxPointSize; DWORD MaxPrimitiveCount; DWORD MaxVertexIndex; DWORD MaxStreams; DWORD MaxStreamStride; DWORD VertexShaderVersion; DWORD MaxVertexShaderConst; DWORD PixelShaderVersion; float PixelShader1xMaxValue; DWORD DevCaps2; float MaxNpatchTessellationLevel; DWORD Reserved5; UINT MasterAdapterOrdinal; UINT AdapterOrdinalInGroup; UINT NumberOfAdaptersInGroup; DWORD DeclTypes; DWORD NumSimultaneousRTs; DWORD StretchRectFilterCaps; DWORD VS20Caps[4]; DWORD PS20Caps[5]; DWORD VertexTextureFilterCaps; DWORD MaxVShaderInstructionsExecuted; DWORD MaxPShaderInstructionsExecuted; DWORD MaxVertexShader30InstructionSlots; DWORD MaxPixelShader30InstructionSlots;',
}
alias={'D3DLOCKED_RECT':'_D3DLOCKED_RECT','D3DLOCKED_BOX':'_D3DLOCKED_BOX','D3DSURFACE_DESC':'_D3DSURFACE_DESC','D3DVOLUME_DESC':'_D3DVOLUME_DESC',
 'D3DPRESENT_PARAMETERS':'_D3DPRESENT_PARAMETERS_','D3DDISPLAYMODE':'_D3DDISPLAYMODE','D3DVIEWPORT9':'_D3DVIEWPORT9','D3DVERTEXELEMENT9':'_D3DVERTEXELEMENT9',
 'D3DGAMMARAMP':'_D3DGAMMARAMP','D3DRECT':'_D3DRECT','D3DTLVERTEX':'_D3DTLVERTEX','D3DADAPTER_IDENTIFIER9':'_D3DADAPTER_IDENTIFIER9','D3DCAPS9':'_D3DCAPS9'}
methods=sorted(set(re.findall(r'->([A-Z][A-Za-z0-9]+)\(',txt)))
ifaces=['IUnknown','IDirect3D9','IDirect3DResource9','IDirect3DBaseTexture9','IDirect3DTexture9','IDirect3DCubeTexture9','IDirect3DVolumeTexture9','IDirect3DSurface9','IDirect3DVolume9',
 'IDirect3DVertexBuffer9','IDirect3DIndexBuffer9','IDirect3DDevice9','IDirect3DQuery9','IDirect3DSwapChain9','IDirect3DVertexDeclaration9','IDirect3DVertexShader9','IDirect3DPixelShader9','IDirect3DStateBlock9','ID3DXBuffer','ID3DXConstantTable']
out=['#pragma once','#include "windows.h"','#include <type_traits>','#include <portable/ptr32.h>','#define D3D_SDK_VERSION 32','#define D3DCOLOR_XRGB(r,g,b) ((DWORD)(((r)<<16)|((g)<<8)|(b)))',
     '#define D3DCOLOR_ARGB(a,r,g,b) ((DWORD)(((a)<<24)|((r)<<16)|((g)<<8)|(b)))','#define D3DDECL_END() {0xFF,0,17,0,0,0}','#define MAKEFOURCC(a,b,c,d) ((DWORD)(BYTE)(a)|((DWORD)(BYTE)(b)<<8)|((DWORD)(BYTE)(c)<<16)|((DWORD)(BYTE)(d)<<24))',
     'typedef DWORD D3DCOLOR;','typedef struct _D3DMATRIX { float m[4][4]; } D3DMATRIX;','typedef struct _D3DVECTOR { float x,y,z; } D3DVECTOR;']
# enum constants
consts=sorted(i for i in ids if i not in types and i not in types.values() and i not in structs and i not in alias and not i.startswith('_') and i not in ('D3DCOLOR','D3DCOLOR_XRGB','D3DDECL_END','D3D_SDK_VERSION','D3DX_PI','D3DXMATRIX','D3DXVECTOR2','D3DXVECTOR3','D3DXVECTOR4','D3DXSEMANTIC','D3DXSHADER_CONSTANTINFO','D3DXSHADER_CONSTANTTABLE','D3D9','D3DX9','D3D10','D3D11','D3D_OVERLOADS','D3DMATRIX','D3DVECTOR'))
for t,u in types.items():
    out.append(f'typedef enum {u} : int {{ {u}__FORCE = 0x7fffffff }} {t};')
out.append('enum : long { '+', '.join(f'{c} = {0x100+i}' for i,c in enumerate(consts))+' };')
for s,b in structs.items():
    out.append(f'typedef struct {s} {{ {b} }} {s[1:].rstrip("_")};' if False else f'struct {s} {{ {b} }};')
for a,s in alias.items(): out.append(f'typedef struct {s} {a};')
for i in ifaces: out.append(f'struct {i};')
# A real COM/D3D method never takes a Ptr32<T> * (its out-parameters are T **): reject those so the 64-bit
# compile check finds every Create*/Get* call that writes into a Ptr32 slot (needs bo1_pp(&slot)).
pre='template<class X> struct bo1_is_p32slot { static constexpr bool value = false; };\n#if BO1_PTR32\ntemplate<class X> struct bo1_is_p32slot<Ptr32<X> *> { static constexpr bool value = true; };\n#endif'
body=' '.join(f'template<class... A> requires (!(bo1_is_p32slot<std::remove_cvref_t<A>>::value || ...)) HRESULT {m}(A&&...);' for m in methods)
for i in ifaces:
    base=' : IUnknown' if i!='IUnknown' else ''
    if i=='IUnknown': out.append(pre)
    out.append(f'struct {i}{base} {{ {body if i=="IUnknown" else ""} }};')
for i in ifaces:
    if i.startswith('IDirect3D'):
        out.append(f'typedef {i} *LP{i[1:].upper()}, *P{i[1:].upper()};')
out.append('extern "C" IDirect3D9* Direct3DCreate9(UINT);')
open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'stub','d3d9.h'),'w').write('\n'.join(out)+'\n')
print(len(consts),'consts',len(methods),'methods')
