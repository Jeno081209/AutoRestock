// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Bot.hpp"

#include "Game.hpp"
#include <pladdr.hpp>
#include "Language.hpp"
#include "Variant.hpp"
#include "Sig.hpp"

#include <pl/ModMenu.hpp>
#include <pl/memory/Hook.hpp>

#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <vector>
#include <chrono>
#include <ctime>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#include <ucontext.h>
#include <cstring>
#include <map>
#include <dlfcn.h>
#include <sys/stat.h>
#include <string>

namespace rs {
namespace {

using namespace rs::game;

constexpr const char *kTag = "AutoRestock";

// 当前构建的对象布局。26.70 由签名解析结果决定（RTTI 已剥离，不能用类名探测）。
const GameLayout &layout() { return sig::isBuild2670() ? kLayout2670 : kLayoutLegacy; }

struct Guard {
    alignas(8) std::byte bytes[GuardSize];
};

using TickFn = void (*)(void *);
using ResponseFn = void (*)(void *, const void *);
using GetOffhandFn = const void *(*)(const void *);
using BeginLegacyFn = Guard (*)(void *);
using UpdateTransactionsFn = void (*)(void *);
std::atomic<int> g_step{0};
char g_crashPath[256] = {};

const char *stepName(int v) {
    switch (v) {
        case 0: return "idle";
        case 1: return "before-openLegacy";
        case 2: return "after-openLegacy";
        case 3: return "before-setOffhand";
        case 4: return "after-setOffhand";
        case 5: return "before-record";
        case 6: return "after-record";
        case 7: return "before-setItem";
        case 8: return "after-setItem";
        case 9: return "before-flush";
        case 10: return "after-flush";
        case 11: return "before-endGuard";
        case 12: return "after-endGuard";
        case 13: return "before-destroy";
        case 14: return "after-destroy";
        default: return "?";
    }
}

// ---------------------------------------------------------------------------
// logcat 追踪（2026-11-20）：游戏"闪退"时文件日志可能来不及落盘/进程被直接 kill。
// logcat 缓冲在进程死亡后仍然可读，所以关键步骤同时写一行到 logcat（tag=AutoRestock）。
// 事后用 `logcat -d | grep AutoRestock` 就能看到崩在哪一步。
// ---------------------------------------------------------------------------
std::string g_root;   // 模组目录（traceStep 也要用，提前声明）

void traceStep(const char *step, int a = 0, int b = 0) {
    // logcat 这条路实测不可用（游戏进程的 android_log_print 不进 logcat 缓冲，
    // `logcat -d | grep AutoRestock` 恒为 0），改成写独立文件，逐行 fclose 保证落盘。
    __android_log_print(ANDROID_LOG_INFO, "AutoRestock", "%s a=%d b=%d", step, a, b);
    if (g_root.empty()) return;
    const std::string path = g_root + "/autorestock_steps.log";
    struct stat st {};
    if (stat(path.c_str(), &st) == 0 && st.st_size > 200 * 1024) {
        // 体积上限 200 KB：超了就从空开始写（只保留最近的步进记录）
        if (FILE *t = fopen(path.c_str(), "w")) std::fclose(t);
    }
    if (FILE *f = fopen(path.c_str(), "a")) {
        std::fprintf(f, "%s a=%d b=%d\n", step, a, b);
        std::fclose(f);
    }
}

using AddActionFn = void (*)(void *, const void *, bool);
using DestroyActionFn = void (*)(void *);
using CopyFn = void (*)(void *, const void *);
using SetOffhandFn = void (*)(void *, const void *);
using SetItemFn = void (*)(void *, int, const void *);
using NetQueryFn = bool (*)(void *);

TickFn originalTick = nullptr;
ResponseFn originalResponse = nullptr;
BeginLegacyFn beginLegacy = nullptr;
UpdateTransactionsFn updateTransactions = nullptr;
AddActionFn addAction = nullptr;
DestroyActionFn destroyAction = nullptr;
CopyFn copyItemStack = nullptr;
CopyFn copyItemBase = nullptr;
GetOffhandFn getOffhand = nullptr;

std::string g_logPath;
std::string g_modId;
std::map<std::string, std::string> g_cfgMap;

std::atomic<bool> g_restock{true};
std::atomic<bool> g_totem{true};
std::atomic<int> g_settleMs{120};
std::atomic<bool> g_matchCategory{true};   // 同类补货（食物换食物、同类工具换工具）
std::atomic<bool> g_allowFood{true};
std::atomic<bool> g_allowTools{true};
std::atomic<bool> g_fromHotbar{true};      // 允许从其它热键栏格取货（默认开）
std::atomic<bool> g_uiGuard{true};         // 只在"没打开任何界面"时补货
// 副手补货的"物品优先列表"：按顺序找，找到第一种就放，只放一件（互斥）。
// 默认 盾牌 → 图腾；任何能拿在副手的物品都能写进来（烟花写 firework 等）。
// 匹配规则：物品的规范化名（如 shield / totem / firework）包含关键字即算命中。
constexpr int kMaxOffhandKinds = 8;
char g_offhandKinds[kMaxOffhandKinds][40] = {};
int g_offhandKindCount = 0;
std::string cfgValue(const char *key, const char *def);                        // 定义在后
bool offhandNameMatches(const char *itemName, const char *key);
std::atomic<bool> g_dryRun{false};  // 出厂默认真的执行；诊断时在 cfg 里写 dryRun=1
// 是否在服务器里（连接器类型）：0 = LocalConnector = 本地世界（集成服务端在同一进程）。
// 服务器里禁止副手/图腾自动补货——那是客户端自己造库存事务，远端服务器会拒绝甚至判作弊。
enum class NetKind : std::uint8_t { Unknown, Local, Remote };
std::atomic<int> g_netKind{static_cast<int>(NetKind::Unknown)};
using ConnectorFactoryFn = long (*)(void *, const void *, void *, void *, void *);
ConnectorFactoryFn originalConnectorFactory = nullptr;

std::atomic<bool> g_installed{false};
int cooldown = 0;
int failStreak = 0;
int logBudget = 300;

// 服务端回执跟踪（诊断用）
std::atomic<bool> g_pendingForHook{false};
std::atomic<int> g_pendingId{0};
std::atomic<bool> g_responseSeen{false};
std::atomic<int> g_responseResult{0};

template <class T> T field(const void *object, std::size_t offset) {
    return *reinterpret_cast<const T *>(static_cast<const std::byte *>(object) + offset);
}
template <class T> void setField(void *object, std::size_t offset, T value) {
    *reinterpret_cast<T *>(static_cast<std::byte *>(object) + offset) = value;
}

// ---------------------------------------------------------------------------
// 公共目录诊断日志
//
// mod 自己的日志写在启动器私有 cache 里，外部读不到；logcat 在这台机器上
// 连 shell 都拿不到（READ_LOGS 受限）。所以把同样的内容再写一份到启动器自己的
// 外部目录（/storage/emulated/0/Android/media/<launcher>/），那边可以直接读。
// ---------------------------------------------------------------------------
const std::string &diagPath() {
    static const std::string path = []() -> std::string {
        const char *candidates[] = {
            "/storage/emulated/0/Android/media/com.wisebreeze.launcher/autorestock_diag.log",
            "/storage/emulated/0/Android/media/org.levimc.launcher/autorestock_diag.log",
            nullptr,
        };
        for (int i = 0; candidates[i]; ++i) {
            if (FILE *f = fopen(candidates[i], "a")) {
                fclose(f);
                return std::string(candidates[i]);
            }
        }
        return std::string();
    }();
    return path;
}

void diagAppend(const char *text) {
    const std::string &path = diagPath();
    if (path.empty()) return;
    struct stat st{};
    if (stat(path.c_str(), &st) == 0 && st.st_size > 512 * 1024) return;  // 500KB 上限
    if (FILE *f = fopen(path.c_str(), "a")) {
        fputs(text, f);
        fputc('\n', f);
        fclose(f);
    }
}

void logLine(char level, const char *fmt, ...) {
    if (logBudget <= 0) return;
    --logBudget;
    char buffer[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    // 时间戳（毫秒）：没有它就没法判断"两次补货/图腾移动是不是同一瞬间"
    char stamp[24] = "--:--:--.---";
    {
        struct timespec ts{};
        if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
            struct tm tmv{};
            time_t sec = ts.tv_sec;
            localtime_r(&sec, &tmv);
            std::snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d.%03d", tmv.tm_hour, tmv.tm_min,
                          tmv.tm_sec, static_cast<int>(ts.tv_nsec / 1000000));
        }
    }
    __android_log_print(level == 'E' ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, kTag, "%s", buffer);
    if (!g_logPath.empty()) {
        if (FILE *f = fopen(g_logPath.c_str(), "a")) {
            fprintf(f, "%s [%c] %s\n", stamp, level, buffer);
            fclose(f);
        }
    }
    {
        char line[600];
        std::snprintf(line, sizeof(line), "%s [%c] %s", stamp, level, buffer);
        diagAppend(line);
    }
}


// 是否是"对得上齐、确实映射着"的对象指针。
// 2026-11-17 现场教训：**不要假设堆一定落在 0x7000000000..0x8000000000**。
// 那天的进程模块基址 0x6EBBe1A000、ItemStackNetManager 在 0x6E655B18C0——
// 硬编码窗口把合法指针全判死，表现为"每 tick 都报 no item stack net manager、补货完全不动作"，
// 而代码本身一行没错。进程的映射位置随 ASLR 变，唯一可靠依据是 /proc/self/maps。
bool looksLikeHeap(const void *p) {
    if (!p) return false;
    const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(p) & 0x00FFFFFFFFFFFFFFULL;
    if (addr & 0x7ULL) return false;
    return pladdr::readable(p, 8);
}

// 可读性判断：交给共享头 pladdr.hpp（全工作区唯一实现，勿在本文件另写一套）
// 2026-11-17 现场教训：堆不一定落在 0x7000000000..0x8000000000，硬编码窗口会把合法指针判死。
// 2026-11-19：本文件原来的 58 行 maps 解析已删除，改调 pladdr。
bool readable(const void *p) { return pladdr::readable(p, 8); }

void *vtableEntry(void *object, std::size_t index) {
    if (!object) return nullptr;
    const auto *vtable = field<const void *const *>(object, 0);
    return vtable ? const_cast<void *>(vtable[index]) : nullptr;
}

void *inventoryContainer(void *player) {
    if (!readable(player)) return nullptr;
    const void *proxy = field<const void *>(player, layout().playerInventory);
    if (!readable(proxy)) return nullptr;
    void *container = field<void *>(const_cast<void *>(proxy), PlayerInventoryContainer);
    return readable(container) ? container : nullptr;
}

// 36 格的主背包（0..8 快捷栏）首地址；count 回填实际格数。
std::byte *mainSlots(void *player, std::size_t &count) {
    count = 0;
    void *container = inventoryContainer(player);
    if (!container) return nullptr;
    if (!readable(container)) return nullptr;
    const auto begin = field<std::uintptr_t>(container, ContainerItems);
    const auto end = field<std::uintptr_t>(container, ContainerItems + sizeof(void *));
    if (!begin || end <= begin || (begin & 7) != 0) return nullptr;
    if (!readable(reinterpret_cast<const void *>(begin)) ||
        !readable(reinterpret_cast<const void *>(end - 1))) return nullptr;
    const auto bytes = end - begin;
    if (bytes % StackSize != 0) return nullptr;
    const std::size_t slots = bytes / StackSize;
    if (slots > MainSlots) return nullptr;
    count = slots;
    return reinterpret_cast<std::byte *>(begin);
}

bool stackEmpty(const void *stack) {
    if (!stack) return true;
    return field<std::uint8_t>(stack, StackValid) == 0 ||
           field<std::uint8_t>(stack, StackCount) == 0;
}

// 物品的 Item*（ItemStack+0x08 → 共享引用块 → [0]）。全程不解引用虚表。
const void *itemOf(const void *stack) {
    if (stackEmpty(stack)) return nullptr;
    const void *counter = field<const void *>(stack, StackItemCounter);
    if (!readable(counter)) return nullptr;
    const void *item = field<const void *>(counter, 0);
    return readable(item) ? item : nullptr;
}

// 图腾判定：每个 Item* 只查一次名字并缓存（把虚调用限制到"每种物品一次"）。

// ---------------------------------------------------------------------------
// 物品分类（用于"同类补货"）
//
// 只用物品名判断，不新增任何引擎虚调用：getDescriptionId 这条链已经在
// isTotemItem 里验证过可用。名字可能是 "minecraft:bread" / "item.bread.name"，
// 统一 normalize 掉前缀和后缀再匹配。
// ---------------------------------------------------------------------------
enum class ItemKind : std::uint8_t { Unknown, Food, Pickaxe, Axe, Shovel, Hoe, Sword, Shears, Other };

struct ItemInfo {
    const void *item;
    ItemKind kind;
    char name[48];
};
ItemInfo g_itemInfo[192];
int g_itemInfoCount = 0;

bool containsWord(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

std::string normalizeName(const std::string &raw) {
    std::string s = raw;
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // 去掉常见命名空间/前缀/后缀
    const char *prefixes[] = {"minecraft:", "item.", "tile.", "name."};
    for (const char *pre : prefixes) {
        const std::string p(pre);
        if (s.rfind(p, 0) == 0) s = s.substr(p.size());
    }
    const char *suffixes[] = {".name", ".desc"};
    for (const char *suf : suffixes) {
        const std::string q(suf);
        if (s.size() > q.size() && s.compare(s.size() - q.size(), q.size(), q) == 0) {
            s.resize(s.size() - q.size());
        }
    }
    return s;
}

// ---------------------------------------------------------------------------
// 权威分类：直接读引擎的 Item 标签表（不再靠物品名猜）
//
// 依据（26.62 反汇编，均可复现）：
//   · Item::addTag @0x107956d8 用 `ldp x21,x23,[x19,#0x1b0]` 遍历标签表，
//     元素步长 0x28，末尾 push_back 到 [x19,#0x1b8]/[x19,#0x1c0] —— 说明
//     Item+0x1B0 起是一个 vector，begin/end/cap 三指针，元素 40 字节。
//   · 元素比较 @0x134ee8d0：`ldr x8,[x0]; ldr x9,[x1]; cmp x8,x9`
//     —— 即元素第一个 qword 就是标签哈希。
//   · 标签哈希 = FNV-1 64（先乘后异或）：
//     验证 "minecraft:is_food" → 0x5aa82e12a3d39dc7，与引擎里构造该常量的
//     movz/movk 序列（0x88d2df4）逐位一致。
// ---------------------------------------------------------------------------
constexpr std::size_t ItemTagsMax = 64;

constexpr std::uint64_t kTagFood = 0x5aa82e12a3d39dc7ull;    // minecraft:is_food
constexpr std::uint64_t kTagTool = 0xd1f64c12e6d8d3f1ull;    // minecraft:is_tool
constexpr std::uint64_t kTagPickaxe = 0xc1ebee21700c7660ull; // minecraft:is_pickaxe
constexpr std::uint64_t kTagAxe = 0xcb1d9dcfc8fa19cdull;     // minecraft:is_axe
constexpr std::uint64_t kTagShovel = 0xb4c59dbde3006df6ull;  // minecraft:is_shovel
constexpr std::uint64_t kTagHoe = 0xcb3c94cfc914ba89ull;     // minecraft:is_hoe
constexpr std::uint64_t kTagSword = 0xb4b869065c4cdc16ull;   // minecraft:is_sword

// 返回标签个数（0 表示这张表不可用，调用方应退回按名字分类）
int itemTagCount(const void *item, std::uintptr_t *beginOut, std::uintptr_t *endOut) {
    if (beginOut) *beginOut = 0;
    if (endOut) *endOut = 0;
    if (!item || !readable(item)) return 0;
    const GameLayout &L = layout();
    const auto begin = field<std::uintptr_t>(item, L.itemTagsBegin);
    const auto end = field<std::uintptr_t>(item, L.itemTagsEnd);
    if (!begin || end <= begin) return 0;
    const auto bytes = end - begin;
    if (bytes % L.itemTagStride != 0) return 0;
    const auto n = bytes / L.itemTagStride;
    if (n > ItemTagsMax) return 0;
    if (!readable(reinterpret_cast<const void *>(begin)) ||
        !readable(reinterpret_cast<const void *>(end - 1))) {
        return 0;
    }
    if (beginOut) *beginOut = begin;
    if (endOut) *endOut = end;
    return static_cast<int>(n);
}

bool itemHasTag(const void *item, std::uint64_t hash, int *tagCount = nullptr) {
    std::uintptr_t begin = 0, end = 0;
    const int n = itemTagCount(item, &begin, &end);
    if (tagCount) *tagCount = n;
    if (n <= 0) return false;
    for (std::uintptr_t at = begin; at < end; at += layout().itemTagStride) {
        if (*reinterpret_cast<const std::uint64_t *>(at) == hash) return true;
    }
    return false;
}

ItemKind classifyName(const std::string &n) {
    // 工具：按后缀判"种类"，材质不参与（木镐/铁镐都算 Pickaxe）
    if (containsWord(n, "shears")) return ItemKind::Shears;
    if (containsWord(n, "pickaxe")) return ItemKind::Pickaxe;
    if (containsWord(n, "shovel")) return ItemKind::Shovel;
    if (containsWord(n, "hoe")) return ItemKind::Hoe;
    if (containsWord(n, "sword")) return ItemKind::Sword;
    if (containsWord(n, "axe")) return ItemKind::Axe;      // 放在 pickaxe/hoe 之后
    // 食物：常见基岩版可食用物品
    static const char *kFoods[] = {
        "bread", "apple", "beef", "steak", "porkchop", "chicken", "mutton", "rabbit",
        "cod", "salmon", "tropical_fish", "pufferfish", "potato", "carrot", "beetroot",
        "cookie", "cake", "pie", "stew", "soup", "honey_bottle", "honey",
        "melon_slice", "sweet_berries", "glow_berries", "dried_kelp", "kelp",
        "chorus_fruit", "milk_bucket", "golden_carrot", "golden_apple", "baked_potato",
    };
    for (const char *f : kFoods) {
        if (containsWord(n, f)) return ItemKind::Food;
    }
    return ItemKind::Other;
}

const char *kindName(ItemKind k) {
    switch (k) {
        case ItemKind::Food: return "food";
        case ItemKind::Pickaxe: return "pickaxe";
        case ItemKind::Axe: return "axe";
        case ItemKind::Shovel: return "shovel";
        case ItemKind::Hoe: return "hoe";
        case ItemKind::Sword: return "sword";
        case ItemKind::Shears: return "shears";
        case ItemKind::Other: return "other";
        default: return "unknown";
    }
}

bool isToolKind(ItemKind k) {
    return k == ItemKind::Pickaxe || k == ItemKind::Axe || k == ItemKind::Shovel ||
           k == ItemKind::Hoe || k == ItemKind::Sword || k == ItemKind::Shears;
}

// 每种 Item* 只查一次名字（虚调用有成本，也有风险）
const ItemInfo &itemInfoOf(const void *item) {
    static ItemInfo empty{};
    if (!item) return empty;
    for (int i = 0; i < g_itemInfoCount; ++i) {
        if (g_itemInfo[i].item == item) return g_itemInfo[i];
    }
    ItemInfo info{};
    info.item = item;
    info.kind = ItemKind::Unknown;
    std::snprintf(info.name, sizeof(info.name), "?");

    // 名字（日志与兜底分类都要用）
    std::string nm = "?";
    if (void *fn = vtableEntry(const_cast<void *>(item), ItemDescriptionIdSlot)) {
        using DescriptionIdFn = const std::string &(*)(const void *);
        const std::string &raw = reinterpret_cast<DescriptionIdFn>(fn)(item);
        if (raw.size() <= 128) nm = normalizeName(raw);
    }
    std::snprintf(info.name, sizeof(info.name), "%s", nm.c_str());

    // ① 引擎标签（权威）
    const char *src = "name";
    int tagCount = 0;
    auto tagHit = [&](std::uint64_t h) { return itemHasTag(item, h, &tagCount); };
    if (tagHit(kTagFood)) {
        info.kind = ItemKind::Food;
        src = "tag:is_food";
    } else if (tagHit(kTagPickaxe)) {
        info.kind = ItemKind::Pickaxe;
        src = "tag:is_pickaxe";
    } else if (tagHit(kTagAxe)) {
        info.kind = ItemKind::Axe;
        src = "tag:is_axe";
    } else if (tagHit(kTagShovel)) {
        info.kind = ItemKind::Shovel;
        src = "tag:is_shovel";
    } else if (tagHit(kTagHoe)) {
        info.kind = ItemKind::Hoe;
        src = "tag:is_hoe";
    } else if (tagHit(kTagSword)) {
        info.kind = ItemKind::Sword;
        src = "tag:is_sword";
    } else if (tagHit(kTagTool)) {
        info.kind = ItemKind::Other;
        src = "tag:is_tool";
    } else {
        // ② 标签表不可用 / 没有相关标签 → 按名字兜底
        info.kind = classifyName(nm);
    }
    if (g_itemInfoCount < 192) {
        g_itemInfo[g_itemInfoCount++] = info;
        logLine('I', "[cls] item=%p name=%s kind=%s via=%s tags=%d", item, info.name,
                kindName(info.kind), src, tagCount);
        return g_itemInfo[g_itemInfoCount - 1];
    }
    // 缓存满：放进静态兜底，绝不返回局部变量的引用
    static ItemInfo overflow{};
    overflow = info;
    return overflow;
}

void destroyStack(void *stack) {
    if (!stack) return;
    if (void *fn = vtableEntry(stack, 0)) reinterpret_cast<void (*)(void *)>(fn)(stack);
}

// 关闭 beginLegacy 返回的 scope guard。
//
// 【2026-12-12 修正，撤回 11-21 的"空实现"结论】
//
// 11-21 的崩溃不是"guard 不该关"，而是**读错了对象**：当时从 `guard+0x20` 取 callable
// 再查它的 vtable 槽 6。但 BeginLegacyRequest 的尾部是
//     str x19,[x19,#0x20]    ; guard+0x20 = guard 自己
//     mov w8,#1 ; strb w8,[x19,#0x30]
// 所以 guard+0x20 只是个自引用指针，它的首字不是 vtable → 槽 6 索引成野指针 → 闪退。
//
// 正确路径（InvSort 12.0.0 真机验收过的写法）：guard **自身**就是个 std::function 包装，
// `guard[0]` 是它的 vtable（26.62 0x13d22750 / 26.66 0x13d22c88，
// typeinfo = std::__function::__func<ItemStackNetManagerBase::tryBeginClientLegacyTransactionRequest(Player*)::$_0>），
// 槽 6 才是"销毁请求对象 + 清 netManager+0x50"的那个函数（26.62 0x10099380 / 26.66 0x100998b8，
// 函数体 ldp x8,x20,[x0,#8]; ldr x9,[x20,#0x18]; str wzr,[x8,#0x50]）。
//
// 为什么必须关：不关 → netManager+0x50（legacy request id）不清零、请求对象不释放，
// 客户端账本停在"有 legacy 请求在飞"，之后玩家的每一次 UI 移动都会被服务端/客户端账本
// 换回原位（= 用户报的"物品栏状态污染、移动后回弹"）。InvSort 的笔记把这句写死了：
// "不调用 → UI 移动一次后全部回弹（客户端/服务端账本卡死）。自动补货的 endGuard 是空实现，
// 这个坑是它的遗留。"
//
// 安全护栏（只做可证明安全的事）：vtable 指针必须落在模块内、槽 6 必须落在可执行代码段，
// 否则跳过并记一行日志，绝不盲跳。
void endGuard(Guard &guard) {
    const std::uintptr_t self = pladdr::detail::untag(&guard);
    std::uintptr_t vt = 0;
    std::memcpy(&vt, guard.bytes, sizeof vt);
    vt = pladdr::detail::untag(reinterpret_cast<const void *>(vt));
    if (!vt || !pladdr::readable(reinterpret_cast<const void *>(vt), 7 * 8)) {
        logLine('W', "guard close skipped: vtable %p unreadable", reinterpret_cast<void *>(vt));
        return;
    }
    std::uintptr_t fn = 0;
    std::memcpy(&fn, reinterpret_cast<const void *>(vt + 6 * 8), sizeof fn);
    fn = pladdr::detail::untag(reinterpret_cast<const void *>(fn));
    // 槽 6 必须是 libminecraftpe 代码段里的函数；不是就说明这不是我们认的那个 guard
    if (!fn || !pladdr::inModule(reinterpret_cast<const void *>(fn))) {
        logLine('W', "guard close skipped: slot6 %p not in module", reinterpret_cast<void *>(fn));
        return;
    }
    using CloseFn = void (*)(void *);
    reinterpret_cast<CloseFn>(fn)(reinterpret_cast<void *>(self));
}

// 开一个 legacy 事务；成功时返回 true 并回填 requestId。
bool openLegacy(void *player, Guard &guard, int &requestId) {
    void *netManager = field<void *>(player, layout().playerNetManager);
    if (!netManager || !looksLikeHeap(netManager)) {
        logLine('W', "no item stack net manager");
        return false;
    }
    auto enabled = reinterpret_cast<NetQueryFn>(vtableEntry(netManager, NetManagerEnabledSlot));
    if (!enabled || !enabled(netManager)) {
        logLine('W', "this server turns the item request system off");
        return false;
    }
    if (field<void *>(player, layout().playerPendingTransaction)) return false;
    if (field<void *>(netManager, NetManagerOpenRequest)) return false;

    const int before = field<int>(netManager, NetManagerLegacyRequestId);
    guard = beginLegacy(player);
    requestId = field<int>(netManager, NetManagerLegacyRequestId);
    if (requestId == 0 || requestId == before) {
        logLine('W', "legacy request did not start (old=%d new=%d)", before, requestId);
        endGuard(guard);
        return false;
    }
    auto allowed = reinterpret_cast<NetQueryFn>(vtableEntry(netManager, NetManagerLegacyAllowedSlot));
    if (!allowed || !allowed(netManager)) {
        logLine('W', "legacy transactions not allowed right now");
        endGuard(guard);
        return false;
    }
    return true;
}

bool flushTransaction(void *player) {
    if (field<void *>(player, layout().playerPendingTransaction)) updateTransactions(player);
    return field<void *>(player, layout().playerPendingTransaction) == nullptr;
}

// 全背包快照的"有效"标志：事务写完后必须作废，否则下一 tick 的搬运识别拿旧快照比对。
// 定义必须早于 swapSlots/moveTotem（它们会写它）。
bool g_bagValid = false;

// 通用记账：给某个容器的某一格补一条 legacy action（不改容器，交给引擎应用）。
void recordSlotAction(void *player, std::uint8_t containerId, int slot, const std::byte *oldItem,
                      const std::byte *newItem) {
    alignas(16) std::byte action[ActionSize];
    std::memset(action, 0, ActionSize);
    action[ActionContainerId] = static_cast<std::byte>(containerId);
    setField<std::uint32_t>(action, ActionSlot, static_cast<std::uint32_t>(slot));
    // 恢复 2.5.0 的原始顺序（FromBase → ToBase → FromItem → ToItem）：
    // 2.6.x 改成"先 from 后 to"后副手写入开始闪退，先按原顺序排除这一项。
    copyItemBase(action + ActionFromBase, oldItem ? oldItem : newItem);
    copyItemBase(action + ActionToBase, newItem ? newItem : oldItem);
    copyItemStack(action + ActionFromItem, oldItem ? oldItem : newItem);
    copyItemStack(action + ActionToItem, newItem ? newItem : oldItem);
    addAction(static_cast<std::byte *>(player) + layout().playerTransactionManager, action, false);
    destroyAction(action);
}

// 副手记账：setOffhandSlot 不会自己记账，需要手工补一条 action。
void recordOffhandAction(void *player, const std::byte *oldItem, const std::byte *newItem) {
    recordSlotAction(player, ContainerIdOffhand, 0, oldItem, newItem);
}

// 把 slots[srcSlot] 与 slots[dstSlot] 互换（一次 legacy 事务）。
bool swapSlots(void *player, int dstSlot, int srcSlot, std::byte *dstStack, std::byte *srcStack) {
    Guard guard{};
    int requestId = 0;
    if (!openLegacy(player, guard, requestId)) return false;

    alignas(16) std::byte dstCopy[StackSize];
    alignas(16) std::byte srcCopy[StackSize];
    copyItemStack(dstCopy, dstStack);
    copyItemStack(srcCopy, srcStack);

    void *container = inventoryContainer(player);
    auto setItem = container
        ? reinterpret_cast<SetItemFn>(vtableEntry(container, ContainerSetItem))
        : nullptr;
    if (!setItem) {
        // 容器没了也**必须**关 guard：否则这个 legacy 请求永远挂着，账本卡死
        endGuard(guard);
        destroyStack(dstCopy);
        destroyStack(srcCopy);
        logLine('W', "restock aborted: container/setItem gone (guard closed)");
        return false;
    }
    // 两格互换：引擎的 setItem 在 legacy 事务里会自动记账
    setItem(container, dstSlot, srcCopy);
    setItem(container, srcSlot, dstCopy);
    const bool ok = flushTransaction(player);
    endGuard(guard);
    destroyStack(dstCopy);
    destroyStack(srcCopy);

    // 事务写完后背包内容已经变了，旧快照（g_bag）不再代表"上一 tick"。
    // 不作废的话，下一 tick 的"搬运识别"会拿事务前的快照去比，把这次补货误判成
    // "玩家把物品搬走了"，从而不再补第二格；更糟的是把快照与真实状态长期错位。
    g_bagValid = false;

    if (!ok) logLine('W', "restock transaction stayed unbalanced");
    else {
        g_pendingForHook.store(true);
        g_pendingId.store(requestId);
        g_responseSeen.store(false);
    }
    return ok;
}

// 把 slots[slot] 的图腾搬到空副手。
// 逐步骤打日志：万一崩，最后一条就是崩点（logLine 每次 fclose，落盘可靠）。
bool moveTotem(void *player, int slot, std::byte *totemStack, const void *offhand) {
    alignas(16) std::byte oldOffhand[StackSize];
    alignas(16) std::byte totemCopy[StackSize];
    copyItemStack(oldOffhand, offhand);
    copyItemStack(totemCopy, totemStack);

    Guard guard{};
    int requestId = 0;
    if (!openLegacy(player, guard, requestId)) {
        destroyStack(oldOffhand);
        destroyStack(totemCopy);
        return false;
    }

    bool ok = true;
    g_step.store(1);
    auto setOffhand = reinterpret_cast<SetOffhandFn>(vtableEntry(player, PlayerSetOffhandSlot));
    void *container = inventoryContainer(player);
    auto setItem = container
        ? reinterpret_cast<SetItemFn>(vtableEntry(container, ContainerSetItem))
        : nullptr;
    if (!setOffhand || !setItem) {
        ok = false;
        logLine('W', "offhand aborted: setOffhand=%p setItem=%p (guard still closed)",
                reinterpret_cast<void *>(setOffhand), reinterpret_cast<void *>(setItem));
    } else {
        // 与 2.5.0（验收可用）完全一致的顺序：setOffhandSlot → 记账 → setItem。
        // 2.8.1 曾把记账提到 setOffhand 之前，实测仍崩，现恢复原顺序。
        g_step.store(3);
        traceStep("offhand:setOffhand");
        setOffhand(player, totemCopy);
        g_step.store(5);
        traceStep("offhand:record");
        recordOffhandAction(player, oldOffhand, totemCopy);
        g_step.store(7);
        traceStep("offhand:setItem");
        setItem(container, slot, oldOffhand);
        g_step.store(9);
        traceStep("offhand:flush");
        ok = flushTransaction(player);
        traceStep("offhand:flushed", ok ? 1 : 0);
        g_step.store(10);
    }
    g_step.store(11);
    traceStep("offhand:endGuard");
    endGuard(guard);
    traceStep("offhand:done");
    g_bagValid = false;   // 副手事务同样改变了背包内容，旧快照作废
    g_step.store(12);
    g_step.store(13);
    destroyStack(oldOffhand);
    destroyStack(totemCopy);
    g_step.store(14);

    if (!ok) logLine('W', "totem transaction failed");
    else {
        g_pendingForHook.store(true);
        g_pendingId.store(requestId);
        g_responseSeen.store(false);
        logLine('I', "totem slot %d -> offhand (request %d)", slot, requestId);
    }
    return ok;
}

// ---------------------------------------------------------------------------
// 界面门控：只在"正常游戏界面"（没有打开物品栏/箱子/菜单）时补货。
//
// 为什么需要：玩家拖动物品时，那件事的两端（源格清空、目标格出现）**不在同一个 tick**，
// 单靠背包快照比对识别不出"这是搬运"，补货就会把物品拉回原位。
// 而任何拖动物品都必须先打开界面 —— 所以直接以"界面是否打开"为准最稳。
//
// 数据来源：preloader 导出的两个 JNI 函数（反汇编确认它们完全忽略入参，
// 只读内部标志位并返回 0/1）：
//   Java_..._PreloaderInput_nativeIsHudScreenOpen  → 当前界面是不是 HUD
//   Java_..._PreloaderInput_nativeIsShowingMenu    → 是否在菜单里
// ---------------------------------------------------------------------------
using JniBoolFn = unsigned char (*)(void *, void *);
JniBoolFn g_isHudOpen = nullptr;
JniBoolFn g_isMenuOpen = nullptr;
bool g_uiGateTried = false;

void resolveUiGate() {
    if (g_uiGateTried) return;
    g_uiGateTried = true;
    void *h = dlopen("libpreloader.so", RTLD_NOW | RTLD_NOLOAD);
    if (!h) h = dlopen("libpreloader-1.5.16.so", RTLD_NOW | RTLD_NOLOAD);
    auto sym = [h](const char *name) -> void * {
        void *addr = dlsym(RTLD_DEFAULT, name);   // 启动器可能是 RTLD_LOCAL
        if (!addr && h) addr = dlsym(h, name);
        return addr;
    };
    g_isHudOpen = reinterpret_cast<JniBoolFn>(
        sym("Java_org_levimc_launcher_preloader_PreloaderInput_nativeIsHudScreenOpen"));
    g_isMenuOpen = reinterpret_cast<JniBoolFn>(
        sym("Java_org_levimc_launcher_preloader_PreloaderInput_nativeIsShowingMenu"));
    if (h) dlclose(h);
    logLine('I', "[ui] gate hud=%p menu=%p (guard=%d)", reinterpret_cast<void *>(g_isHudOpen),
            reinterpret_cast<void *>(g_isMenuOpen), g_uiGuard.load() ? 1 : 0);
}

bool inGameplayUi() {
    if (!g_uiGuard.load()) return true;
    if (!g_uiGateTried) resolveUiGate();
    if (g_isHudOpen && !g_isHudOpen(nullptr, nullptr)) return false;
    if (g_isMenuOpen && g_isMenuOpen(nullptr, nullptr)) return false;
    return true;
}

// ---------------------------------------------------------------------------
// 本地世界 / 服务器 判定
//
// 依据（26.62 反汇编，2026-11-17）：Level 建立连接时走一个连接器工厂
//   ldrh w8,[x1]        ; 连接器类型
//   cmp  w8,#4 ; b.eq   ; 另一种（远端那一支）
//   cbnz w8,<generic>   ; 其它类型
//   b <LocalConnector 构造>       ; type == 0 → LocalConnector
// 所以 factory 收到的 type：0 = 本地世界（集成服务端），非 0 = 远端连接。
// 工厂在进世界时调用，之后就不再变；换世界/换服务器会再调一次，所以每次覆盖。
//
// 分支策略（见 Variant.hpp）：**不做服务器门控**。世界类型只用于日志与自检
// （`[selfcheck] net=local|remote|unknown`），不再影响是否动作。
// 副手补货两条分支都保留；nototem 分支只是把"图腾"从候选里剔除（kAllowTotemRefill=false）。
// ---------------------------------------------------------------------------
const char *netKindName(NetKind k) {
    switch (k) {
        case NetKind::Local: return "local";
        case NetKind::Remote: return "remote";
        default: return "unknown";
    }
}

// 两个发行分支都不限制场景：这里恒为 true，保留函数是为了日志/自检读起来一致。
bool netMovementAllowed() { return true; }

void logNetState(const char *why) {
    logLine('I', "[net] %s -> %s; branch=%s auto move=%s", why,
            netKindName(static_cast<NetKind>(g_netKind.load())), kVariant,
            netMovementAllowed() ? "on" : "off");
}

void recordConnectorType(unsigned type) {
    const auto before = static_cast<NetKind>(g_netKind.load());
    const auto now = (type == 0) ? NetKind::Local : NetKind::Remote;
    g_netKind.store(static_cast<int>(now));
    char why[48];
    std::snprintf(why, sizeof(why), "connector type=%u", type);
    if (before != now) logNetState(why);
    else logLine('I', "[net] %s (kind unchanged)", why);
}

// 模块基址（只算一次）：给"vtable rva"判断用。锚点取已解析的 NormalTick。
std::uintptr_t moduleBase() {
    static std::atomic<std::uintptr_t> cached{0};
    if (const auto v = cached.load(std::memory_order_relaxed)) return v;
    Dl_info info{};
    void *anchor = reinterpret_cast<void *>(sig::get(sig::Id::NormalTick));
    std::uintptr_t base = 0;
    if (anchor && dladdr(anchor, &info) && info.dli_fbase) {
        base = reinterpret_cast<std::uintptr_t>(info.dli_fbase);
    }
    cached.store(base, std::memory_order_relaxed);
    return base;
}

// 兜底信号：正常游戏里只有本地世界才可能有**服务端玩家**（集成服务端同进程）。
// 我们的 NormalTick 钩子若收到 ServerPlayer 的 tick，就足以证明是本地世界。
// 只往上抬：判到 remote 之后又被它纠正时打一行日志，方便排查。
constexpr std::uintptr_t kServerPlayerVtableRvas[] = {0x13C7C690, 0x13C79E80};   // 26.62

void noteServerPlayerTick(void *player) {
    const std::uintptr_t base = moduleBase();
    if (!base) return;
    const std::uintptr_t vt = field<std::uintptr_t>(player, 0) & 0x00FFFFFFFFFFFFFFULL;
    if (vt < base) return;
    const std::uintptr_t rva = vt - base;
    for (const std::uintptr_t candidate : kServerPlayerVtableRvas) {
        if (rva != candidate) continue;
        const auto before = static_cast<NetKind>(g_netKind.load());
        if (before != NetKind::Local) {
            g_netKind.store(static_cast<int>(NetKind::Local));
            logNetState(before == NetKind::Unknown ? "ServerPlayer tick"
                                                   : "ServerPlayer tick (overrode remote)");
        }
        return;
    }
}

// 一次性自检：把"读路径到底通不通"用一行日志说清（2026-11-17 的教训——
// 地址判据把合法指针拒掉时，现场日志只能看出"没动作"，看不出是哪一环）。
void logSelfCheck(void *player) {
    const void *proxy = field<const void *>(player, layout().playerInventory);
    void *container = inventoryContainer(player);
    const void *netMgr = field<const void *>(player, layout().playerNetManager);
    std::size_t count = 0;
    (void)mainSlots(player, count);
    logLine('I', "[selfcheck] base=0x%zx proxy=%p container=%p netmgr=%p slots=%u net=%s move=%s",
            static_cast<std::size_t>(moduleBase()), proxy, container, netMgr,
            static_cast<unsigned>(count),
            netKindName(static_cast<NetKind>(g_netKind.load())),
            netMovementAllowed() ? "on" : "off");
}

// 连接器工厂的 detour：只读 [x1] 那个类型值，不碰返回值，不丢调用。
long connectorFactoryDetour(void *owner, const void *typeArg, void *a2, void *a3, void *out) {
    if (typeArg && readable(typeArg)) {
        const unsigned type = *reinterpret_cast<const std::uint16_t *>(typeArg);
        if (type <= 8) recordConnectorType(type);
        else logLine('W', "[net] unexpected connector type=%u; ignored", type);
    }
    if (originalConnectorFactory) return originalConnectorFactory(owner, typeArg, a2, a3, out);
    return 0;
}

// 每格的热键栏快照：只记"有货 + Item*"，不做任何虚调用
struct SlotSnap {
    bool occupied = false;
    const void *item = nullptr;
    ItemKind kind = ItemKind::Unknown;   // 变空后用来找"同类"替代品
    char name[48] = {};
    long long emptySinceMs = 0;
};
SlotSnap g_hotbar[HotbarSlots];

// 全背包逐格快照（36 格）：只用来识别"这一格是被玩家搬走的，不是用掉的"。
// 识别方法：某格刚变空，而**另一格在同一 tick 里刚出现同一个物品** → 是搬运，不是消耗。
struct BagSnap {
    const void *item = nullptr;
    int count = 0;
};
BagSnap g_bag[MainSlots];

int stackCount(const void *stack) {
    if (!stack) return 0;
    return static_cast<int>(field<std::uint8_t>(stack, StackCount));
}

int g_tickCounter = 0;

std::atomic<long long> g_lastAttackMs{0};
std::atomic<const void *> g_lastAttackTarget{nullptr};

using AttackFn = bool (*)(void *gameMode, void *target, int a2, void *a3);
AttackFn originalAttack = nullptr;

long long g_lastBagChangeMs = 0;   // 背包最后一次变化（任何格子）的时间

long long nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}


// ---------------------------------------------------------------------------
// 按准星目标自动切工具 / 切武器（2026-11-20，v2.2）
//
// 链路（全部有出处，见 项目/逆向笔记/自动穿换装备-方案-20261119.md）：
//   player -RTTI找Level→ Level -vtable[0xA80/8]→ HitResult
//     · type==0 方块 → BlockSource::getBlock → ItemStackFromBlock → 名字 → 工具种类
//     · type==1 实体 → HitResult+0x38 = Actor* → RTTI 类名判敌对 → 武器种类
//   → 热键栏里挑**等级最高**的同类 → PlayerInventory::selectSlot 切格
//
// 三个可调项（Mod Menu）：总开关、指向怪物切武器、仅敌对生物；外加"手动切换后暂停"时长。
// 约束：不读护甲、不发库存事务、不改任何物品；只调 selectSlot（等于点一下热键栏）。
// ---------------------------------------------------------------------------
// 模块总开关（面板上的模块开关）：只控制"是否运行"，不改写各分项开关
std::atomic<bool> g_moduleEnabled{true};

std::atomic<bool> g_autoTool{false};
std::atomic<bool> g_autoWeapon{true};
std::atomic<bool> g_autoWeaponHostile{true};
// 是否对敌对生物切武器（autoWeaponHostile 在下面）

struct WorldFields {
    int level = -1;
    int dimension = -1;
    int blockSource = -1;
    bool tried = false;
};

// 读 Actor 的类别位掩码（uint32）。
// 26.70 起 RTTI 被剥离，旧代码那套"按 RTTI 类名判敌对"完全不可用；类别位是引擎
// 自己维护的权威分类（真机标定：Warden 0x00080006 / 玩家 0x00000003 → bit2 = 敌对）。
// 读不到（0）则退回"不判定敌对"（fail-open），绝不会把普通生物误当敌对去打。
bool actorIsHostile(const void *actor) {
    if (!actor || !readable(actor)) return false;
    const std::uint32_t cats = field<std::uint32_t>(actor, layout().actorCategories);
    return (cats & ActorCategoryMonster) != 0;
}


// Itanium ABI：vtable[-1] = typeinfo；typeinfo+8 = **指向名字字符串的指针**（不是内联串）
std::string classNameOf(const void *p) {
    if (!readable(p)) return {};
    const std::uintptr_t vtable = field<std::uintptr_t>(p, 0) & 0x00FFFFFFFFFFFFFFULL;
    if (!vtable || vtable < 0x1000 || !readable(reinterpret_cast<const void *>(vtable - 8))) return {};
    const std::uintptr_t ti = field<std::uintptr_t>(reinterpret_cast<const void *>(vtable - 8), 0);
    if (!ti || !readable(reinterpret_cast<const void *>(ti + 8))) return {};
    const std::uintptr_t namePtr = field<std::uintptr_t>(reinterpret_cast<const void *>(ti + 8), 0);
    if (!namePtr || !readable(reinterpret_cast<const void *>(namePtr))) return {};
    const char *s = reinterpret_cast<const char *>(namePtr);
    int len = 0;
    int digits = 0;
    while (digits < 3 && s[digits] >= '0' && s[digits] <= '9' && digits < 3) {
        len = len * 10 + (s[digits] - '0');
        ++digits;
    }
    if (len <= 0 || len > 160 || !pladdr::readable(s + digits, static_cast<std::size_t>(len))) return {};
    return std::string(s + digits, static_cast<std::size_t>(len));
}

// 在对象区间里按 RTTI 类名后缀找字段偏移（版本漂移也不写死）
int findFieldOffset(const void *obj, std::size_t from, std::size_t to, const char *suffix) {
    const std::size_t n = std::strlen(suffix);
    for (std::size_t off = from; off + 8 <= to; off += 8) {
        const char *at = reinterpret_cast<const char *>(obj) + off;
        if (!readable(at)) continue;
        std::uintptr_t v = 0;
        std::memcpy(&v, at, sizeof v);
        if (!v) continue;
        const std::string cls = classNameOf(reinterpret_cast<const void *>(v));
        if (cls.size() >= n && cls.compare(cls.size() - n, n, suffix) == 0) return static_cast<int>(off);
    }
    return -1;
}

// 工具等级：木 1 < 石 2 < 铁 3 < 金 4 < 钻石 5 < 下界合金 6（同类里挑最高）
int tierOf(const std::string &n) {
    if (containsWord(n, "netherite")) return 6;
    if (containsWord(n, "diamond")) return 5;
    if (containsWord(n, "gold")) return 4;
    if (containsWord(n, "iron")) return 3;
    if (containsWord(n, "stone")) return 2;
    if (containsWord(n, "wood")) return 1;
    return 0;
}

// 方块名 → 需要的工具种类。顺序：剪刀 → 锄 → 镐 → 斧 → 锹（先特例，后泛化）
ItemKind toolForBlock(const std::string &n) {
    // 2026-11-20 修 bug：`grass_block` 被切成了剪刀。
    // 根因：剪刀表里有个泛化词 "grass"，而 "grass_block" 含 "grass"，且剪刀最先匹配。
    // 结构性修法：**整块类方块（名字以 _block 结尾）不参与剪刀匹配**——剪刀只作用于
    // 植物/织物这类"非整块"目标；同时把剪刀表里的泛化 "grass" 换成具体植物名。
    const bool isFullBlock = n.size() >= 6 && n.compare(n.size() - 6, 6, "_block") == 0;
    static const char *kShears[] = {"leaves", "wool",     "vine",     "cobweb",   "web",
                                    "fern",   "short_grass", "tall_grass", "seagrass", "kelp",
                                    "lily_pad", "moss_carpet", "hanging_roots", "glow_lichen",
                                    "dead_bush", "bush",    "pale_hanging_moss", "sweet_berry_bush"};
    static const char *kHoe[] = {"hay_block", "dried_kelp_block", "nether_wart_block", "warped_wart_block",
                                 "shroomlight", "sponge", "moss_block", "sculk", "target",
                                 "pitcher", "torchflower", "creaking_heart", "resin"};
    static const char *kPick[] = {"stone", "ore", "deepslate", "granite", "diorite", "andesite",
                                  "netherrack", "obsidian", "quartz", "brick", "terracotta", "concrete",
                                  "coal", "copper", "lapis", "redstone", "amethyst", "tuff", "calcite",
                                  "basalt", "blackstone", "furnace", "anvil", "rail", "spawner",
                                  "prismarine", "purpur", "shulker", "glazed", "crying_obsidian",
                                  "iron_block", "gold_block", "diamond_block", "emerald_block",
                                  "netherite_block", "resin_block", "chain", "hopper", "cauldron",
                                  "piston", "observer", "beacon", "lodestone", "bell", "stonecutter",
                                  "grindstone", "smoker", "blast_furnace", "lantern", "campfire_log"};
    static const char *kAxe[] = {"log", "plank", "wood", "fence", "door", "stairs", "slab", "table",
                                 "chest", "barrel", "bookshelf", "ladder", "sign", "boat", "trapdoor",
                                 "button", "pressure_plate", "mushroom_block", "stem", "hyphae",
                                 "noteblock", "jukebox", "lectern", "composter", "beehive", "bee_nest",
                                 "campfire", "bamboo", "mangrove_roots", "muddy_mangrove", "scaffolding",
                                 "cartography", "fletching", "smithing", "loom", "carpet", "banner",
                                 "wooden", "crimson", "warped_nylium"};
    static const char *kShovel[] = {"dirt", "grass_block", "sand", "gravel", "clay", "snow", "soul_sand",
                                    "soul_soil", "podzol", "mud", "farmland", "path", "mycelium",
                                    "concrete_powder", "rooted_dirt", "dirt_with_roots", "suspicious"};
    // 剪刀：整块类方块一律跳过（这修掉 grass_block 被误判的问题）
    if (!isFullBlock) {
        for (const char *k : kShears) if (containsWord(n, k)) return ItemKind::Shears;
    }
    for (const char *k : kHoe) if (containsWord(n, k)) return ItemKind::Hoe;
    for (const char *k : kPick) if (containsWord(n, k)) return ItemKind::Pickaxe;
    for (const char *k : kAxe) if (containsWord(n, k)) return ItemKind::Axe;
    for (const char *k : kShovel) if (containsWord(n, k)) return ItemKind::Shovel;
    return ItemKind::Unknown;
}

using GetHitResultFn = void *(*)(void *level);
using GetBlockFn = void *(*)(void *blockSource, const void *pos);
using StackFromBlockFn = void *(*)(void *dst, const void *block, int count, const void *tag);
using SelectSlotFn = bool (*)(void *inv, int slot, unsigned char containerId);

// 在热键栏里挑"需要种类里等级最高"的一格；找不到返回 -1
int pickBestSlot(std::byte *slots, std::size_t count, ItemKind need) {
    int best = -1;
    int bestTier = -1;
    for (int j = 0; j < static_cast<int>(HotbarSlots) && j < static_cast<int>(count); ++j) {
        const void *it = itemOf(slots + static_cast<std::size_t>(j) * StackSize);
        if (!it) continue;
        const ItemInfo &inf = itemInfoOf(it);
        if (inf.kind != need) continue;
        const int t = tierOf(normalizeName(inf.name));
        if (t > bestTier) { bestTier = t; best = j; }
    }
    return best;
}

void maybeAutoTool(void *player, std::byte *slots, std::size_t count) {
    if (!g_autoTool.load()) return;
    const long long now = nowMs();

    static WorldFields wf;
    static void *getHit = nullptr;
    void *getBlock = reinterpret_cast<void *>(sig::get(sig::Id::BlockSourceGetBlock));
    void *fromBlock = reinterpret_cast<void *>(sig::get(sig::Id::ItemStackFromBlock));
    void *selectSlot = reinterpret_cast<void *>(sig::get(sig::Id::SelectSlot));
    if (!getBlock || !fromBlock || !selectSlot) return;

    if (!wf.tried) {
        wf.tried = true;
        // 固定偏移（两构建各自已反汇编核对；26.70 RTTI 剥离后无法再按类名扫）。
        // 旧构建上先做一次"按 RTTI 后缀扫"当兜底校验：扫不到就退回固定值，
        // 这样万一以后 26.62/26.66 的布局再漂移，日志能直接看出来。
        wf.level = static_cast<int>(PlayerLevel);
        wf.dimension = static_cast<int>(PlayerDimension);
        wf.blockSource = static_cast<int>(DimensionBlockSource);
        if (!sig::isBuild2670()) {
            const int lv = findFieldOffset(player, 0x100, 0x400, "Level");
            const int dm = findFieldOffset(player, 0x100, 0x400, "Dimension");
            if (lv >= 0) wf.level = lv;
            if (dm >= 0) wf.dimension = dm;
            if (dm >= 0) {
                void *dim = field<void *>(player, static_cast<std::size_t>(dm));
                if (dim && readable(dim)) {
                    const int bs = findFieldOffset(dim, 0, 0x400, "BlockSource");
                    if (bs >= 0) wf.blockSource = bs;
                }
            }
        }
        const bool ok = wf.level >= 0 && wf.dimension >= 0 && wf.blockSource >= 0;
        logLine(ok ? 'I' : 'W', "[tool] level@0x%x dim@0x%x blockSource@0x%x (build=%s)", wf.level,
                wf.dimension, wf.blockSource, sig::isBuild2670() ? "26.70" : "26.62/26.66");
        char b[160];
        std::snprintf(b, sizeof b, "[tool] armed level=%d dim=%d bs=%d build=%s", wf.level,
                      wf.dimension, wf.blockSource, sig::isBuild2670() ? "26.70" : "26.62/26.66");
        diagAppend(b);
    }
    if (wf.level < 0 || wf.dimension < 0 || wf.blockSource < 0) return;

    void *inv = field<void *>(player, layout().playerInventory);
    if (!inv || !readable(inv)) return;
    const int selected = field<int>(inv, 0x10);
    if (selected < 0 || selected >= static_cast<int>(HotbarSlots)) return;

    void *level = field<void *>(player, static_cast<std::size_t>(wf.level));
    if (!level || !readable(level)) return;
    if (!getHit) {
        const std::uintptr_t vt = field<std::uintptr_t>(level, 0) & 0x00FFFFFFFFFFFFFFULL;
        if (!vt || !readable(reinterpret_cast<const void *>(vt + LevelVtableHitResultSlot))) return;
        getHit = field<void *>(reinterpret_cast<const void *>(vt + LevelVtableHitResultSlot), 0);
        if (!getHit || !pladdr::readable(getHit, 8)) { getHit = nullptr; return; }
        const auto *code = reinterpret_cast<const std::uint32_t *>(getHit);
        if ((code[0] & 0xFFC003FFu) != 0xF9400000u || code[1] != 0xD65F03C0u) {
            logLine('W', "[tool] getHitResult 形态异常(%p)，自动切工具停用", getHit);
            g_autoTool.store(false);
            getHit = nullptr;
            return;
        }
    }
    const void *hit = reinterpret_cast<GetHitResultFn>(getHit)(level);
    if (!hit || !pladdr::readable(hit, 0x50)) return;
    const std::uint32_t hitType = field<std::uint32_t>(hit, 0x18);
    const char *pos = reinterpret_cast<const char *>(hit) + 0x20;
    const int *posI = reinterpret_cast<const int *>(pos);

    if (hitType != 0 && hitType != 1) return;

    ItemKind need = ItemKind::Unknown;
    std::string what = "?";

    if (hitType == 0) {
        void *dim = field<void *>(player, static_cast<std::size_t>(wf.dimension));
        if (!dim || !readable(dim)) return;
        void *bs = field<void *>(dim, static_cast<std::size_t>(wf.blockSource));
        if (!bs || !readable(bs)) return;
        void *block = reinterpret_cast<GetBlockFn>(getBlock)(bs, pos);
        if (!block || !readable(block)) return;
        std::byte buf[StackSize] = {};
        reinterpret_cast<StackFromBlockFn>(fromBlock)(buf, block, 1, nullptr);
        const void *bItem = itemOf(buf);
        if (!bItem) { destroyStack(buf); return; }
        what = normalizeName(itemInfoOf(bItem).name);

        destroyStack(buf);
        need = toolForBlock(what);
        // 2026-11-20 实测（MCP 读 GameMode）：`GameMode+0x10` = 当前破坏目标 BlockPos（松开不清空），
        // `GameMode+0x24`(float) = 每 tick 的破坏进度（挖掘时 >0，松开立刻归 0）。
        // → "正在挖这个方块" = 目标坐标等于准星方块，且进度 > 0。只有这种时刻才切工具。
        void *gm = field<void *>(player, layout().playerGameMode);
        bool mining = false;
        float prog = 0.f;
        if (gm && readable(gm)) {
            const int *gp = reinterpret_cast<const int *>(reinterpret_cast<const char *>(gm) + 0x10);
            prog = field<float>(gm, 0x24);
            mining = gp[0] == posI[0] && gp[1] == posI[1] && gp[2] == posI[2] && prog > 1e-6f;
        }
        if ((g_tickCounter % 40) == 0) {
            char b[224];
            std::snprintf(b, sizeof b, "[tool] block=%s need=%s mining=%d prog=%.3f", what.c_str(),
                          kindName(need), mining ? 1 : 0, static_cast<double>(prog));
            diagAppend(b);
        }
        // 2026-11-20 用户要求：**完全去掉"目标变化才决策"机制**。
        // 现在只要"正在挖这个方块"就每 tick 判一次；松手/换方块立刻停止。
        if (!mining) return;
    } else {
        // 实体：+0x38/+0x40 是弱引用内部结构（2026-11-20 实测**不是** Actor：字段与 Actor 布局不符、
        // 非多态、内存里含 "MinecraftRegistry0"）。但 +0x2C 的命中点是准确的。
        // 做法：拿命中点 → 拉附近 actor → 谁的 AABB 包住这个点就是它 → RTTI 类名判敌对。
        float hp[3];
        std::memcpy(hp, reinterpret_cast<const char *>(hit) + 0x2C, sizeof hp);
        const void *ent = nullptr;
        if (void *fetch = reinterpret_cast<void *>(sig::get(sig::Id::FetchNearby))) {
            struct Entry { void *actor; float distance; float pad; };
            struct List { Entry *begin, *end, *cap; };
            struct V3 { float x, y, z; };
            V3 extent{8.f, 8.f, 8.f};
            auto list = reinterpret_cast<List (*)(void *, V3 *, int)>(fetch)(player, &extent, 1);
            if (list.begin && list.end && list.end >= list.begin) {
                std::size_t n = static_cast<std::size_t>(list.end - list.begin);
                if (n > 128) n = 128;
                float best = 1e9f;
                for (std::size_t i = 0; i < n; ++i) {
                    void *a = list.begin[i].actor;
                    if (!a || !readable(a)) continue;
                    const void *boxp = field<const void *>(a, layout().actorAabb);
                    if (!boxp || !pladdr::readable(boxp, 24)) continue;
                    float box[6];
                    std::memcpy(box, boxp, sizeof box);
                    const float eps = 0.15f;
                    if (hp[0] < box[0] - eps || hp[0] > box[3] + eps) continue;
                    if (hp[1] < box[1] - eps || hp[1] > box[4] + eps) continue;
                    if (hp[2] < box[2] - eps || hp[2] > box[5] + eps) continue;
                    const float dx = hp[0] - (box[0] + box[3]) * 0.5f;
                    const float dy = hp[1] - (box[1] + box[4]) * 0.5f;
                    const float dz = hp[2] - (box[2] + box[5]) * 0.5f;
                    const float d = dx * dx + dy * dy + dz * dz;
                    if (d < best) { best = d; ent = a; }
                }
            }
        }
        if (!ent) return;
        // 26.70：RTTI 已剥离，classNameOf 恒为空 → 用引擎类别位判敌对。
        // 旧构建保留类名（日志可读），敌对与否统一走类别位（两构建同一判据）。
        const std::string ec = sig::isBuild2670() ? std::string() : classNameOf(ent);
        const std::uint32_t cats = field<std::uint32_t>(ent, layout().actorCategories);
        what = ec.empty() ? std::string("entity") : ec;
        if (!g_autoWeapon.load()) return;
        // 2026-11-20：武器分支**完全由攻击驱动**（每次攻击后 800ms 内都判一次），
        // 目标变化机制已整体移除（用户要求）。
        {
            const long long since = nowMs() - g_lastAttackMs.load();
            if (since > 800) {
                static long long lastNote = 0;
                if (now - lastNote > 3000) {
                    lastNote = now;
                    char b[160];
                    std::snprintf(b, sizeof b, "[tool] entity=%s (kept: not attacking)",
                                  ec.empty() ? "?" : ec.c_str());
                    diagAppend(b);
                }
                return;
            }
        }
        if (g_autoWeaponHostile.load() && !actorIsHostile(ent)) {
            static long long lastNote = 0;
            if (now - lastNote > 3000) {
                lastNote = now;
                char b[160];
                std::snprintf(b, sizeof b, "[tool] entity=%s cat=0x%08x (kept: not hostile)",
                              ec.empty() ? "?" : ec.c_str(), cats);
                diagAppend(b);
            }
            return;
        }
        need = ItemKind::Sword;
    }
    if (need == ItemKind::Unknown) return;

    const int target = pickBestSlot(slots, count, need);
    const void *heldItem = itemOf(slots + static_cast<std::size_t>(selected) * StackSize);
    const ItemKind held = heldItem ? itemInfoOf(heldItem).kind : ItemKind::Unknown;
    if (target < 0 || target == selected) return;
    if (held == need && need != ItemKind::Sword) return;   // 已经是该类工具：不打断

    const bool ok = reinterpret_cast<SelectSlotFn>(selectSlot)(inv, target, 0);
    logLine(ok ? 'I' : 'W', "[tool] %s 需要 %s（手里 %s）→ 格 %d %s", what.c_str(), kindName(need),
            heldItem ? kindName(held) : "空", target, ok ? "ok" : "rejected");
}


void onPlayerTick(void *player) {
    // ---- 一次性诊断：每一处"提前返回"只打第一条，用来定位"进了世界却什么都没发生" ----
    // （正常工作时也只会各打一行，稳定后可删；不扫描内存、只读已有指针。）
    {
        static bool once = false;
        if (!once) {
            once = true;
            logLine('I', "[tick] first tick player=%p", player);
        }
    }
    if (!g_moduleEnabled.load()) return;   // 模块总开关关闭：一切功能停用（不动分项设置）
    if (!player || !readable(player)) {
        static bool once = false;
        if (!once) {
            once = true;
            logLine('W', "[tick] player unreadable (%p) - hooks see no usable player", player);
        }
        return;
    }
    if (!g_restock.load() && !g_totem.load() && !g_autoTool.load()) {
        static bool once = false;
        if (!once) {
            once = true;
            logLine('W', "[tick] both toggles off (restock/offhand), nothing to do");
        }
        g_bagValid = false;   // 关着不采样：下次开启别拿旧快照当"上一帧"
        return;
    }
    if (cooldown > 0) { --cooldown; return; }
    ++g_tickCounter;

    std::size_t count = 0;
    std::byte *slots = mainSlots(player, count);
    if (!slots || count == 0) {
        static bool once = false;
        if (!once) {
            once = true;
            logLine('W', "[tick] mainSlots failed (player=%p proxy=%p container=%p slots=%zu)", player,
                    field<void *>(player, layout().playerInventory), inventoryContainer(player), count);
        }
        return;
    }

    // 采集本 tick 的背包状态，并与上一 tick 对比（识别搬运）
    BagSnap prev[MainSlots];
    BagSnap cur[MainSlots];
    for (std::size_t j = 0; j < count && j < MainSlots; ++j) {
        const std::byte *stk = slots + j * StackSize;
        cur[j].item = itemOf(stk);
        cur[j].count = stackCount(stk);
        prev[j] = g_bag[j];
    }
    const bool havePrev = g_bagValid;
    if (havePrev) {
        for (std::size_t j = 0; j < count && j < MainSlots; ++j) {
            if (cur[j].item != prev[j].item || cur[j].count != prev[j].count) {
                g_lastBagChangeMs = nowMs();   // 有任何格子变了（拖动/拾取/使用）→ 记时刻
                break;
            }
        }
    }
    for (std::size_t j = 0; j < count && j < MainSlots; ++j) g_bag[j] = cur[j];
    g_bagValid = true;

    // 2026-11-20 根治"拖动时触发补货 → 幽灵物品"：
    // `Player+0x578` = 当前打开的**容器管理模型**（MCP 实测三态）：
    //   物品栏打开 → CraftingContainerManagerModel
    //   潜影盒/箱子打开 → ChestContainerManagerModel
    //   全部关闭 → 0
    // 只要它非空就说明有容器界面开着，玩家的一切物品变动都是 UI 操作 → 一律不补。
    // 这条是引擎自己的状态，不依赖启动器的 JNI 回调（那个才是偶发失效的根源）。
    if (field<void *>(player, layout().playerOpenContainerModel) != nullptr) {
        // 2026-11-20 用户方案：容器界面打开期间的一切操作都视为"玩家手动操作"。
        // 置标记，护甲补给在界面关闭后的第一轮看到它 → 该格视为玩家主动脱下，不补。
        for (auto &snap : g_hotbar) {
            snap.occupied = false;
            snap.item = nullptr;
            snap.emptySinceMs = 0;
        }
        return;
    }

    // 界面打开（物品栏/箱子/菜单）期间不补货：拖动就是这时候发生的。
    // 同时清掉"刚变空"状态，避免关掉界面后立刻把物品拉回去。
    if (!inGameplayUi()) {
        for (auto &snap : g_hotbar) {
            snap.occupied = false;
            snap.item = nullptr;
            snap.emptySinceMs = 0;
        }
        return;
    }

    // 2026-11-20：tick 级"事务在飞就跳过"闸暂时移除——它是 2.6.x 新增、且会让快照反复作废，
    // 可能造成连续重复发事务（副手写入闪退的可疑来源之一）。先排除它。
    // 兜底：还没确认本地世界时，看这 tick 是不是服务端玩家（只有本地世界才有）。
    if (static_cast<NetKind>(g_netKind.load()) != NetKind::Local) noteServerPlayerTick(player);

    {
        static bool once = false;
        if (!once) {
            once = true;
            logSelfCheck(player);
        }
    }

    // 按目标自动切工具（默认关；开关在 Mod Menu / cfg autoTool）
    maybeAutoTool(player, slots, count);

    // ---- 副手补货：盾牌 / 图腾（默认盾牌，两者互斥）----
    // 规则：
    //   · 优先放 offhandTotem 指定的那一种（默认盾牌）；
    //   · 指定的那种背包里没有、另一种有 → 用另一种（"背包内仅有其中一种"的例外）；
    //   · 两种都有 → 严格只用指定的一种，不会混放。
    if (g_totem.load() && (g_tickCounter & 3) == 0) {
        const void *offhand = readable(player) ? getOffhand(player) : nullptr;
        if (!offhand) {
            static bool once = false;
            if (!once) {
                once = true;
                logLine('W', "[offhand] getOffhand returned null (sig GetOffhandSlot=%p)",
                        reinterpret_cast<void *>(sig::get(sig::Id::GetOffhandSlot)));
            }
        }
        if (offhand && stackEmpty(offhand)) {
            // 按优先列表找：列表里第一种在背包里存在的物品胜出，只放一件。
            int src = -1;
            int kindIndex = -1;
            for (int n = 0; n < g_offhandKindCount && src < 0; ++n) {
                for (std::size_t i = 0; i < count; ++i) {
                    const void *item = itemOf(slots + i * StackSize);
                    if (!item) continue;
                    const ItemInfo &info = itemInfoOf(item);
                    // 【2026-12-12】副手不接受食物：26.66 里食物根本放不进副手，
                    // 强行 setOffhandSlot 只会被服务端拒绝、白白开一次事务（账本更容易卡）。
                    // 这里按**物品类型**拦，不按名字——旧 cfg 里写 "food" 也不会漏过去。
                    if (info.kind == ItemKind::Food) continue;
                    if (offhandNameMatches(info.name, g_offhandKinds[n])) {
                        src = static_cast<int>(i);
                        kindIndex = n;
                        break;
                    }
                }
            }
            if (src < 0) {
                static bool once = false;
                if (!once) {
                    once = true;
                    logLine('I', "[offhand] nothing matching in backpack (list[0]=%s, kinds=%d)",
                            g_offhandKindCount > 0 ? g_offhandKinds[0] : "(empty)",
                            g_offhandKindCount);
                }
            }
            if (src >= 0) {
                const char *kind = g_offhandKinds[kindIndex];
                if (g_dryRun.load()) {
                    logLine('I', "[dry] would move %s slot %d -> offhand", kind, src);
                    cooldown = 40;
                    return;
                }
                std::byte *srcStack = slots + static_cast<std::size_t>(src) * StackSize;
                if (field<void *>(player, layout().playerPendingTransaction) != nullptr) {
                    cooldown = 2;
                    return;   // 有事务在飞：下一 tick 再来（这不是人为延迟，是等引擎消化）
                }
                traceStep("offhand:exec", src, 0);
                if (moveTotem(player, src, srcStack, offhand)) {
                    cooldown = 10;
                    logLine('I', "offhand <- slot %d (%s, priority #%d)", src, kind, kindIndex + 1);
                } else {
                    cooldown = 20;
                }
                return;
            }
        }
    }

    // ---- 自动补货：热键栏某格刚变空 ----
    if (!g_restock.load()) return;
    const std::size_t hotbar = count < HotbarSlots ? count : HotbarSlots;
    const long long now = nowMs();
    const long long settle = g_settleMs.load();
    for (std::size_t i = 0; i < hotbar; ++i) {
        std::byte *stack = slots + i * StackSize;
        const void *item = itemOf(stack);
        SlotSnap &snap = g_hotbar[i];
        if (item) {
            const ItemInfo &info = itemInfoOf(item);
            snap.occupied = true;
            snap.item = item;
            snap.kind = info.kind;
            std::snprintf(snap.name, sizeof(snap.name), "%s", info.name);
            snap.emptySinceMs = 0;
            continue;
        }
        // 刚变空：只记时刻，不要清掉 occupied —— occupied 的含义是"这一格之前有货"，
        // 清掉它会让下面的补货分支永远进不去（2026-11-15 实测踩过）。
        if (snap.occupied && snap.emptySinceMs == 0) {
            snap.emptySinceMs = now;
            logLine('I', "hotbar slot %zu emptied", i);
        }
        if (snap.emptySinceMs == 0) continue;      // 这一格本来就没东西
        if (!snap.item) { snap.emptySinceMs = 0; continue; }
        if (now - snap.emptySinceMs < settle) continue;

        // 搬运识别：别的格子在这一 tick 里刚出现同一个物品 → 玩家自己搬的，不补货。
        if (havePrev) {
            int movedTo = -1;
            for (std::size_t j = 0; j < count; ++j) {
                if (j == i) continue;
                if (cur[j].item == snap.item &&
                    (prev[j].item != snap.item || cur[j].count > prev[j].count)) {
                    movedTo = static_cast<int>(j);
                    break;
                }
            }
            if (movedTo >= 0) {
                logLine('I', "slot %zu emptied but item moved to slot %d; not a restock", i,
                        movedTo);
                snap.emptySinceMs = 0;
                snap.occupied = false;
                snap.item = nullptr;
                continue;
            }
        }

        int source = -1;
        bool sameKind = false;
        // 源槽范围：默认只用背包（第 9 格往后）。
        // 从其它热键栏格取货会把两格来回换，产生"补货死循环"——所以默认关掉。
        const bool allowHotbarSrc = g_fromHotbar.load();
        auto inSourceRange = [&](std::size_t j) {
            if (j == i) return false;
            if (allowHotbarSrc) return true;
            return j >= HotbarSlots;
        };

        // ① 同款优先
        for (std::size_t j = 0; j < count; ++j) {
            if (!inSourceRange(j)) continue;
            if (itemOf(slots + j * StackSize) == snap.item) { source = static_cast<int>(j); break; }
        }
        // ② 同类：食物 ↔ 食物；同类工具（镐/斧/锹/锄/剑）不同材质也算
        if (source < 0 && g_matchCategory.load()) {
            for (std::size_t j = 0; j < count; ++j) {
                if (!inSourceRange(j)) continue;
                const void *cand = itemOf(slots + j * StackSize);
                if (!cand) continue;
                const ItemInfo &ci = itemInfoOf(cand);
                const bool food = snap.kind == ItemKind::Food && ci.kind == ItemKind::Food &&
                                  g_allowFood.load();
                const bool tool = isToolKind(snap.kind) && ci.kind == snap.kind &&
                                  g_allowTools.load();
                if (food || tool) {
                    source = static_cast<int>(j);
                    sameKind = true;
                    logLine('I', "category match: %s(%s) -> %s(%s)", snap.name,
                            kindName(snap.kind), ci.name, kindName(ci.kind));
                    break;
                }
            }
        }
        if (source < 0) {
            logLine('I', "no matching item left for hotbar slot %zu (was %s/%s); giving up", i,
                    snap.name, kindName(snap.kind));
            // 必须把 occupied 清零：否则"之前有货"一直成立，下一帧又会走一遍
            // "刚变空"分支 → 每 50ms 刷一条 hotbar slot N emptied（实测踩到，无限刷屏）。
            snap.occupied = false;
            snap.emptySinceMs = 0;
            snap.item = nullptr;
            continue;
        }
        if (g_dryRun.load()) {
            logLine('I', "[dry] would swap slot %zu <- slot %d%s", i, source,
                    sameKind ? " (same category)" : "");
            cooldown = 40;
            snap.emptySinceMs = 0;
            return;
        }
        const int src = source;
        if (swapSlots(player, static_cast<int>(i), src, stack,
                      slots + static_cast<std::size_t>(src) * StackSize)) {
            // 源格现在变空了，但那是我们换的，不是玩家用掉的 → 清掉它的"刚变空"状态
            if (src < static_cast<int>(HotbarSlots)) {
                g_hotbar[src].occupied = false;
                g_hotbar[src].item = nullptr;
                g_hotbar[src].emptySinceMs = 0;
            }
            logLine('I', "restock slot %zu <- slot %d%s", i, source,
                    sameKind ? " (same category)" : "");
            cooldown = 10;
        } else {
            ++failStreak;
            cooldown = 20 * (failStreak < 10 ? failStreak : 10);
        }
        snap.emptySinceMs = 0;
        return;
    }
}


// ---------------------------------------------------------------------------
// 崩溃取证（2026-11-20）：游戏"闪退"但没有 tombstone，先自己留痕。
//   · 装 SIGSEGV/SIGABRT/SIGBUS/SIGILL 处理器：把信号号、故障地址、PC/LR 写进 crashlog；
//   · 全局 g_step：每次可能危险的引擎调用前置位，崩溃时能看出停在哪一步；
//   · atexit：正常退出也会留一行，用来区分"被信号打死"和"被 exit() 掉"。
// ---------------------------------------------------------------------------
void crashWrite(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void crashWrite(const char *fmt, ...) {
    if (!g_crashPath[0]) return;
    const int fd = open(g_crashPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) {
        const std::size_t len = static_cast<std::size_t>(n) < sizeof buf ? static_cast<std::size_t>(n)
                                                                        : sizeof buf - 1;
        ssize_t ignored = write(fd, buf, len);
        (void)ignored;
    }
    close(fd);
}

void crashHandler(int sig, siginfo_t *si, void *uc) {
    const auto *u = static_cast<ucontext_t *>(uc);
    crashWrite("[crash] sig=%d code=%d addr=%p pc=%p lr=%p sp=%p step=%d(%s)\n", sig, si ? si->si_code : -1,
               si ? si->si_addr : nullptr, reinterpret_cast<void *>(u->uc_mcontext.pc),
               reinterpret_cast<void *>(u->uc_mcontext.regs[30]),
               reinterpret_cast<void *>(u->uc_mcontext.sp), g_step.load(), stepName(g_step.load()));
    signal(sig, SIG_DFL);
    raise(sig);
}

void exitNote() { crashWrite("[exit] normal exit, step=%d(%s)\n", g_step.load(), stepName(g_step.load())); }

void installCrashProbe(const std::string &logDir) {
    std::snprintf(g_crashPath, sizeof g_crashPath, "%s/autorestock_crash.log", logDir.c_str());
    struct sigaction sa {};
    sa.sa_sigaction = crashHandler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGILL}) sigaction(sig, &sa, nullptr);
    std::atexit(exitNote);
}

