// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Sig.hpp"

#include <array>
#include <atomic>
#include <string>
#include <vector>

#include <pl/memory/Signature.hpp>

namespace rs::sig {
namespace {

struct Entry {
    Id id;
    const char *pattern;
};

// Minecraft 26.70 (arm64) 专用替代表。
//
// 26.70 的构建指纹：RTTI 被完全剥离（vtable[-1]=0），且 4 条函数在本构建里
// 发生了会让旧模式误判或失配的变化：
//   · DestroyInventoryAction：旧模式在 26.70 上唯一命中 0xef6c36c，而那个函数
//     既没有调用者、语义也不同（真正的函数是 0x80590bc）——所以不能"旧模式优先、
//     失配再用新模式"，必须整表按构建切换。
//   · UpdateTransactions / CopyItemStackBase / ItemStackFromBlock：旧模式在 26.70
//     上 MISSING（函数序言/指令有改动）。
// 这四条新模式已在本机 lib/26.70/libminecraftpe.so 上验证唯一命中，
// 并且在 26.62 / 26.66 上 0 命中（不会与旧表混淆）。
constexpr std::array<Entry, 4> kAlt2670{{
    {Id::UpdateTransactions,
     "FD 7B BD A9 FC 57 01 A9 F4 4F 02 A9 FD 03 00 91 FF 83 0A D1 55 D0 3B D5 F3 03 00 AA 00 C0 27 91 A8 16 40 F9 A8 83 1F F8 ?? ?? ?? ?? 08 00 40 F9 ?? ?? ?? ?? F4 03 00 AA E0 03 13 AA ?? ?? ?? ?? 08 00 40 F9 08 F9 44 F9 00 01 3F D6 ?? ?? ?? ??"},
    {Id::DestroyInventoryAction,
     "FF 43 01 D1 FD 7B 01 A9 F8 5F 02 A9 F6 57 03 A9 F4 4F 04 A9 FD 43 00 91 55 D0 3B D5 F3 03 00 AA ?? ?? ?? ?? F7 02 2B 91 A8 16 40 F9 ?? ?? ?? ?? D6 62 3A 91 E8 07 00 F9 08 D8 41 B9 17 A4 00 F9 1F 05 00 31 ?? ?? ?? ?? C8 7A 68 F8 E0 13 00 91"},
    {Id::CopyItemStackBase,
     "FF C3 01 D1 FD 7B 02 A9 FA 67 03 A9 F8 5F 04 A9 F6 57 05 A9 F4 4F 06 A9 FD 83 00 91 57 D0 3B D5 F3 03 00 AA E0 03 01 AA E8 16 40 F9 F4 03 01 AA A8 83 1F F8 E8 23 00 91 ?? ?? ?? ?? 82 8A 40 39 E1 23 00 91 E0 03 13 AA ?? ?? ?? ?? E0 0B 40 F9 ?? ?? ?? ?? 18 63 2C 91 F8 FF 00 A9 ?? ?? ?? ?? 08 00 40 F9 08 49 40 F9 00 01 3F D6 ?? ?? ?? ?? 08 61 18 91 60 62 00 91 68 02 00 F9 7F 4A 00 39"},
    {Id::ItemStackFromBlock,
     "FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA ?? ?? ?? ?? ?? ?? ?? ?? 08 01 2B 91 68 06 08 F8 E0 03 13 AA F3 0B 40 F9 FD 7B C2 A8 ?? ?? ?? ?? FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA ?? ?? ?? ?? ?? ?? ?? ?? 08 01 2B 91 68 06 08 F8 E0 03 13 AA F3 0B 40 F9 FD 7B C2 A8 ?? ?? ?? ?? FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA ?? ?? ?? ?? ?? ?? ?? ?? 08 01 2B 91 68 06 08 F8 E0 03 13 AA F3 0B 40 F9 FD 7B C2 A8 ?? ?? ?? ?? FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA ?? ?? ?? ?? ?? ?? ?? ?? 08 01 2B 91 68 06 08 F8 E0 03 13 AA F3 0B 40 F9 FD 7B C2 A8 ?? ?? ?? ?? FF 43 01 D1 FD 7B 01 A9 F7 13 00 F9 F6 57 03 A9"},
}};

// Minecraft 26.62 (arm64) 主表。每条都已在本机 lib/26.62/libminecraftpe.so 上验证唯一命中；
// 26.70 上由 kAlt2670 整表替换其中 4 条（见 resolveAll 的构建识别）。
constexpr std::array<Entry, static_cast<std::size_t>(Id::Count)> kEntries{{
    {Id::NormalTick,
     "? ? ? FC ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 ? ? ? D1 "
     "54 D0 3B D5 F3 03 00 AA ? ? ? F9 ? ? ? F8 ? ? ? 39"},
    {Id::GetOffhandSlot,
     "? ? ? A9 FD 03 00 91 ? ? ? 91 ? ? ? ? ? ? ? F9 ? ? ? F9 ? ? ? 52 ? ? ? A8 40 00 1F D6 "
     "? ? ? 72"},
    {Id::BeginLegacyRequest,
     "FD 7B BE A9 F4 4F 01 A9 FD 03 00 91 F3 03 08 AA A0 01 00 B4 F4 03 00 AA ? ? ? 97 "
     "40 01 00 36 E0 03 14 AA ? ? ? 94 E0 00 00 B4 08 00 40 F9"},
    {Id::UpdateTransactions,
     "FD 7B BD A9 FC 57 01 A9 F4 4F 02 A9 FD 03 00 91 FF 83 0A D1 55 D0 3B D5 F3 03 00 AA "
     "00 60 27 91 A8 16 40 F9 A8 83 1F F8 ? ? ? 94 08 00 40 F9"},
    {Id::AddInventoryAction,
     "FD 7B BD A9 F5 0B 00 F9 F4 4F 02 A9 FD 03 00 91 F3 03 00 AA 00 00 40 F9 F4 03 02 2A "
     "F5 03 01 AA ? ? ? 97 A0 00 00 B4 08 00 40 F9 08 15 40 F9"},
    // 26.66：函数体只改了 adrp+add 的数据偏移（vtable 指针 26.62 #0x650 → 26.66 #0xB88），
    // 两条 add 立即数必须通配，否则 26.66 上 MISSING。26.62 0x90E8810 / 26.66 0x90E88F0。
    {Id::DestroyInventoryAction,
     "FF 43 01 D1 FD 7B 01 A9 F8 5F 02 A9 F6 57 03 A9 F4 4F 04 A9 FD 43 00 91 55 D0 3B D5 "
     "F3 03 00 AA ? ? ? D0 ? ? ? 91 A8 16 40 F9 ? ? ? D0 ? ? ? 91 E8 07 00 F9"},
    // 26.66：同上，只差 add 立即数（#0x650 → #0xB88）。26.62 0x1076FFE4 / 26.66 0x1077052C。
    {Id::CopyItemStack,
     "FD 7B BD A9 F5 0B 00 F9 F4 4F 02 A9 FD 03 00 91 F5 03 01 AA F3 03 00 AA ? ? ? 97 "
     "? ? ? D0 ? ? ? 91 F4 03 13 AA 88 06 08 F8 E0 03 14 AA"},
    // 26.66 上出现了第二个同序言的函数（0x10786420，函数体不同）→ 原模式 AMBIGUOUS。
    // 追加真身独有的尾部指令区分：add 立即数通配，其后 16 字节在两个构建上都稳定。
    // 26.62 0x10786D10 / 26.66 0x10787258。
    {Id::CopyItemStackBase,
     "FF C3 01 D1 FD 7B 02 A9 F9 1B 00 F9 F8 5F 04 A9 F6 57 05 A9 F4 4F 06 A9 FD 83 00 91 "
     "57 D0 3B D5 F3 03 00 AA E0 03 01 AA E8 16 40 F9 F4 03 01 AA A8 83 1F F8 E8 23 00 91 "
     "? ? ? 97 82 8A 40 39 E1 23 00 91 E0 03 13 AA ? ? ? 94 E0 0B 40 F9 80 00 00 B4 "
     "08 00 40 F9 08 49 40 F9 00 01 3F D6 ? ? ? 90 ? ? ? 91 60 62 00 91 68 02 00 F9 "
     "7F 4A 00 39 34 05 E4 97"},
    {Id::HandleResponse,
     "FD 7B BA A9 FC 6F 01 A9 FA 67 02 A9 F8 5F 03 A9 F6 57 04 A9 F4 4F 05 A9 FD 03 00 91 "
     "FF 03 0A D1 48 D0 3B D5 29 00 80 52 E8 0B 00 F9 08 15 40 F9"},
    // 连接器工厂：ldrh w8,[x1]; cmp w8,#4; b.eq; cbnz w8 —— type==0 时尾跳到 LocalConnector 构造。
    // 尾跳（b）不产生 BL，静态只能靠这条头部字节模式定位；26.62 上唯一命中 0xCC66CD4。
    {Id::ConnectorFactory,
     "FF 83 01 D1 FD 7B 03 A9 F6 57 04 A9 F4 4F 05 A9 FD C3 00 91 56 D0 3B D5 C8 16 40 F9 "
     "A8 83 1F F8 28 00 40 79 1F 11 00 71 ? ? ? 54 ? ? ? 35 C8 16 40 F9 A9 83 5F F8 1F 01 09 EB"},

    // 2026-11-20：来自 BE-Matica（其目标即 1.26.x），在本机 26.62 库上唯一命中 0x101F9D34。
    // 语义（反汇编确认）：containerId 必须 0 → 取 container(+0xB8) → 校验 slot < 格数 →
    // 写 +0x10、清 +0xB0、通知订阅者。用于"按目标自动切工具"。
    {Id::SelectSlot,
     "FD 7B BB A9 FC 67 01 A9 F8 5F 02 A9 F6 57 03 A9 F4 4F 04 A9 FD 03 00 91 FF C3 09 D1 "
     "56 D0 3B D5 C8 16 40 F9 5F 1C 00 72 A8 83 1F F8 60 00 00 54"},

    // 2026-11-20：按准星目标自动切工具用。两条都来自 BE-Matica（目标 1.26.x），本机唯一命中。
    {Id::BlockSourceGetBlock,
     "FF 03 01 D1 FD 7B 01 A9 F6 57 02 A9 F4 4F 03 A9 FD 43 00 91 56 D0 3B D5 C8 16 40 F9 "
     "E8 07 00 F9 28 04 40 B9 09 84 C0 79 1F 01 09 6B ? ? ? ? 09 80 C0 79 F3 03 00 AA"},
    {Id::ItemStackFromBlock,
     "FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA AD F7 FF 97 ? ? ? ? ? ? ? ? 68 06 08 F8 "
     "E0 03 13 AA F3 0B 40 F9 FD 7B C2 A8 4D 62 E4 17"},

    // 2026-11-20：实体判定用（与碰撞箱测试同一条，26.62 已在该模组验证唯一命中）。
    {Id::FetchNearby,
     "FF 83 03 D1 FD 7B 08 A9 FC 6F 09 A9 FA 67 0A A9 F8 5F 0B A9 F6 57 0C A9 "
     "F4 4F 0D A9 FD 03 02 91 5B D0 3B D5 F3 03 08 AA F5 03 02 2A 68 17 40 F9"},

    // 2026-11-20：攻击判定用。与 autoaim-dev 的 GameModeAttack 表值（26.62 = 0x1009D290）交叉一致。
    {Id::GameModeAttack,
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "58 D0 3B D5 F3 03 00 AA F4 03 03 AA ?? ?? "
     "?? ?? F5 03 02 2A F6 03 01 AA ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 00 01 3F D6 "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? F7 03 00 AA "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
     "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "},

    // 2026-11-20：取"方块物品对应的 BlockType"，用于摸清 BlockType 里的材质/工具字段。
    {Id::ItemBlockType,
     "FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA ? ? ? ? ? ? ? ? "
     "E0 03 13 AA ? ? ? ? ? ? ? ? ? ? ? ? ? ? ? ? 08 FD DF 08"},
}};

std::array<std::uintptr_t, static_cast<std::size_t>(Id::Count)> g_addr{};
std::array<std::uintptr_t, 4> g_alt{};
std::atomic<bool> g_build70{false};

} // namespace

bool resolveAll(const char *library) {
    // 第一步：解析 4 条 26.70 专属模式（同时校验各自唯一命中）。
    // 这 4 条在 26.62/26.66 上 0 命中，在 26.70 上各唯一命中。
    // 必须"整表切换"而不能逐条主表优先/失配再退替代表：
    // DestroyInventoryAction 的旧模式在 26.70 上会唯一命中一个语义不同的函数
    // （0xef6c36c，无调用者），只按"缺失才回退"会把错函数当真的用。
    bool altOk = true;
    for (std::size_t i = 0; i < kAlt2670.size(); ++i) {
        g_alt[i] = pl::memory::resolveSignature(kAlt2670[i].pattern, library);
        altOk = altOk && g_alt[i] != 0;
    }
    const bool is2670 = altOk;
    g_build70.store(is2670, std::memory_order_relaxed);

    // 第二步：主表逐条解析。26.70 时 4 个替身 Id 直接用替代表地址，
    // 绝不解析它们在主表里的旧模式。
    bool all = true;
    for (const auto &entry : kEntries) {
        const auto slot = static_cast<std::size_t>(entry.id);
        if (is2670) {
            bool replaced = false;
            for (std::size_t i = 0; i < kAlt2670.size(); ++i) {
                if (kAlt2670[i].id == entry.id) {
                    g_addr[slot] = g_alt[i];
                    all = all && g_addr[slot] != 0;
                    replaced = true;
                    break;
                }
            }
            if (replaced) continue;
        }
        const std::uintptr_t address = pl::memory::resolveSignature(entry.pattern, library);
        g_addr[slot] = address;
        all = all && address != 0;
    }
    return all;
}

std::uintptr_t get(Id id) { return g_addr[static_cast<std::size_t>(id)]; }

bool isBuild2670() { return g_build70.load(std::memory_order_relaxed); }

} // namespace rs::sig
