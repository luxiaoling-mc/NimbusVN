#pragma once
// Engine save formats — runtime save contract (part of the runtime_save family; implementation lives in runtime_save.cpp, binary since the...
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/fs/vfs.h"
#include "core/render/scene_snapshot.h"
#include "core/runtime/runtime_iet.h"

namespace oa::runtime {

/// Logical save schema version (= the binary header version; must match
/// oa::util::kFormatVersion). Bump on any layout change below.
/// 维护契约：任何字段增删改都必须同步 bump 本常量，并检查
/// 读侧对"失效 id"的容忍（层 id 属数据，但读档后可能不存在——要么重建、
/// 要么显式判空跳过；旧档只补默认值，不写迁移器）。
constexpr int kSaveFormatVersion = 2;

// ---------------------------------------------------------------------------
// Audio replay snapshot ( AudioSnapshot / AudioChannelSnapshot).
// ---------------------------------------------------------------------------
struct AudioChannelSnap {
    std::string id;
    std::string file;
    bool loop_play = false;
    int32_t gain = 1000; // raw Artemis scale
    int32_t pan = 0;
    bool skippable = false;
};

struct AudioSnap {
    std::optional<AudioChannelSnap> bgm;
    std::vector<AudioChannelSnap> se;
    std::vector<AudioChannelSnap> voice;
    bool empty() const { return !bgm && se.empty() && voice.empty(); }
};

// ---------------------------------------------------------------------------
// 统一存档点（同一时刻的一致快照，一份结构服务 save/qsave/autosave）：
//
//   SavePoint
//     ├── 执行现场  current_script / current_line / call_stack
//     ├── 变量域    local_variables + temp_variables（保存瞬间的值）
//     ├── 画面      has_scene / root_props / layers
//     ├── 文本面    has_text / text_layers
//     └── 音频      has_audio / audio
//
// 读档恢复全部内容后让脚本从保存的执行现场继续跑：框架自己的收尾流程
// （关闭 UI、恢复输入、重画窗口）由脚本续跑完成，引擎不解释脚本内容，
// 也不按脚本名判断游戏语义。
// ---------------------------------------------------------------------------
using LayerEventHandlerSnap = oa::render::LayerEventHandlerSnap;
using LayerSnap = oa::render::LayerSnap;
using TextLayerSnap = oa::render::TextLayerSnap;

/// 排队 tag 的存档形态（停驻尾巴/待定停驻里挂着的脚本命令）。
struct SaveInstrSnap {
    std::string tag;
    std::map<std::string, std::string> params;
    size_t line = 0;
    std::string origin_script;
};

/// 一个停驻（wait）的存档形态 + 挡在它后面的脚本尾巴。
struct SaveWaitSnap {
    bool present = false;
    bool accept_click = false;
    bool accept_decide = false;
    bool accept_auto = false;
    int64_t timer_ms = -1;
    std::vector<int> keys;
    bool on_reveal_done = false;
    bool reveal_clear = false;
    bool ends_exskip = false;
    int stage = 0;
    std::string target;
    std::vector<std::string> tween_ids;
    int64_t se_time_ms = -1; // -1 = 无 [wait se= time=]
    bool script_owned = true;
    std::string owner_script;
    size_t owner_line = 0;
    std::vector<SaveInstrSnap> tail;
};

/// 一次执行上下文的停驻状态（当前层或 `[call]` 压住的外层）。
/// 存档保存整个停驻栈：UI 帧弹回剧情帧时由宿主按栈恢复那一页的等待，
/// 而不是把剧本当作"刚从停驻指令之后继续"再执行一遍。
struct SaveParkSnap {
    SaveWaitSnap wait;
    std::vector<SaveWaitSnap> pending;
    std::string pending_custom;
    std::vector<std::string> pending_sync_tweens;
};

struct PageState {
    std::map<std::string, oa::runtime::Value> local_variables; // 无前缀 local 域
    /// `t.*` 临时域。与 local 同刻快照、读档整域还原——框架在存档中途
    /// 设置的分支条件/输入状态属于恢复现场的一部分。
    std::map<std::string, oa::runtime::Value> temp_variables;
    std::string current_script;
    size_t current_line = 0;
    std::vector<std::pair<std::string, size_t>> call_stack; // {script, return_line}
    SaveParkSnap park;
    std::vector<SaveParkSnap> park_stack;
    // 画面（场景层）
    bool has_scene = false;
    std::map<std::string, std::string> root_props;
    std::vector<LayerSnap> layers;
    // 文本面
    bool has_text = false;
    std::vector<TextLayerSnap> text_layers;
    // Audio (optional).
    bool has_audio = false;
    AudioSnap audio;
};

/// 引擎回顾表（`get_backlog_size` / `backlog_tags`）的一页。
///
/// 它不是"打开着的回顾页 UI"，而是**剧情已经读过的行**：读档后脚本的
/// `backlog.iet` 靠 `e:var(system="get_backlog_size")` 和
/// `backlog_tags(page)` 重建回顾页。
struct BacklogTagSnap {
    int kind = 0; // oa::render::BacklogTag::Kind
    std::string text;
    std::map<std::string, std::string> font;
    std::map<std::string, std::string> params;
};
struct BacklogPageSnap {
    std::map<std::string, std::string> page_font;
    std::vector<BacklogTagSnap> tags;
};

// --------------------------------------------------------------------------- One numbered save.
struct SaveData : PageState {
    int version = kSaveFormatVersion;
    // Engine backlog (read history) + its write config. Optional; a save
    // without it restores an empty backlog (旧档) instead of failing.
    bool has_backlog = false;
    bool backlog_write_mode = false;
    bool backlog_allow = true;
    std::vector<BacklogPageSnap> backlog;