// ---------------------------------------------------------------------------
// 攻击判定（2026-11-20）：`GameMode::attack(Actor&)` 挂钩，只记"最近一次攻击时刻"。
// 用途：武器切换只在**攻击时**发生（用户要求），不再"准星指到生物就切"。
// 签名与 autoaim-dev 的 GameModeAttack 表值交叉一致（26.62 = 0x1009D290）。
// ---------------------------------------------------------------------------

bool attackDetour(void *gameMode, void *target, int a2, void *a3) {
    g_lastAttackMs.store(nowMs());
    g_lastAttackTarget.store(target);
    if (originalAttack) return originalAttack(gameMode, target, a2, a3);
    return false;
}

void tickDetour(void *player) {
    if (originalTick) originalTick(player);
    onPlayerTick(player);
}

void responseDetour(void *self, const void *responses) {
    if (responses) {
        const auto begin = field<std::uintptr_t>(responses, 0);
        const auto end = field<std::uintptr_t>(responses, sizeof(void *));
        if (begin && end >= begin && (end - begin) % ResponseStride == 0 &&
            (end - begin) / ResponseStride <= 64) {
            for (auto at = begin; at < end; at += ResponseStride) {
                const auto *entry = reinterpret_cast<const void *>(at);
                const int result = field<std::uint8_t>(entry, ResponseResult);
                const int id = field<int>(entry, ResponseRequestId);
                if (g_pendingForHook.load() && g_pendingId.load() == id) {
                    g_responseResult.store(result);
                    g_responseSeen.store(true);
                    g_pendingForHook.store(false);
                    failStreak = result == 0 ? 0 : failStreak + 1;
                    logLine(result == 0 ? 'I' : 'W', "server %s request %d (result %d)",
                            result == 0 ? "accepted" : "rejected", id, result);
                }
            }
        }
    }
    if (originalResponse) originalResponse(self, responses);
}

