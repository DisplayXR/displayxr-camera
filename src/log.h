// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Logging. WARN for one-off lifecycle events, INFO for throttled
 *         diagnostics, never a per-frame WARN (CLAUDE.md).
 */
#pragma once

#ifdef __ANDROID__
#include <android/log.h>
#define DXRCAM_TAG "displayxr_camera"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, DXRCAM_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, DXRCAM_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, DXRCAM_TAG, __VA_ARGS__)
#else
#include <cstdio>
#define LOGI(...) (std::fprintf(stderr, "I " __VA_ARGS__), std::fputc('\n', stderr))
#define LOGW(...) (std::fprintf(stderr, "W " __VA_ARGS__), std::fputc('\n', stderr))
#define LOGE(...) (std::fprintf(stderr, "E " __VA_ARGS__), std::fputc('\n', stderr))
#endif
