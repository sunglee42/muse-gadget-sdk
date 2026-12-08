// SPDX-License-Identifier: Apache-2.0
#pragma once

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#if CONFIG_MUSE_RLCD42_EXTRA
#define VOICE_PROMPT(en, zh_tw) zh_tw
#else
#define VOICE_PROMPT(en, zh_tw) en
#endif
