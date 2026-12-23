# 自动补货 / 自动图腾（AutoRestock）v3.13.0

## 3.13.0 变更（2026-12-17）

**适配 Minecraft 1.26.70（含 RTTI 剥离）**

- **构建识别改为签名指纹，整表切换**：26.70 的 4 条专属模式在 26.62/26.66 上 0 命中、
  在 26.70 上各唯一命中，`resolveAll()` 据此整表选择 `kAlt2670`。
  **不是逐条 fallback**：`DestroyInventoryAction` 的旧模式在 26.70 上会唯一命中一个语义不同的
  函数（`0xef6c36c`，无调用者），"旧模式优先、缺失才退"会把错函数当真的用。
- 26.70 的 4 条新签名（本机 26.70 库上各自唯一命中）：
  `UpdateTransactions 0xfc05e8c`、`DestroyInventoryAction 0x80590bc`、
  `CopyItemStackBase 0xffbc388`、`ItemStackFromBlock 0xffe3fd8`；
  其余 12 条旧签名在 26.70 上继续直接命中（`verify_sigs.py` 会对 26.70 只校验这 12 条 +
  替代表 4 条）。
- **26.70 的 RTTI 被完全剥离**（vtable[-1]=0，`11LocalPlayer`/`6Player`/`7Zombie` 等类名字符串
  已消失）：旧代码"按 RTTI 类名找 Level/Dimension/BlockSource、按类名判敌对"在 26.70 上完全失效。
  改为固定偏移（两构建各自反汇编核对）：
  `Player+0x1F0→Level`、`Player+0x1E0→Dimension`、`Dimension+0xD0→BlockSource`、
  `Level vtable+0xA80→getHitResult`；敌对判定改用引擎类别位（Actor+类别Offset，bit2=Monster）。
- **26.70 对象布局平移**（`Game.hpp` 的 `GameLayout`，运行时按 `sig::isBuild2670()` 选择）：
  Player 字段 +0x18（Inventory `0x590→0x5A8`、OpenContainerModel `0x578→0x590`、
  TransactionManager `0x9D8→0x9F0`、PendingTransaction `0x9E0→0x9F8`、NetManager `0xA20→0xA38`、
  GameMode `0xA08→0xA20`）；Actor 组件 +8（position `0x228→0x230`、AABB `0x230→0x238`、
  categories `0x220→0x228`、rotation `0x238→0x240`）；Item 标签向量 `0x1B0/0x1B8/0x28 →
  0x1C0/0x1C8/0x30`。
- **未变**（逐条核对）：ItemStack `0x98`、容器 items `0x140`、Action `0x1E0`、响应 `0x30`、
  setOffhandSlot 槽 79、setItem 槽 13、Guard `0x48`（关闭槽 6 函数体字节与 26.66 逐字相同）。
- 工具链：`tools/verify_sigs.py` 支持双表并校验"旧构建上替代表不得命中"；
  `build.sh` 三库全验（26.66 / 26.62 / 26.70）；`verify/verify_fixes.py` 增加 26.70 guard 检查
  （RTTI 剥离后按"槽 0/1 是代码指针"判定 vtable，不再依赖 typeinfo）。
- 版本 3.13.0；manifest 增加 `1.26.70.*` / `26.70.*`。

---

## 3.12.0 变更（2026-12-12）

### 修：物品栏状态被污染后，手动移动物品会被换回原位

- **根因**：`endGuard()` 是空实现。`BeginLegacyRequest` 返回的 scope guard 必须通过它的
  vtable 槽 6 关闭，那个函数负责 `str wzr,[netManager,#0x50]`（清 legacy request id）
  并释放请求对象。不关 → 客户端账本停在"有 legacy 请求在飞"，玩家之后每一次 UI 移动都会被
  服务端/客户端账本回滚（表现：动画有、物品被换回原位）。InvSort 的 26.66 验收笔记把这个坑
  写死过："不调用 → UI 移动一次后全部回弹；自动补货的 endGuard 是空实现，这个坑是它的遗留"。
