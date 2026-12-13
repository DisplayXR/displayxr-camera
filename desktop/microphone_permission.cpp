// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Windows and Linux: may this app hear the microphone? (macOS:
 *         microphone_permission.mm)
 *
 * Windows never asks for a desktop program: Settings > Privacy & security >
 * Microphone has a switch for the computer, one for the user and one for all
 * desktop apps. Opening the device fails when one is off; reading the switches
 * first gives the reason instead of "could not be opened".
 */

#include "microphone_sdl.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cwchar>
#endif

namespace dxrcam {

#if defined(_WIN32)
namespace {
bool
switched_off(HKEY root, const wchar_t *key)
{
	wchar_t v[16] = {};
	DWORD size = sizeof(v);
	return RegGetValueW(root, key, L"Value", RRF_RT_REG_SZ, nullptr, v, &size) == ERROR_SUCCESS &&
	       _wcsicmp(v, L"Deny") == 0;
}
} // namespace
#endif

MicPermission
system_mic_permission()
{
#if defined(_WIN32)
#define DXRCAM_MIC_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\microphone"
	if (switched_off(HKEY_LOCAL_MACHINE, DXRCAM_MIC_KEY) || switched_off(HKEY_CURRENT_USER, DXRCAM_MIC_KEY) ||
	    switched_off(HKEY_CURRENT_USER, DXRCAM_MIC_KEY L"\\NonPackaged")) {
		return MicPermission::Denied;
	}
#undef DXRCAM_MIC_KEY
#endif
	return MicPermission::Granted;
}

void
ask_system_mic_permission()
{
}

} // namespace dxrcam