// 把当前优先列表拼回 "a,b,c"（写 cfg、打日志都用它）。
// 之前 seed 只写了第一项，导致 cfg 里的 offhandItems 退化成单元素，
// 下次启动读回来就丢了后面的候选（例如盾牌用完时不再回退图腾）。
std::string offhandKindsJoined() {
    std::string out;
    for (int i = 0; i < g_offhandKindCount; ++i) {
        if (i) out += ',';
        out += g_offhandKinds[i];
    }
    return out;
}

void setOffhandKinds(const char *list, bool allowTotem) {
    g_offhandKindCount = 0;
    if (!list) return;
    const char *p = list;
    while (*p && g_offhandKindCount < kMaxOffhandKinds) {
        const char *comma = std::strchr(p, ',');
        const std::size_t len = comma ? static_cast<std::size_t>(comma - p) : std::strlen(p);
        if (len > 0 && len < sizeof(g_offhandKinds[0])) {
            std::snprintf(g_offhandKinds[g_offhandKindCount], sizeof(g_offhandKinds[0]), "%.*s",
                          static_cast<int>(len), p);
            // 去空格
            char *dst = g_offhandKinds[g_offhandKindCount];
            while (*dst == ' ') ++dst;
            // nototem 分支：**预设项**里不接受图腾；自定义列表（allowTotem=true）不拦。
            if (!allowTotem && std::strstr(dst, "totem")) {
                static bool once = false;
                if (!once) {
                    once = true;
                    logLine('I', "[offhand] branch=%s drops \"totem\" (custom list still allows it)",
                            kVariant);
                }
                if (!comma) break;
                p = comma + 1;
                continue;
            }
            if (*dst) {
                std::memmove(g_offhandKinds[g_offhandKindCount], dst, std::strlen(dst) + 1);
                ++g_offhandKindCount;
            }
        }
        if (!comma) break;
        p = comma + 1;
    }
    logLine('I', "[offhand] priority list = %d kind(s): %s", g_offhandKindCount,
            g_offhandKindCount > 0 ? offhandKindsJoined().c_str() : "(empty)");
}