- 11-21 当初改成空实现的原因也查清了：当时从 `guard+0x20` 取 callable 再查它的 vtable。
  但 `BeginLegacyRequest` 尾部是 `str x19,[x19,#0x20]`（guard+0x20 存的是 guard 自己），
  那个指针的首字不是 vtable → 槽 6 索引成野指针 → 闪退。**读错了对象**。
- 现在的实现（与 InvSort 12.0.0 一致）：`guard[0]` 就是 vtable（26.62 `0x13d22750` /
  26.66 `0x13d22c88`，typeinfo = `std::__function::__func<
  ItemStackNetManagerBase::tryBeginClientLegacyTransactionRequest(Player*)::$_0>`），
  槽 6 = 关闭函数（26.62 `0x10099370` / 26.66 `0x100998b8`）。
  调用前做两道护栏：vtable 必须可读、槽 6 必须落在 libminecraftpe 模块内，否则跳过并记日志。
- 事务失败/容器消失的路径也补上了关闭：`swapSlots` 在 `container`/`setItem` 为空时
  同样调 `endGuard`，不再让请求悬着。
- 事务写完后作废背包快照（`g_bagValid=false`）：否则下一 tick 的"搬运识别"会拿事务前的
  快照比对，把这次补货误判成玩家搬运。

### 去掉副手食物补货

- 26.66 里食物根本放不进副手，写进去只会被服务端拒绝、白开一次事务（账本更容易卡）。
- 三处一起改：候选匹配按 **`ItemKind::Food` 类型**硬拦（不靠名字，旧 cfg 写 `food` 也拦得住）、
  菜单选项里删掉"食物"、自定义列表载入时把 `food` 剔掉。
- 选项编号随之重排：无限面 `0盾/1图腾/2烟花/3箭/4自定义`；无图腾 `0盾/1烟花/2箭/3自定义`。
  旧 cfg 里 `4`（原食物）与 `3`（无图腾分支原食物）都映射到"自定义"，不会落空。

---

## 3.11.0 变更（2026-11-21）

**适配 Minecraft 1.26.66 + 开关/配置规范化**

- 16 条签名对 26.66 重新校验：`DestroyInventoryAction`、`CopyItemStack` 因
  `adrp+add` 的数据偏移变化（vtable `#0x650` → `#0xB88`）失配，已把 add 立即数改通配；
  `CopyItemStackBase` 在 26.66 出现同序言函数，已追加尾部区分。26.62 / 26.66 双向唯一命中。
- 总开关持久化：`module:AutoRestock=1/0`，重进游戏保持上次状态（`defaultEnabled` 取自存档）。
- `autorestock.cfg` 改为"临时文件 + rename"原子写，进程中途被杀不会留下半截配置。
- `build.sh` 在编译前对 `lib/26.66` 与 `lib/26.62` 逐一跑 `tools/verify_sigs.py`，不过就拒绝出包。

## 3.10.0 变更（2026-11-21）

**移除护甲自动补给**（再次移除，且这次给了终止理由）

- 事务写入（无论 setItem 还是 legacy action）都会在客户端留下"两个格子共享同一 ItemStack counter"
  的脏状态 → 物品锁死（脱不下/移不动），重进存档才恢复。MCP 实读取证见
  `项目/逆向笔记/护甲补给-结论与禁区-20261121.md`。
- 4 条写入路线全部实测失败；照抄参考模组的 `Player vtable[72]` 调用会直接闪退。
- 保留：热键栏补货、副手补货、按目标切工具、攻击切武器、模块总开关与分项开关解耦、步进日志。
- 菜单回到 4 项 + 副手 3 项，不再出现与护甲相关的开关。

## 3.7.2 变更（2026-11-21，结案）

- **修复闪退根因**：`endGuard()` 首次调用时的诊断日志会做一次野指针 vtable 读取
  （`vtableEntry(callable, 6)`，`readable` 不足以保证是合法 vtable）→ 事务成功后闪退。
  该诊断已删除，`endGuard` 改为空实现。
- 事务写入改为"下一 tick 且无 pending 事务时执行"（`offhand:deferred → exec` / `armor:deferred → exec`）。
- 护甲写入保持 3.6.0 的"只发两条 legacy action"，实测引擎会自己应用（`verify … applied`）。
- 新增 `autorestock_steps.log` 步进日志（每行落盘、200 KB 上限），用于无 tombstone 闪退取证。

