// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// Mod Menu 文案的多语言（中文 / 英文）。
//
// 语言**跟随启动器**：启动器的应用语言会在进程里体现为 JVM 的默认 Locale，
// 所以启动时用 JNI 读一次 `java/util/Locale.getDefault().getLanguage()`：
//   zh* -> 中文；其它 -> 英文。
// 菜单文本是注册时一次性下发的，运行期不热更新（换语言后重启游戏/启动器生效）。
//
// 这套实现与 AutoAim / 碰撞箱测试 里的 Language.{hpp,cpp} 是同一套（已在真机验证），
// 这里只是换成本模组的命名空间，不重复发明。

#include <string>
#include <string_view>

namespace rs::i18n {

enum class Language : int {
    Chinese = 0,
    English = 1,
};

// 用 ModContext::javaVm() 传入；只读一次 Locale，失败就保持默认（中文）。
void detect(void *javaVm);

Language current();
inline bool chinese() { return current() == Language::Chinese; }

inline std::string_view tr(std::string_view zh, std::string_view en) {
    return chinese() ? zh : en;
}

// 菜单注册的字段是 std::string，需要一份拷贝。
inline std::string trs(std::string_view zh, std::string_view en) {
    return std::string(tr(zh, en));
}

} // namespace rs::i18n