bool offhandNameMatches(const char *itemName, const char *key) {
    if (!itemName || !key || !*key) return false;
    if (std::strcmp(itemName, key) == 0) return true;
    return std::strstr(itemName, key) != nullptr;
}

bool applyKey(const std::string &k, const std::string &v) {
    const bool flag = v != "0" && v != "false";
    if (k == "restock") g_restock.store(flag);
    else if (k == "totem") g_totem.store(flag);
    else if (k == "offhand") g_totem.store(flag);
    else if (k == "settleMs") g_settleMs.store(std::atoi(v.c_str()));
    else if (k == "autoTool") g_autoTool.store(flag);
    else if (k == "autoWeapon") g_autoWeapon.store(flag);
    else if (k == "autoWeaponHostile") g_autoWeaponHostile.store(flag);
    else if (k == "dryRun") g_dryRun.store(flag);
    else if (k == "module:AutoRestock") g_moduleEnabled.store(flag);
    else if (k == "match") g_matchCategory.store(v != "exact" && v != "0" && v != "false");
    else if (k == "food") g_allowFood.store(flag);
    else if (k == "tools") g_allowTools.store(flag);
    else if (k == "fromHotbar") g_fromHotbar.store(flag);
    else if (k == "uiGuard") g_uiGuard.store(flag);
    else if (k == "offhandTotem") {
        // 旧键：图腾优先 / 盾牌优先。nototem 分支里图腾不进候选，两种都退化成 shield。
        if (kAllowTotemRefill) setOffhandKinds(flag ? "totem,shield" : "shield,totem", true);
        else setOffhandKinds("shield", kAllowTotemRefill);
    }
    else if (k == "offhandItems") {
        // 只有"副手物品=自定义"时才让列表生效，避免旧 cfg 里的列表盖掉预设（用户实测踩到）
        const int pick = std::atoi(cfgValue("offhandPick", "0").c_str());
        const bool custom = kAllowTotemRefill ? (pick == 5) : (pick == 4 || pick == 5);
        if (custom) {
            setOffhandKinds(v.c_str(), true);   // 自定义：不拦图腾
        } else {
            logLine('I', "[offhand] custom list ignored (offhandPick=%d is a preset)", pick);
        }
    }
    else if (k == "offhandPick") {
        const int n = std::atoi(v.c_str());
        // "自定义"：把 cfg 里的 offhandItems 原样载入（**这一路允许图腾**）
        auto applyCustomList = []() {
            std::string list = cfgValue("offhandItems", kAllowTotemRefill ? "shield,totem" : "shield");
            if (list.empty()) list = "shield";
            // 旧 cfg 里可能留着 "food"（26.66 副手放不进去）→ 直接剔掉
            if (list.find("food") != std::string::npos) {
                logLine('I', "[offhand] dropping \"food\" from the custom list (not placeable in the offhand)");
                std::string clean;
                std::size_t pos = 0;
                while (pos <= list.size()) {
                    const std::size_t comma = list.find(',', pos);
                    const std::string tok = list.substr(pos, comma == std::string::npos
                                                                  ? std::string::npos
                                                                  : comma - pos);
                    if (tok.find("food") == std::string::npos && !tok.empty()) {
                        if (!clean.empty()) clean += ',';
                        clean += tok;
                    }
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
                if (!clean.empty()) list = clean;
            }
            setOffhandKinds(list.c_str(), true);
        };
        if (kAllowTotemRefill) {
            // 无限面分支：0 盾 / 1 图腾 / 2 烟花 / 3 箭 / 4 自定义
            // （2026-12-12 去掉"食物"：26.66 里食物放不进副手）
            switch (n) {
                case 0: setOffhandKinds("shield", kAllowTotemRefill); break;
                case 1: setOffhandKinds("totem", kAllowTotemRefill); break;
                case 2: setOffhandKinds("firework", kAllowTotemRefill); break;
                case 3: setOffhandKinds("arrow", kAllowTotemRefill); break;
                case 4:
                case 5:   // 旧 cfg 里 5 是"自定义"；4 曾是"食物"，现在映射到自定义避免跳空
                    applyCustomList();
                    break;
                default: break;
            }
        } else {
            // 无图腾分支：**没有图腾选项**，编号重排为 0 盾 / 1 烟花 / 2 箭 / 3 自定义
            switch (n) {
                case 0: setOffhandKinds("shield", kAllowTotemRefill); break;
                case 1: setOffhandKinds("firework", kAllowTotemRefill); break;
                case 2: setOffhandKinds("arrow", kAllowTotemRefill); break;
                case 3:
                case 4:
                case 5:   // 旧 cfg：3=食物、4/5=自定义 → 一律走自定义，避免落到空分支
                    applyCustomList();
                    break;
                default: break;
            }
        }
    } else {
        return false;
    }
    g_cfgMap[k] = v;
    return true;
}

void cfgSave() {
    if (g_root.empty()) return;
    const std::string path = g_root + "/autorestock.cfg";
    const std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "w");
    if (!f) return;
    for (const auto &kv : g_cfgMap) fprintf(f, "%s=%s\n", kv.first.c_str(), kv.second.c_str());
    fclose(f);
    ::rename(tmp.c_str(), path.c_str());   // 原子替换：不留半截 cfg
}