    /// Encode to one binary document.
    std::string encode() const;
    /// Decode one binary document; throws oa::util::FormatError
    /// (a std::runtime_error) on malformed data or a newer format version.
    static SaveData decode(const std::string& bytes);
};

/// Flat domain-map binary document for saveg.dat / system.dat (keys stripped
/// of the "g." / "s." prefix, syssave/sysload).
std::string encode_domain_map(const std::map<std::string, oa::runtime::Value>& vars);
/// Decode a domain-map binary document; throws oa::util::FormatError.
std::map<std::string, oa::runtime::Value> decode_domain_map(const std::string& bytes);
/// Sanitize the project ini SAVEPATH into a clean relative prefix (empty -> "save").
std::string sanitize_savepath(const std::string& raw);

} // namespace oa::runtime

// ---------------------------------------------------------------------------
// Save-domain storage seam (moved from core/runtime/runtime_save.h): hosts/tests inject a
// SaveStore; DirSaveStore rides the engine's WritableMount (vfs.h).
// ---------------------------------------------------------------------------
namespace oa::runtime {

/// Key-value byte persistence over relative paths under the save root.
class SaveStore {
public:
    virtual ~SaveStore() = default;
    /// Write bytes (creating parent directories as needed). False on failure.
    virtual bool write(const std::string& rel_path, const std::vector<uint8_t>& data) = 0;
    /// Read bytes; nullopt when missing or unreadable.
    virtual std::optional<std::vector<uint8_t>> read(const std::string& rel_path) const = 0;
    /// Delete; false when missing/failed.
    virtual bool remove(const std::string& rel_path) = 0;
    /// Whether the path exists (save-slot checks).
    virtual bool exists(const std::string& rel_path) const { return read(rel_path).has_value(); }
    /// Whether writes actually persist somewhere (autosave gating).
    virtual bool persistent() const { return true; }
    /// Local calendar components [y,mo,d,h,mi,s] of the file's modification
    /// time (var system=file_update_time hook). nullopt when missing or the
    /// store cannot report times.
    virtual std::optional<std::array<int64_t, 6>> modification_time(
        const std::string& rel_path) const {
        (void)rel_path;
        return std::nullopt;
    }
};

/// No-op store (default): save operations run their logic but persist nothing.
/// Keeps headless runs side-effect free; hosts/tests install a real store.
class NullSaveStore final : public SaveStore {
public:
    bool write(const std::string&, const std::vector<uint8_t>&) override { return false; }
    std::optional<std::vector<uint8_t>> read(const std::string&) const override {
        return std::nullopt;
    }
    bool remove(const std::string&) override { return false; }
    bool exists(const std::string&) const override { return false; }
    bool persistent() const override { return false; }
};

/// Engine-backed store rooted at a host-chosen directory
/// (app sandbox / tmp dir in tests). `root` may be empty (store inert like
/// Null). All bytes flow through the WritableMount real-directory root.
class DirSaveStore final : public SaveStore {
public:
    explicit DirSaveStore(std::string root);
    bool write(const std::string& rel_path, const std::vector<uint8_t>& data) override;
    std::optional<std::vector<uint8_t>> read(const std::string& rel_path) const override;
    bool remove(const std::string& rel_path) override;
    bool exists(const std::string& rel_path) const override;
    std::optional<std::array<int64_t, 6>> modification_time(
        const std::string& rel_path) const override;
    const std::string& root() const { return root_; }

private:
    std::string root_;
    std::unique_ptr<oa::fs::WritableMount> mount_;
};

} // namespace oa::runtime