## 3.5.0 变更（2026-11-20）

**护甲自动补给重新加回**（菜单「护甲自动补给(空格才补)」，cfg `armorRefill`，默认关）

- 读取：`Actor+0x10` 注册表 / `Actor+0x18` 实体 id → 类型哈希 `0xB06141A9` → `SimplePlayerContainer`
  → `+0x140` 的 `vector<ItemStack>`（0 头 / 1 胸 / 2 腿 / 3 靴 / 4 保留）。
- 规则：只补空格；候选按部位匹配，与其它在穿件**同材质优先**，否则按材质等级 合金>钻>铁>金>锁链>皮。
- 写入：本地两处 `setItem` + 两处 `recordSlotAction` + flush + **读回校验**
  （只改容器→幽灵盔甲；只记账→readback=mismatch，两者都做才对）。
- **未加回**（当年为排查闪退引入、实测无效或有害）：只读模式开关、玩家取下不补判定、
  关界面冷却、进世界 40 tick 准备期、g_step 取证打点。

# 自动补货（AutoRestock）v2.1.0 · 双分支

Minecraft 基岩版 **1.26.62**（arm64-v8a）preload-native 独立模组。

## 功能

| 功能 | 触发 | 动作 |
|---|---|---|
| **自动补货** | 热键栏某格**从有货变成空**（且不是玩家自己搬走的），等 `settleMs`（默认 120ms） | 先找**同款**（`Item*` 相同）；`match=category` 时退而求其次找**同类**：食物换食物、同类工具换材质（木镐→石镐）|
| **副手补货** | 副手为空（每 4 tick 检查一次） | 按**优先列表**找：列表里第一种在背包里存在的物品搬进副手，只放一件（默认 `shield,totem`；`offhandPick` 或 `offhandItems` 可改） |

## 分类：直接读引擎的物品标签（权威数据）

不是关键词表。依据（26.62 反汇编，可复现）：

- `Item::addTag @0x107956d8`：`ldp x21,x23,[x19,#0x1b0]` 遍历标签表，元素步长 **0x28**，
  push_back 写到 `[x19,#0x1b8]/[x19,#0x1c0]` → **Item+0x1B0 起是一个 vector（begin/end/cap）**；
- 元素比较 @0x134ee8d0：`ldr x8,[x0]; ldr x9,[x1]; cmp` → **元素第一个 qword 是标签哈希**；
- 哈希算法 = **FNV-1 64**（先乘后异或）：`minecraft:is_food` → `0x5aa82e12a3d39dc7`，
  与引擎里构造该常量的 movz/movk 序列（0x88d2df4）逐位一致。

识别这些标签：`is_food / is_tool / is_pickaxe / is_axe / is_shovel / is_hoe / is_sword`。
标签表读不到（偏移不符/指针异常）时，才退回按物品名后缀判断。

## 实现：legacy 库存事务

不自己构造网络包，走引擎自己的"无界面换物品"路径：

```
BeginLegacyRequest(player)              → 开一个 legacy 请求（返回 scope guard）
  setOffhandSlot / Container::setItem   → 用引擎自己的 setter 改槽（引擎自动记账）
  InventoryTransactionManager::addAction→ 副手这类不自动记账的槽，手工补一条 action
  UpdateTransactions(player)            → flush：服务端收到一组平衡的动作
```

实测（26.62）：事务发出后 `PlayerPendingTransaction` 归零，第二次请求照常开始（请求 id -4 → -20），服务端接受。

## 踩过的坑（改这个 mod 前必读）

1. **关闭 guard 的两个虚调用不能调**。`beginLegacy` 返回的 guard 在 26.62 上：
   - vtable 槽 **6 = nullptr**（参考实现无条件调它 → 跳 0 → 崩溃）；
   - 槽 **5 = PAC 签名指针**（未认证直接 `blr` 同样崩）。
   实测两者都跳过时事务照样完成、下一个请求照常开始。**不要再"修好"成调用它们。**
