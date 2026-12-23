// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

#include <string>

namespace rs {

// 从 mod 根目录读配置（key=value），缺省即默认值。
void setRootPath(const std::string &root);
// 生命周期 id（注册 Mod Menu 用，必须与启动器的 mod id 一致）
void setModId(const std::string &id);
bool install();
void uninstall();

} // namespace rs
