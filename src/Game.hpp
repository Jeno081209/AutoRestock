// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

#include <cstddef>
#include <cstdint>

// Minecraft arm64 内存布局事实——按构建区分。
//
// 主表：26.62 / 26.66（"旧构建"）。
// 26.70：RTTI 被完全剥离（vtable[-1] = 0），并且多处对象布局整体平移：
//   Player 字段 +0x18（Inventory 0x590→0x5A8、OpenContainerModel 0x578→0x590、
//   TransactionManager 0x9D8→0x9F0、PendingTransaction 0x9E0→0x9F8、
//   NetManager 0xA20→0xA38、GameMode 0xA08→0xA20），Actor 组件 +8
//   （state/position 0x228→0x230、AABB 0x230→0x238、categories 0x220→0x228、
//   rotation 0x238→0x240），Item 标签向量 0x1B0/0x1B8/步长0x28 → 0x1C0/0x1C8/0x30。
//
// 下面每个偏移都带自己的"26.70 证据"注释（反汇编/映射地址），改动前先复核。
namespace rs::game {

// ItemStack（两构建相同）
inline constexpr std::size_t StackSize = 0x98;          // 26.70 f9a4ba0: umaddl x0,w1,#0x98,x8
inline constexpr std::size_t StackItemCounter = 0x08;   // -> {Item*, ...}
inline constexpr std::size_t StackCount = 0x22;         // u8
inline constexpr std::size_t StackValid = 0x23;         // u8
inline constexpr std::size_t ItemDescriptionIdSlot = 5; // Item vtable index of getDescriptionId()

// 两构建相同
inline constexpr std::size_t PlayerInventoryContainer = 0xB8; // SelectSlot 26.70 fadc2ac 读 [x0,#0xb8]
inline constexpr std::size_t ContainerItems = 0x140;          // 26.70 f9a4ba0 ldp x8,x9,[x0,#0x140]
inline constexpr std::size_t MainSlots = 36;
inline constexpr std::size_t HotbarSlots = 9;

inline constexpr std::size_t NetManagerOpenRequest = 0x60;   // 26.70 netmgr slot9 f97e9cc ldr x9,[x20,#0x60]
inline constexpr std::size_t NetManagerLegacyRequestId = 0x50; // 26.70 guard close 清 [netmgr,#0x50]
inline constexpr std::size_t NetManagerEnabledSlot = 2;      // 26.70 f9794a8 = ldrb w0,[x0,#8];ret
inline constexpr std::size_t NetManagerLegacyAllowedSlot = 5; // 26.70 f97c42c（读 +0x60、+0x59/0x58）

inline constexpr std::size_t PlayerSetOffhandSlot = 79; // LocalPlayer vtable：26.66 0xaf66a68 / 26.70 0xa4db80c 逐字相同
inline constexpr std::size_t ContainerSetItem = 13;     // Inventory vtable：26.66 0x101e5d84 / 26.70 0xfafedb8 同形态

// BeginLegacyRequest 返回的 scope guard（两构建相同）
inline constexpr std::size_t GuardSize = 0x48;
inline constexpr std::size_t GuardCallable = 0x20;
inline constexpr std::size_t GuardEngaged = 0x30;

// InventoryAction（两构建相同）
inline constexpr std::size_t ActionSize = 0x1E0;        // 26.70 10076564 add x20,x20,#0x1e0
inline constexpr std::size_t ActionContainerId = 0x04;
inline constexpr std::size_t ActionSlot = 0x0C;
inline constexpr std::size_t ActionFromBase = 0x10;
inline constexpr std::size_t ActionToBase = 0x60;
inline constexpr std::size_t ActionFromItem = 0xB0;
inline constexpr std::size_t ActionToItem = 0x148;
inline constexpr std::uint8_t ContainerIdOffhand = 119;
inline constexpr std::uint8_t ContainerIdArmor = 120;
inline constexpr std::uint8_t ContainerIdInventory = 0;

// 服务端回执（两构建相同）
inline constexpr std::size_t ResponseStride = 0x30;     // 26.70 f97ef94 add x23,x23,#0x30
inline constexpr std::size_t ResponseResult = 0x00;     // u8，0=成功
inline constexpr std::size_t ResponseRequestId = 0x10;  // int

// Actor 管线字段（两构建相同）：
//   Player+0x1F0 → Level    （26.66 getter 0xfd82a20 / 26.70 getter 0xf55f42c 均为 ldr x0,[x0,#0x1f0]）
//   Player+0x1E0 → Dimension（26.66 getter 0x8320c2c / 26.70 getter 0x7ae38d4 均为 ldr x0,[x0,#0x1e0]）
//   Dimension+0xD0 → BlockSource（26.66 getter 0x1016aa4c / 26.70 getter 0xfa34258 均为 ldr x0,[x0,#0xd0]）
//   Level vtable 槽 0xA80/8 = getHitResult（26.66 槽 336 = 0x10b17778 / 26.70 槽 336 = 0xfc381ec，
//   均 `ldr x0,[x0,#0x1d8/0x1d0]; ret`，调用点沿用的就是"取当前命中结果"）。
// 26.70 上 RTTI 已被剥离，旧代码那套"按 RTTI 类名扫字段"不可用，所以这几个偏移改成固定值。
inline constexpr std::size_t PlayerLevel = 0x1F0;
inline constexpr std::size_t PlayerDimension = 0x1E0;
inline constexpr std::size_t DimensionBlockSource = 0xD0;
inline constexpr std::size_t LevelVtableHitResultSlot = 0xA80; // 字节偏移
inline constexpr std::uint32_t ActorCategoryMonster = 0x4;     // 真机标定（26.60/26.66）：bit2 = 敌对

// ---------------------------------------------------------------------------
// 构建相关布局（26.62/26.66 为默认值；26.70 由 GameLayout 运行期选择）
// ---------------------------------------------------------------------------
struct GameLayout {
    std::size_t playerInventory;
    std::size_t playerOpenContainerModel;
    std::size_t playerTransactionManager;
    std::size_t playerPendingTransaction;
    std::size_t playerNetManager;
    std::size_t playerGameMode;