std::string cfgValue(const char *key, const char *def) {
    const auto it = g_cfgMap.find(key);
    return it != g_cfgMap.end() ? it->second : std::string(def);
}

void loadConfig() {
    if (g_root.empty()) return;
    const std::string path = g_root + "/autorestock.cfg";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        const auto eq = s.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = s.substr(0, eq);
        const std::string v = s.substr(eq + 1);
        applyKey(k, v);
    }
    fclose(f);
}

} // namespace

void setModId(const std::string &id) { g_modId = id; }

void setRootPath(const std::string &root) {
    g_root = root;
    g_logPath = root + "/autorestock.log";
    installCrashProbe(root);   // 崩溃取证：信号 + 当前步骤 → autorestock_crash.log
    if (g_offhandKindCount == 0) {
        setOffhandKinds(kAllowTotemRefill ? "shield,totem" : "shield", false);   // 默认：盾牌优先
    }
}

void registerMenu() {
    if (g_modId.empty()) {
        logLine('W', "[menu] mod id empty; module not registered");
        return;
    }
    using namespace pl::modmenu;
    namespace i18n = rs::i18n;
    // 兼容旧 cfg：早期版本只有 totem 开关，后来的 offhand 键优先。
    const std::string legacyTotem = cfgValue("totem", "true");
    const std::string offhandDef = cfgValue("offhand", legacyTotem.c_str());

    // 两条分支（见 Variant.hpp）：副手补货都有，差异只在"图腾算不算候选"。
    const char *nameZh = kAllowTotemRefill ? "自动补货·无限制" : "自动补货·无图腾";
    const char *nameEn = kAllowTotemRefill ? "Auto Restock (unrestricted)" : "Auto Restock (no totem)";
    const char *descZh =
        kAllowTotemRefill
            ? "热键栏物品用完后自动从背包补同款/同类；副手按优先列表自动放（盾牌/图腾/烟花/箭/自定义）。"
            : "热键栏物品用完后自动从背包补同款/同类；副手仍按优先列表自动放（盾牌/烟花/箭/自定义），"
              "但本分支去掉了图腾补货（单人、多人一样）。";
    const char *descEn =
        kAllowTotemRefill
            ? "Refills a hotbar slot from your inventory when it runs out; the offhand is kept stocked "
              "from a priority list (shield / totem / firework / arrow / custom)."
            : "Refills a hotbar slot from your inventory when it runs out; the offhand is still kept "
              "stocked (shield / firework / arrow / custom) but this build drops the totem option.";

    ModuleBuilder builder("AutoRestock", i18n::trs(nameZh, nameEn));
    builder.modId(g_modId)
        .description(i18n::trs(descZh, descEn))
        .defaultEnabled(cfgValue("module:AutoRestock", "true") != "false" &&
                        cfgValue("module:AutoRestock", "true") != "0")
        .hideInHudEditor(true)
        .config("restock", i18n::trs("自动补货", "Auto refill"), ConfigType::Toggle,
                cfgValue("restock", "true"))
        .config("autoTool",
                i18n::trs("按目标自动切工具/武器", "Auto-select tool/weapon for target"),
                ConfigType::Toggle, cfgValue("autoTool", "false"))
        .config("autoWeapon",
                i18n::trs("攻击时切武器", "Switch weapon when attacking"),
                ConfigType::Toggle, cfgValue("autoWeapon", "true"))
        .config("autoWeaponHostile",
                i18n::trs("仅敌对生物(关=所有生物)", "Hostile only (off = any creature)"),
                ConfigType::Toggle, cfgValue("autoWeaponHostile", "true"));
    // 2026-12-12：食物已从副手候选中移除（26.66 里食物放不进副手，写了也只会被拒）。
    const char *pickZh = kAllowTotemRefill
                             ? "副手物品(0盾 1图腾 2烟花 3箭 4自定义)"
                             : "副手物品(0盾 1烟花 2箭 3自定义)";
    const char *pickEn = kAllowTotemRefill
                             ? "Offhand item (0 shield, 1 totem, 2 firework, 3 arrow, 4 custom)"
                             : "Offhand item (0 shield, 1 firework, 2 arrow, 3 custom)";
    builder.config("offhand", i18n::trs("副手补货", "Offhand refill"), ConfigType::Toggle, offhandDef)
        .config("offhandPick", i18n::trs(pickZh, pickEn), ConfigType::SliderInt,
                cfgValue("offhandPick", "0"), "0", kAllowTotemRefill ? "4" : "3", "offhand")
        .config("offhandItems",
                i18n::trs("自定义副手列表(逗号分隔)", "Custom offhand list (comma separated)"),
                ConfigType::Text,
                cfgValue("offhandItems", kAllowTotemRefill ? "shield,totem" : "shield"), {}, {},
                "offhand");
    builder.onToggle([](std::string_view, bool enabled) {
            // 只切"是否运行"；各分项开关（restock/offhand/autoTool…）保持用户设置不动。
            // 总开关也落盘：重进游戏后与上次一致（2026-11-21 规范化）。
            g_moduleEnabled.store(enabled);
            g_cfgMap["module:AutoRestock"] = enabled ? "1" : "0";
            cfgSave();
            logLine('I', "[menu] module=%d (features keep their own switches)", enabled ? 1 : 0);
        })
        .onConfigChanged([](std::string_view, std::string_view key, std::string_view value) {
            const std::string k(key), v(value);
            if (!applyKey(k, v)) return;
            cfgSave();
            logLine('I', "[menu] %s=%s", k.c_str(), v.c_str());
        });
    const bool ok = builder.registerModule();
    logLine(ok ? 'I' : 'W', "[menu] registerModule=%d (modId=%s)", ok ? 1 : 0, g_modId.c_str());
}

