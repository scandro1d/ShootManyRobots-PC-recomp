// SMR shim: declaration-only stand-in for DXC's dxilconv interface.
//
// Xenia uses dxilconv.dll only to disassemble translated shaders for debugging
// (cvar d3d12_dxbc_disasm_dxilconv, off by default). The GUIDs below are deliberate
// placeholders, so creating the converter always fails and that debug path stays off;
// rendering never depends on it.
#pragma once
#include <unknwn.h>

struct __declspec(uuid("00000000-0000-0000-0000-00000000534D")) IDxbcConverter : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE Convert(LPCVOID pDxbc, UINT32 DxbcSize, LPCWSTR pExtraOptions,
                                            LPVOID* ppDxil, UINT32* pDxilSize, LPWSTR* ppDiag) = 0;
};

static const CLSID CLSID_DxbcConverter = {0x00000000, 0x0000, 0x0000, {0, 0, 0, 0, 0, 0, 0x53, 0x4D}};