    std::size_t actorStateVector;   // 位置组件指针（Vec3）
    std::size_t actorAabb;          // AABBShapeComponent 指针
    std::size_t actorCategories;    // uint32 类别位掩码
    std::size_t actorRotation;      // Vec2 {pitch,yaw} 组件指针

    std::size_t itemTagsBegin;      // vector<ItemTag> begin
    std::size_t itemTagsEnd;        // vector<ItemTag> end
    std::size_t itemTagStride;      // 元素步长
};

// 26.62 / 26.66
inline constexpr GameLayout kLayoutLegacy{
    /*playerInventory*/ 0x590,
    /*playerOpenContainerModel*/ 0x578,
    /*playerTransactionManager*/ 0x9D8,
    /*playerPendingTransaction*/ 0x9E0,
    /*playerNetManager*/ 0xA20,
    /*playerGameMode*/ 0xA08,
    /*actorStateVector*/ 0x228,
    /*actorAabb*/ 0x230,
    /*actorCategories*/ 0x220,
    /*actorRotation*/ 0x238,
    /*itemTagsBegin*/ 0x1B0,
    /*itemTagsEnd*/ 0x1B8,
    /*itemTagStride*/ 0x28,
};

// 26.70
// 证据：Inventory getter 0xfc06f34/0xfc17fb8 → ldr [x0,#0x5a8]；
//       open-container 谓词 0xfc0a318 → ldr [x0,#0x590]；
//       UpdateTransactions 0xfc05e8c → add x0,x0,#0x9f0（事务管理器）、getter 0xfc0a2f0 → [x0,#0xa38]；
//       GameMode getter 0xfc18e60 → [x0,#0xa20]；
//       FetchNearby 0xf58fa38 → [x0,#0x238]（self AABB）、0xf58fb90 → [x20,#0x230]（self 位置）；
//       Actor category getter 0xf576d4c → ldr w0,[x0,#0x228]（setter 0xf576d54/0xf576d68）；
//       Item 标签遍历 0xfcc659c → ldp x21,x24,[x19,#0x1c0] / add x21,#0x30。
inline constexpr GameLayout kLayout2670{
    /*playerInventory*/ 0x5A8,
    /*playerOpenContainerModel*/ 0x590,
    /*playerTransactionManager*/ 0x9F0,
    /*playerPendingTransaction*/ 0x9F8,
    /*playerNetManager*/ 0xA38,
    /*playerGameMode*/ 0xA20,
    /*actorStateVector*/ 0x230,
    /*actorAabb*/ 0x238,
    /*actorCategories*/ 0x228,
    /*actorRotation*/ 0x240,
    /*itemTagsBegin*/ 0x1C0,
    /*itemTagsEnd*/ 0x1C8,
    /*itemTagStride*/ 0x30,
};

} // namespace rs::game
