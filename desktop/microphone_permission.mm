// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  macOS: may this app hear the microphone? Without the permission the
 *         system delivers silence and no error, so it has to be asked for.
 *         The question shows NSMicrophoneUsageDescription (macos/Info.plist).
 */

#include "microphone_sdl.h"

#import <AVFoundation/AVFoundation.h>

namespace dxrcam {

MicPermission
system_mic_permission()
{
	switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
	case AVAuthorizationStatusAuthorized: return MicPermission::Granted;
	case AVAuthorizationStatusNotDetermined: return MicPermission::NotAsked;
	default: return MicPermission::Denied;
	}
}

void
ask_system_mic_permission()
{
	[AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
	                         completionHandler:^(BOOL){
	                             // the status is polled
	                         }];
}

} // namespace dxrcam