2. **补货状态机的 `occupied` 不能在"刚变空"时清零**。清零会让补货分支永远进不去
   （现象：日志有 `hotbar slot N emptied`，但没有任何后续行）。
3. **读路径要分层校验**：`player → +0x590 proxy → +0xB8 container → +0x140 物品数组`，
   每一层都要确认指针落在 `0x70..0x80` 映射区间，否则钩子收到非玩家对象时会解引用垃圾。
4. **物品身份用 `Item*` 比较**，不要每 tick 调 `getDescriptionId()`（虚函数 + std::string）。
   图腾判定按 `Item*` 缓存，每种物品只查一次名字。

## 配置 `<mod>/autorestock.cfg`

```
restock=1      # 自动补货
offhand=1      # 副手补货开关（旧键 totem 仍兼容）
offhandPick=0  # 副手物品：0 盾牌 / 1 图腾 / 2 烟花 / 3 箭 / 4 食物 / 5 用自定义列表
offhandItems=shield,totem   # 自定义优先列表（逗号分隔，按顺序找）
dryRun=0       # 0 = 真的执行（默认）；1 = 只观察不发事务（诊断用）
settleMs=120   # 用完到补货之间的等待（毫秒）
match=category # category（默认）= 同款优先、无同款则同类；exact = 只认同款
food=1         # 同类补货里允许"食物换食物"（面包没了吃烤牛排）
tools=1        # 同类补货里允许"同类工具换材质"（铁镐碎了换石镐）
fromHotbar=1   # 允许从其它热键栏格取货（默认开；互换后会抑制源格，避免来回换）
uiGuard=1      # 只在没打开任何界面时补货（拖动/整理物品在界面里发生，这里直接不动作）
```

出厂默认已是 `dryRun=0`（1.0.1 起），装上就能用；要排查时再在 cfg 里写 `dryRun=1`。

## 构建

```bash
bash build.sh        # 编译 + 签名唯一性校验 + 三条出厂自检 + 落 dist/
```

`tools/verify_sigs.py` 会逐条确认 `src/Sig.cpp` 里的字节模式在
`../../lib/26.62/libminecraftpe.so` 中**唯一命中**，不通过就拒绝构建。

## 版本与校验

- 目标：1.26.62.01 / arm64-v8a
- 9 条签名（`src/Sig.cpp`）全部在 26.62 上唯一命中；`NormalTick=0xaf5e7a0` 与 战斗辅助 的构建档案一致（交叉印证）
- 布局常量来自 `src/Game.hpp`（26.62 实测）

## 2.9.0 变更（2026-11-20）

**移除护甲自动补给**（功能整体删除：代码/菜单项/cfg 键全部移除）

- 原因：写入路径反复导致"幽灵盔甲"或闪退，未能找到与界面一致的写入入口。
- 重启开发前必读：`项目/逆向笔记/护甲补给-重启开发必需信息-20261120.md`
- 保留：热键栏补货、副手补货、按目标切工具/武器、崩溃取证 `autorestock_crash.log`。

## 2.7.2 变更（2026-11-20，验收通过）

- **护甲补给可用**（Mod Menu `护甲自动补给(空格才补)`，默认关）：读 ECS 组件 `SimplePlayerContainer`
  （类型哈希 `0xB06141A9`，`+0x140` 为 `vector<ItemStack>`，顺序 0头/1胸/2腿/3靴/4保留）；
  写入与 `swapSlots` 同构：`openLegacy → setItem(容器120,槽) + setItem(背包容器,源格) → flush → 读回`。
- **副手补货恢复正常**：根因是 2.6.x 两项改动（tick 级事务闸、Action 拷贝顺序），均已回退。
- 新增 **崩溃取证**：`autorestock_crash.log`（信号号/故障地址/PC/LR/步骤号）；正常退出也会写 `[exit]`。
- 清理：移除排查期的逐步日志与无用函数，日志恢复为"结果一行"。

## 2.6.3 变更（2026-11-20）

**根治"拖动物品时触发补货 → 幽灵物品"**（用户要求：从来源判定，不要时间闸）

