// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

// 自动补货 / 自动图腾的 preloader 生命周期入口。
// PL_REGISTER_MOD 导出的 PLGetModRegistration 是本 mod 唯一的导出符号。

#include <pl/Mod.hpp>

#include "Bot.hpp"
#include "Language.hpp"

namespace {

class AutoRestockMod {
public:
    static AutoRestockMod &instance() {
        static AutoRestockMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext &context) {
        // 语言跟随启动器：读一次 JVM 默认 Locale（菜单文案注册时要定下来）
        rs::i18n::detect(context.javaVm());
        rs::setModId(context.id());
        rs::setRootPath(context.modRootPath().string());
        return true;
    }
    bool enable(pl::mod::ModContext &) { return rs::install(); }
    bool disable(pl::mod::ModContext &) {
        rs::uninstall();
        return true;
    }
    bool unload(pl::mod::ModContext &) { return true; }
};

} // namespace

PL_REGISTER_MOD(AutoRestockMod, AutoRestockMod::instance())
