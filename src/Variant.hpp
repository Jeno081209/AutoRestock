// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 发行分支开关（由 build.sh --variant 指定）。
//
// 两条分支都**保留**热键栏补货与副手补货；唯一差异是**图腾能不能作为副手候选**：
//   nototem      : 去掉图腾补货这个选项——副手仍可放盾牌/烟花/箭/食物/自定义，只是永不放图腾。
//   unrestricted : 完全没有限制——图腾也在候选里（默认 shield,totem）。
//
// 两条分支都**不做服务器门控**（世界类型只留在日志/自检里）。
//
#if defined(AR_VARIANT_UNRESTRICTED)
inline constexpr bool kAllowTotemRefill = true;
inline constexpr const char *kVariant = "unrestricted";
#else
inline constexpr bool kAllowTotemRefill = false;
inline constexpr const char *kVariant = "nototem";
#endif