- 新判据（MCP 实测三态）：`Player+0x578` = 当前打开的容器界面模型
  - 物品栏打开 → `CraftingContainerManagerModel`
  - 箱子/潜影盒打开 → `ChestContainerManagerModel`
  - 全部关闭 → `0`
  → **非空即"有容器界面开着"，此时任何物品变动都视为 UI 操作，一律不补**。
- 这条是引擎自己的状态，不再依赖启动器 JNI 回调（`nativeIsHudScreenOpen/nativeIsShowingMenu`），
  后者跨线程读状态会慢一两帧，正是偶发失效的来源。
- 保留：事务在飞（`PlayerPendingTransaction` / `openRequest`）也不动；`settleMs` 与"搬到别格不补"不变。
- 撤回：2.6.1 的 400ms 时间闸（用户否掉）。

## 2.6.0 变更（2026-11-20）

**新增：护甲自动补给**（Mod Menu `护甲自动补给(空格才补)`，cfg `armorRefill`，默认**关**）

- 读取：`Actor+0x10`(注册表) + `Actor+0x18`(实体id) → EnTT 稀疏集按类型哈希 `0xB06141A9`
  → `SimplePlayerContainer` 组件 → `+0x140` 的 `vector<ItemStack>`（0头/1胸/2腿/3靴/4保留）。
- 规则：**只补空格**；候选从背包（第 9 格起）按部位匹配（名字后缀 helmet/chestplate/leggings/boots），
  排序 = 与其余在穿件**同材质优先**（+1000），否则**材质等级高→低**（合金60/钻50/铁40/金30/锁链20/皮10）。
- 写入：legacy 事务 + **容器 120**（护甲），`setItem(护甲,i,候选)` + `setItem(背包,源格,空)` → flush
  → **立刻读回校验**，日志 `[armor] slot N <- inv M (<名字>) tx=ok readback=ok`。
- 一次只补一格，下一轮再补其它；背包界面打开时不动（沿用 tick 的 UI 门控）。
- `dryRun=1` 时只打 `[armor] [dry] ...` 不写。

## 2.5.0 变更（2026-11-20）

**改为「只在对准物变化时才动作」**（用户要求，替代原来的"手动切换后暂停 N 毫秒"）

- 删除：`autoToolHold`（菜单滑块 + cfg 键）与"手动接管 N 毫秒"整套逻辑。
- 现在：维护"上次决策过的目标"（方块坐标 / 实体指针）与"上次是否在挖"；
  只有 **目标变了**、或 **同方块从没挖变为开挖** 时才决策一次。
- 效果：玩家手动点热键栏换物品后，只要准星目标没变，就**不会再被自动切走**。
- 菜单剩下 3 项：`autoTool`（总开关）/ `autoWeapon`（准星指向生物时切武器）/ `autoWeaponHostile`（仅敌对生物）。

## 2.1.0 变更（2026-11-20）

**新增：按准星目标自动切工具**（Mod Menu 项 `按目标自动切工具(镐/斧/锹)`，cfg `autoTool`，默认**关**）

- 链路：`player -RTTI找Level→ Level -vtable[0xA80/8]→ HitResult(type 0=方块, pos+0x20)`
  → `BlockSource::getBlock` → `ItemStackFromBlock` → 物品名 → 需要的工具种类
  → 热键栏里找同类 → `PlayerInventory::selectSlot` 切格。
- 只在三种情况动作：准星命中方块、目标需要镐/斧/锹、且手里是空或别的工具（拿着方块/食物时不打断搭建）。
- 节流：每 4 tick 判一次 + 切格后 600ms 冷却。
- 新增签名（全部过 `tools/verify_sigs.py` 唯一性）：`SelectSlot 0x101F9D34`、`BlockSourceGetBlock 0x10371934`、
  `ItemStackFromBlock 0x1076F8F4`；共 13 条签名。
- 不读护甲、不发库存事务、不改任何物品；只调一次 `selectSlot`（等价于点一下热键栏）。
- 日志：`[tool] level@0x.. dim@0x.. blockSource@0x..`（一次性）、`[tool] <方块> 需要 <工具>（手里 <x>）→ 格 N ok`。

