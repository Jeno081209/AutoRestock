// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

#include <cstdint>

namespace rs::sig {

enum class Id : std::uint8_t {
    NormalTick,
    GetOffhandSlot,
    BeginLegacyRequest,
    UpdateTransactions,
    AddInventoryAction,
    DestroyInventoryAction,
    CopyItemStack,
    CopyItemStackBase,
    HandleResponse,
    ConnectorFactory,   // Level 建立连接时的连接器工厂（type 0 = LocalConnector = 本地世界）
    SelectSlot,         // PlayerInventory::selectSlot(int slot, uint8_t containerId)：切热键栏（26.62 = 0x101F9D34）
    BlockSourceGetBlock,// BlockSource::getBlock(const BlockPos&) → Block*（26.62 = 0x10371934）
    ItemStackFromBlock, // (dst, Block const&, count, tag) → 用方块构造 ItemStack（26.62 = 0x1076F8F4）
    FetchNearby,        // ActorFetchNearbyActorsSorted(player, extent, filter) → 附近 actor 列表
    GameModeAttack,     // GameMode::attack(Actor&)：攻击入口（26.62 = 0x1009D290）
    ItemBlockType,      // ItemStack 对应的 BlockType（BE-Matica：返回两寄存器结构，x0 = BlockType*）
    Count
};

bool resolveAll(const char *library);
std::uintptr_t get(Id id);
// 本次解析选中的是否为 26.70 表（RTTI 已剥离，对象布局与 26.62/26.66 不同）。
bool isBuild2670();

} // namespace rs::sig
