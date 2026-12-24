#pragma once
// 输入管线：宿主事件 → 每帧物理快照（PhysicalInput）→ 脚本可见输入（InputState）。
//
// 设计约定（重构后的不变量）：
//   1. `InputAccumulator` 只做“事件 → 一帧一个物理快照”的归一化：左键的
//      按下/抬起一次只呈现一个转换（触屏轻点在抬手时成对补发 press+release，
//      若同帧呈现，脚本永远看不到 isUpEdge(1)）。
//   2. `InputState` 是“脚本看到的按键状态”的唯一真相：Lua 的
//      isDown/isDownEdge/isUpEdge/isPush/isDecide、引擎的等待解析、自动/跳过
//      判定都只读它；左键就是 VK 1（按住时在 keys_down 里），不再另开一套
//      “左键物理态”。
//   3. 脚本在 onEnterFrame 里用 overrideKey 合成的输入（覆盖表）只在
//      apply_overrides() 里合并一次；覆盖表本身仅本帧有效，不再保留上一帧
//      快照（上一帧必然已清空）。
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <vector>

#include "core/runtime/runtime_game.h"

namespace oa::runtime {

constexpr int kKeyMouseLeft = 1;   // 引擎 VK 编号：左键
constexpr int kKeyMouseRightB = 2; // 右键
constexpr int kKeyMouseMiddleB = 3;

/// 一帧的物理输入（已由宿主/触摸层归一化）。
struct PhysicalInput {
    int mouse_x = 0;
    int mouse_y = 0;
    bool left_held = false;
    bool left_pressed = false;
    bool left_released = false;
    std::set<int> keys_down;
    std::set<int> keys_pressed;
    std::set<int> keys_released;
};

/// 宿主事件累积器：把事件队列规整成每帧一个 `FrameInput`。
class InputAccumulator {
public:
    void set_mouse(int x, int y) {
        mouse_x_ = x;
        mouse_y_ = y;
    }

    void key_event(int vk, bool down) {
        if (vk <= 0) return;
        if (down) {
            if (kbd_down_.insert(vk).second) pending_down_.push_back(vk);
        } else if (kbd_down_.erase(vk) > 0) {
            pending_up_.push_back(vk);
        }
    }

    void mouse_button(int vk, bool down) {
        if (vk == kKeyMouseLeft) {
            // 左键走转换队列：一次只呈现一个转换，见文件头约定 1。
            // 重复的 down 也算一次新的按下（与旧行为一致：按下边沿由 down
            // 事件本身产生，不因当前已按住而丢弃）；队列里连续相同转换合并。
            if (!left_transitions_.empty() && left_transitions_.back() == down) return;
            left_transitions_.push_back(down);
        } else if (vk == kKeyMouseRightB || vk == kKeyMouseMiddleB) {
            if (down) {
                if (mouse_held_.insert(vk).second) pending_down_.push_back(vk);
            } else if (mouse_held_.erase(vk) > 0) {
                pending_up_.push_back(vk);
            }
        }
    }

    void mouse_wheel(int direction) {
        if (direction == 0) return;
        const int vk = direction > 0 ? 136 : 137;
        pending_down_.push_back(vk);
        wheel_hold_frames_[vk] = 2;
    }

    /// 取出本帧的原始输入快照（消费掉 pending 边沿与一个左键转换）。
    PhysicalInput take_frame() {
        PhysicalInput f;
        f.mouse_x = mouse_x_;
        f.mouse_y = mouse_y_;

        if (!left_transitions_.empty()) {
            const bool down = left_transitions_.front();
            left_transitions_.pop_front();
            left_held_ = down;
            f.left_pressed = down;
            f.left_released = !down;
        }
        f.left_held = left_held_;

        f.keys_down = kbd_down_;
        for (const int k : mouse_held_) f.keys_down.insert(k);
        for (const int k : pending_down_) {
            f.keys_down.insert(k);
            f.keys_pressed.insert(k);
        }
        for (const int k : pending_up_) f.keys_released.insert(k);
        pending_down_.clear();
        pending_up_.clear();
        if (left_held_) f.keys_down.insert(kKeyMouseLeft);
        if (f.left_pressed) f.keys_pressed.insert(kKeyMouseLeft);
        if (f.left_released) f.keys_released.insert(kKeyMouseLeft);

        for (auto it = wheel_hold_frames_.begin(); it != wheel_hold_frames_.end();) {
            const int vk = it->first;
            if (it->second > 0) {
                f.keys_down.insert(vk);
                --it->second;
                if (it->second == 0) f.keys_released.insert(vk);
                ++it;
            } else {
                it = wheel_hold_frames_.erase(it);
            }
        }
        return f;
    }