## 2.0.0：拆成两个发行分支（2026-11-17）

同一套源码 + 一条编译开关（`src/Variant.hpp` + `build.sh --variant`）。**热键栏补货、副手补货两条分支都有**，
差异只在"图腾能不能当副手候选"：

| 分支 | 副手物品选项 | 图腾 |
|---|---|---|
| `nototem`（默认） | 0 盾牌 / 1 烟花 / 2 箭 / 3 食物 / **4 自定义**（滑块 0–4） | **没有图腾选项**；预设项里不会出现图腾。**自定义列表不拦**：`offhandItems` 里写 `totem` 照样生效（需要把「副手物品」选到 4 自定义） |
| `unrestricted` | 0 盾牌 / 1 图腾 / 2 烟花 / 3 箭 / 4 食物 / **5 自定义**（滑块 0–5） | 正常 |

两条分支都**不做服务器门控**（`netMovementAllowed()` 恒 true，世界类型只留在 `[selfcheck] net=…` 日志）。

> 配置写法提醒：`offhandPick`（副手物品）与 `offhandItems`（自定义列表）是两件事——
> 选「自定义」才会用列表；选预设会用预设覆盖列表。cfg 按字母序应用，`offhandItems` 先于 `offhandPick`，
> 所以只写列表不选自定义时，列表会被预设覆盖。

## 1.13.0 变更（2026-11-17）

**服务器内不再做任何自动移动**（原来只停副手/图腾，现在热键栏补货也一并停）：

- 判定仍是"连接器类型 0 = LocalConnector = 本地世界"，`remote` / `unknown` 一律视为不允许动。
- Mod Menu 里**不再提供**任何服务器相关开关（用户要求）。唯一放行方式是**配置文件后门**：
  `mods/自动补货/autorestock.cfg` 里写 `allowOnServer=1`（旧键 `offhandOnServer=1` 仍兼容）。
  生效时日志会打 `(allowOnServer=1 backdoor)`。
- 被抑制时日志只打一行：`[net] suppressed: kind=remote; hotbar+offhand disabled (allowOnServer=1 bypasses)`，
  同时把热键栏状态清零，避免回到本地世界时补一件旧账。

**根治"不生效"那类 bug**（2026-11-17 复盘）：

- 根因是**把某次运行的地址布局当成常量**：`readable()`/`looksLikeHeap()` 里写死
  `0x7000000000..0x8000000000`。那次启动模块基址 `0x6EBBE1A000`、`ItemStackNetManagerClient`
  在 `0x6E6551BC0`，全部落在窗口外 → 事务永远开不起来 → 看起来"功能消失"。
  ASLR 每次不同，所以同一个二进制"昨天好好的、今天全不动"。
- 现在：地址判据只认 `/proc/self/maps`；maps 读不到时保守返回不可读并打警告（不再猜）。
- 新增**一行自检**：进世界第一个 gameplay tick 打
  `[selfcheck] base=… proxy=… container=… netmgr=… slots=N net=local move=on`——
  任何一环为 0/null 立刻可见，不用再靠猜。

## 1.12.1 变更（2026-11-17）

1.12.0 在真机上"进了世界却什么都没发生"（日志里 install 之后没有任何 tick 记录）。本版**只加一次性诊断**，
不改功能：每处提前返回只打第一条，用来区分「钩子没进来」还是「进来了但读不到背包」：

- `[tick] first tick player=…`（钩子真的被调用）
- `[tick] player unreadable` / `[tick] both toggles off` / `[tick] mainSlots failed (player/proxy/container/slots)`
- `[net] first gameplay tick: kind=… offhand=allowed|suppressed`
- `[offhand] suppressed: net=… offhandOnServer=…`
- `[offhand] getOffhand returned null` / `[offhand] nothing matching in backpack (list[0]=…)`

定位完就把这些一次性日志删掉。

## 1.12.0 变更（2026-11-17）

**服务器内禁止副手/图腾补货**（新增机制）：