bool install() {
    if (g_installed.load()) return true;
    loadConfig();

    // 首次运行：把当前值补进配置文件，菜单改动才有完整的一份
    {
        auto seed = [](const char *k, std::string v) {
            if (g_cfgMap.find(k) == g_cfgMap.end()) g_cfgMap[k] = std::move(v);
        };
        seed("restock", g_restock.load() ? "1" : "0");
        seed("autoTool", g_autoTool.load() ? "1" : "0");
        seed("autoWeapon", g_autoWeapon.load() ? "1" : "0");
        seed("autoWeaponHostile", g_autoWeaponHostile.load() ? "1" : "0");
        seed("offhand", g_totem.load() ? "1" : "0");
        seed("offhandPick", "0");
        seed("offhandItems", g_offhandKindCount > 0 ? offhandKindsJoined() : "shield,totem");
        seed("dryRun", g_dryRun.load() ? "1" : "0");
        seed("match", g_matchCategory.load() ? "category" : "exact");
        seed("settleMs", std::to_string(g_settleMs.load()));
        seed("module:AutoRestock", g_moduleEnabled.load() ? "1" : "0");
        cfgSave();
    }

    if (!sig::resolveAll("libminecraftpe.so")) {
        logLine('E', "signatures did not all match (supported: 1.26.62 / 1.26.66 / 1.26.70)");
        return false;
    }
    using Id = sig::Id;
    getOffhand = reinterpret_cast<GetOffhandFn>(sig::get(Id::GetOffhandSlot));
    beginLegacy = reinterpret_cast<BeginLegacyFn>(sig::get(Id::BeginLegacyRequest));
    updateTransactions = reinterpret_cast<UpdateTransactionsFn>(sig::get(Id::UpdateTransactions));
    addAction = reinterpret_cast<AddActionFn>(sig::get(Id::AddInventoryAction));
    destroyAction = reinterpret_cast<DestroyActionFn>(sig::get(Id::DestroyInventoryAction));
    copyItemStack = reinterpret_cast<CopyFn>(sig::get(Id::CopyItemStack));
    copyItemBase = reinterpret_cast<CopyFn>(sig::get(Id::CopyItemStackBase));

    void *responseTarget = reinterpret_cast<void *>(sig::get(Id::HandleResponse));
    if (pl::memory::hook(responseTarget, reinterpret_cast<void *>(responseDetour),
                         reinterpret_cast<void **>(&originalResponse)) != 0) {
        originalResponse = nullptr;
        logLine('W', "could not hook the response handler (results will not be logged)");
    }
    void *attackTarget = reinterpret_cast<void *>(sig::get(Id::GameModeAttack));
    if (attackTarget && pl::memory::hook(attackTarget, reinterpret_cast<void *>(&attackDetour),
                                         reinterpret_cast<void **>(&originalAttack)) != 0) {
        originalAttack = nullptr;
        logLine('W', "[hook] GameModeAttack failed (weapon switching will never trigger)");
    } else if (attackTarget) {
        logLine('I', "[hook] GameModeAttack ok");
    }
    void *tickTarget = reinterpret_cast<void *>(sig::get(Id::NormalTick));
    if (pl::memory::hook(tickTarget, reinterpret_cast<void *>(tickDetour),
                         reinterpret_cast<void **>(&originalTick)) != 0) {
        logLine('E', "failed to hook the player tick");
        return false;
    }
    g_netKind.store(static_cast<int>(NetKind::Unknown));
    void *factoryTarget = reinterpret_cast<void *>(sig::get(Id::ConnectorFactory));
    if (pl::memory::hook(factoryTarget, reinterpret_cast<void *>(connectorFactoryDetour),
                         reinterpret_cast<void **>(&originalConnectorFactory)) != 0) {
        originalConnectorFactory = nullptr;
        logLine('W', "could not hook the connector factory; offhand refill stays off on unknown "
                     "worlds (this build only moves items when check passes)");
    }
    registerMenu();
    logNetState("installed");
    logLine('I', "diag=%s", diagPath().empty() ? "(unavailable)" : diagPath().c_str());
    logLine('I', "installed: branch=%s build=%s lang=%s restock=%d offhand=%d autoTool=%d weapon=%d hostileOnly=%d settle=%dms dryRun=%d",
            kVariant, sig::isBuild2670() ? "26.70" : "26.62/26.66",
            rs::i18n::chinese() ? "zh" : "en",
            g_restock.load() ? 1 : 0, g_totem.load() ? 1 : 0, g_autoTool.load() ? 1 : 0,
            g_autoWeapon.load() ? 1 : 0, g_autoWeaponHostile.load() ? 1 : 0,
            g_settleMs.load(),
            g_dryRun.load() ? 1 : 0);
    g_installed.store(true);
    return true;
}

void uninstall() { g_installed.store(false); }

} // namespace rs