    void reset() {
        mouse_x_ = mouse_y_ = 0;
        kbd_down_.clear();
        mouse_held_.clear();
        pending_down_.clear();
        pending_up_.clear();
        wheel_hold_frames_.clear();
        left_transitions_.clear();
        left_held_ = false;
    }

private:
    int mouse_x_ = 0;
    int mouse_y_ = 0;
    std::set<int> kbd_down_;
    std::set<int> mouse_held_;               // 2 right / 3 middle
    std::vector<int> pending_down_;
    std::vector<int> pending_up_;
    std::map<int, int> wheel_hold_frames_;
    std::deque<bool> left_transitions_;
    bool left_held_ = false;
};

/// 脚本可见的一帧输入（唯一真相）。
class InputState {
public:
    // ---- 帧生命周期 ----
    /// 一帧开始：安装物理快照（左键按下/抬起边沿在这里落到 VK 1）。
    void begin_frame_input(const FrameInput& in) {
        mouse_x_ = in.mouse_x;
        mouse_y_ = in.mouse_y;
        left_held_ = in.left_down;
        left_pressed_ = in.left_click_edge;
        left_released_ = prev_left_held_ && !in.left_down;
        prev_left_held_ = in.left_down;

        keys_down_ = in.keys_down;
        if (left_held_) keys_down_.insert(kKeyMouseLeft); // 左键 = VK 1，按住期间可查 isDown(1)
        down_edges_.clear();
        up_edges_.clear();
        down_edges_.insert(in.key_down_edges.begin(), in.key_down_edges.end());
        up_edges_.insert(in.key_up_edges.begin(), in.key_up_edges.end());
        if (left_pressed_) down_edges_.insert(kKeyMouseLeft);
        if (left_released_) up_edges_.insert(kKeyMouseLeft);

        decide_edge_ = false;
        overrides_.clear();
        swallowed_frame_ = false;
    }

    /// onEnterFrame 之后调用：把脚本覆盖表合并进按键状态（唯一的合并点）。
    /// `is_advance_key(key)` 判断该键是否算 role-0 决定键。
    template <class AdvancePred>
    void apply_overrides(AdvancePred is_advance_key) {
        decide_edge_ = false;
        for (const auto& [key, bits] : overrides_) {
            keys_down_.erase(key);
            down_edges_.erase(key);
            up_edges_.erase(key);
            if (bits <= 0) continue;
            if (bits & (2 | 4 | 32)) keys_down_.insert(key);
            if (bits & (8 | 32)) down_edges_.insert(key);
            if (bits & 16) up_edges_.insert(key);
            if ((bits & 32) && is_advance_key(key)) decide_edge_ = true;
        }
    }

    /// 帧末：覆盖表只在本帧有效。
    void end_frame() { overrides_.clear(); }

    /// 读档/重置时清掉脚本侧按键态（保留物理左键状态，同旧实现）。
    void clear_script_state() {
        overrides_.clear();
        keys_down_.clear();
        down_edges_.clear();
        up_edges_.clear();
        decide_edge_ = false;
    }

    void reset() {
        clear_script_state();
        swallowed_frame_ = false;
        mouse_x_ = mouse_y_ = 0;
        left_held_ = left_pressed_ = left_released_ = false;
        prev_left_held_ = false;
    }

    // ---- 脚本 API：e:overrideKey{key=, status=} ----
    void apply_override(int key, int status) {
        if (key < 0) {
            // 不带 key 的 status=0 = 吞掉本帧原始输入；之后同帧再合成的
            // overrideKey{key=K,status=32} 仍然生效。
            if (status == 0) {
                keys_down_.clear();
                down_edges_.clear();
                up_edges_.clear();
                overrides_.clear();
                swallowed_frame_ = true;
            }
            return;
        }
        if (status < 0) overrides_.erase(key);
        else overrides_[key] = status;
    }

    bool overridden(int key) const { return overrides_.find(key) != overrides_.end(); }
    bool swallowed_frame() const { return swallowed_frame_; }
    /// 脚本侧这一下是否被掩码（层事件不受它影响）。
    bool left_masked() const { return swallowed_frame_ || overridden(kKeyMouseLeft); }

    // ---- 查询：overrides 优先，其次物理/合成后的按键状态 ----
    bool is_down(int key) const {
        if (const auto it = overrides_.find(key); it != overrides_.end())
            return (it->second & 4) != 0;
        return keys_down_.count(key) > 0;
    }
    bool is_pressed(int key) const {
        if (const auto it = overrides_.find(key); it != overrides_.end())
            return (it->second & 8) != 0;
        return down_edges_.count(key) > 0;
    }
    bool is_released(int key) const {
        if (const auto it = overrides_.find(key); it != overrides_.end())
            return (it->second & 16) != 0;
        return up_edges_.count(key) > 0;
    }
    bool is_push(int key) const {
        if (const auto it = overrides_.find(key); it != overrides_.end())
            return (it->second & 2) != 0;
        return keys_down_.count(key) > 0;
    }
    bool is_decide(int key) const {
        if (const auto it = overrides_.find(key); it != overrides_.end())
            return (it->second & 32) != 0;
        return false;
    }

    // ---- 引擎侧读取 ----
    int mouse_x() const { return mouse_x_; }
    int mouse_y() const { return mouse_y_; }
    bool left_held() const { return left_held_; }
    /// 物理按下边沿：层 hover/click/拖拽只看它（脚本掩码不影响层事件）。
    bool left_pressed() const { return left_pressed_; }
    bool left_released() const { return left_released_; }
    const std::set<int>& keys_down() const { return keys_down_; }
    const std::set<int>& down_edges() const { return down_edges_; }
    const std::set<int>& up_edges() const { return up_edges_; }
    bool decide_edge() const { return decide_edge_; }

private:
    int mouse_x_ = 0;
    int mouse_y_ = 0;
    bool left_held_ = false;
    bool left_pressed_ = false;
    bool left_released_ = false;
    bool prev_left_held_ = false;
    std::set<int> keys_down_;
    std::set<int> down_edges_;
    std::set<int> up_edges_;
    bool decide_edge_ = false;
    std::map<int, int> overrides_;
    bool swallowed_frame_ = false;
};

} // namespace oa::runtime