- 判定方式：hook 引擎在建立世界连接时调用的**连接器工厂**（26.62 上 `0xCC66CD4`，签名唯一命中）。
  该工厂按类型分支：`type == 0` 尾跳 `LocalConnector` 构造，非 0 走远端分支 —— 于是 `type==0` = 本地世界
  （集成服务端同进程），非 0 = 远端服务器。换世界/换服务器时工厂会再调一次，所以状态随每次进世界刷新。
- 兜底信号：`NormalTick` 钩子若收到 **ServerPlayer** 的 tick（`0x13C7C690` / `0x13C79E80` 两个 vtable），
  说明集成服务端在本进程里跑 → 本地世界。只在还没确认 local 时检查，代价是一次 vtable 比较。
- 行为：**只有判到 `local` 才允许副手/图腾补货**；服务器里、以及判不出来时一律禁用。
  热键栏补货不受影响（只禁用副手/图腾这一路）。
- 应急开关：cfg `offhandOnServer=1`（菜单里叫「服务器内也补副手(不推荐)」）可强制打开。
- 日志：`installed` 时会打 `[net] installed -> unknown; offhand refill OFF`；进世界后打
  `[net] connector type=0 -> local; offhand refill on`（或 `remote` / `OFF`）。判不出来就看这两行。

## 1.11.0 变更（2026-11-17）

- **图标换成 `切换` 图**：来源 `/storage/emulated/0/Download/切换.webp`（实测文件内容是 **JPEG**，512×512 单分量灰度，
  并非 WebP）。本机没有 PIL/ImageMagick/dwebp，所以用 `tools/mkicon.py`（纯标准库的 baseline JPEG 解码 + PNG 写盘）
  转成 `icon.png`（512×512 RGBA）。换图标后重启启动器才生效。
- **多语言（中文/英文），语言跟随启动器**：`src/Language.{hpp,cpp}` 在 `load()` 里用 JNI 读一次
  `java/util/Locale.getDefault().getLanguage()`，`zh*` → 中文，其它 → 英文；Mod Menu 的模块名、描述、
  每个配置项名称都走 `i18n::trs(zh, en)`。语言在注册菜单时定下，换语言后重启生效（与 AutoAim / 碰撞箱测试同一套已验证实现）。
  日志里会打 `installed: lang=zh|en ...` 便于确认走了哪套文案。

## 1.10.0 变更（2026-11-17）

**去掉了全部诊断探针**，把主线恢复到"只做补货"的干净状态：

- 删除两族探针共约 340 行：`probeArmorContainerOnce`/`scanVectorsIn`/`scanStackArraysIn`/`looksLikeItemStack`
  （在库存代理对象上扫指针找容器）与 `armorProbeScanStep`/`pagesMapped`/`readU64Raw`/`moduleBaseAddr`/`armorSlotText`
  （扫全堆按 vtable 找 `ArmorContainerModel` 再读 4 格）；
- 删除随之无用的 `g_scanRanges`（maps 扫描候选区间）、`#include <sys/mman.h>`/`<unistd.h>`、`kTagArmor` 常量、
  cfg 键 `probe` 与菜单项「护甲探针(诊断)」、`[probe] armed=` 日志；
- 保留（这些是功能，不是探针）：`readable()` 的 `/proc/self/maps` 判据、界面门控的 JNI 查询（日志前缀改为 `[ui] gate`）；
- 修一处真 bug：首启 seed 只把优先列表**第一项**写进 cfg（`offhandItems=shield`），下次启动会丢掉后面的候选；
  现在写全量列表，并新增 `offhandKindsJoined()` 供 cfg 与日志共用；
- 已知边界：护甲自动补/穿**仍未实现**——护甲真实存储在 ECS 组件里（见 `项目/逆向笔记/护甲存储-取证-20261117-夜.md`），
  不在玩家对象图上，不能用这个 mod 现有的库存事务路径写入。

## GitHub 云端构建

`Build and Release` 工作流使用 Android NDK r28c 在 GitHub Actions 上编译并打包；推送 `v*` tag 时自动创建 Release（`.levipack` + 源码 zip + SHA256SUMS）。
`ci/vendor/` 固定了构建所需的 preloader/plui SDK；`build.sh` 的本地工作区 `.tools` 布局由 `ci/prepare.sh` 在云端还原。
