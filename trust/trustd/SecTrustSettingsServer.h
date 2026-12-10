// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: APSL-2.0

#pragma once

#include <CoreFoundation/CoreFoundation.h>
#include <Security/SecBase.h>
#include <sys/types.h>

OSStatus SecTrustSettingsCopyData(uid_t uid, uint32_t domain, CFDataRef *settings);
OSStatus SecTrustSettingsStoreData(uid_t uid, uint32_t domain, CFDataRef authorization, CFDataRef settings);
