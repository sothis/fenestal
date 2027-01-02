/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The entries of Direct3D 12 and DXGI the library calls itself, opened at
 * run time and out of System32 alone, under the names their headers give
 * them. In a program's import table the two are looked for in the program's
 * own folder first, and a program is run from a folder of downloads as often
 * as from its own, which any page can put a file in. Everything after these
 * five is COM's, through what they return.
 *
 * Both stay on the link line for a caller's own scene, which serialises its
 * root signatures by d3d12.dll's entry; an import library nothing is taken
 * from adds no import.
 *
 * Included after the two headers. Inline, and asked afresh at each call:
 * there are a handful a device, and a library already open costs a lookup.
 */

#ifndef FNL_D3D12_DYN_H
#define FNL_D3D12_DYN_H

#include "core/dynlib.h"

static inline FnlLibFn d3d_entry(const char *dll, const char *name)
{
	const char *const names[] = { dll, NULL };
	void *lib = fnl_lib_open_system(names, NULL, 0);
	return lib ? fnl_lib_sym(lib, name) : NULL;
}

#define D3D_NO_ENTRY HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND)

static inline HRESULT d3d_CreateDXGIFactory1(REFIID iid, void **out)
{
	typedef HRESULT(WINAPI * Fn)(REFIID, void **);
	Fn fn = (Fn)d3d_entry("dxgi.dll", "CreateDXGIFactory1");
	return fn ? fn(iid, out) : D3D_NO_ENTRY;
}

static inline HRESULT d3d_CreateDXGIFactory2(UINT flags, REFIID iid,
											 void **out)
{
	typedef HRESULT(WINAPI * Fn)(UINT, REFIID, void **);
	Fn fn = (Fn)d3d_entry("dxgi.dll", "CreateDXGIFactory2");
	return fn ? fn(flags, iid, out) : D3D_NO_ENTRY;
}

static inline HRESULT d3d_D3D12CreateDevice(IUnknown *adapter,
											D3D_FEATURE_LEVEL level,
											REFIID iid, void **out)
{
	PFN_D3D12_CREATE_DEVICE fn = (PFN_D3D12_CREATE_DEVICE)d3d_entry(
		"d3d12.dll", "D3D12CreateDevice");
	return fn ? fn(adapter, level, iid, out) : D3D_NO_ENTRY;
}

static inline HRESULT d3d_D3D12GetDebugInterface(REFIID iid, void **out)
{
	PFN_D3D12_GET_DEBUG_INTERFACE fn =
		(PFN_D3D12_GET_DEBUG_INTERFACE)d3d_entry("d3d12.dll",
												 "D3D12GetDebugInterface");
	return fn ? fn(iid, out) : D3D_NO_ENTRY;
}

static inline HRESULT d3d_D3D12SerializeRootSignature(
	const D3D12_ROOT_SIGNATURE_DESC *d, D3D_ROOT_SIGNATURE_VERSION v,
	ID3DBlob **blob, ID3DBlob **err)
{
	PFN_D3D12_SERIALIZE_ROOT_SIGNATURE fn =
		(PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)d3d_entry(
			"d3d12.dll", "D3D12SerializeRootSignature");
	return fn ? fn(d, v, blob, err) : D3D_NO_ENTRY;
}

#define CreateDXGIFactory1 d3d_CreateDXGIFactory1
#define CreateDXGIFactory2 d3d_CreateDXGIFactory2
#define D3D12CreateDevice d3d_D3D12CreateDevice
#define D3D12GetDebugInterface d3d_D3D12GetDebugInterface
#define D3D12SerializeRootSignature d3d_D3D12SerializeRootSignature

#endif /* FNL_D3D12_DYN_H */
