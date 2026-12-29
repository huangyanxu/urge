// Licensed under the MIT License <http://opensource.org/licenses/MIT>.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace urge {

struct ToolboxSwitchItem {
  int32_t id = 0;
  std::string name;
  bool value = false;
};

struct ToolboxVariableItem {
  int32_t id = 0;
  std::string name;
  std::string value;
  int64_t int_value = 0;
  bool is_integer = false;
};

struct ToolboxSnapshot {
  bool ready = false;
  std::string scene_name;
  bool has_map = false;
  int32_t map_id = 0;
  int32_t player_x = 0;
  int32_t player_y = 0;
  bool player_through = false;
  bool has_party = false;
  int64_t gold = 0;

  int32_t switch_base_id = 1;
  std::vector<ToolboxSwitchItem> switches;

  int32_t variable_base_id = 1;
  std::vector<ToolboxVariableItem> variables;

  std::string last_status;
  std::string eval_output;
};

struct ToolboxCommand {
  enum class Type {
    kRefresh,
    kSetSwitch,
    kSetVariable,
    kSetGold,
    kAddGold,
    kSetNoClip,
    kOpenSaveMenu,
    kHealParty,
    kEvalRuby,
  };

  Type type = Type::kRefresh;
  int32_t id = 0;
  int64_t int_value = 0;
  bool bool_value = false;
  std::string text;
};

// Decouples core/render (ImGuiManager) from bind/ (CRuby) so ImGui never calls
// Ruby directly during a WebGPU render pass. Commands execute safely on the
// main thread inside BindingMain's frame callback wrapped in rb_protect.
class ToolboxBridge {
 public:
  static ToolboxBridge& Get() {
    static ToolboxBridge instance;
    return instance;
  }

  void PushCommand(ToolboxCommand cmd) {
    std::lock_guard lock(mutex_);
    if (commands_.size() < 64)
      commands_.push_back(std::move(cmd));
  }

  void DrainCommands(std::deque<ToolboxCommand>& out) {
    std::lock_guard lock(mutex_);
    out.swap(commands_);
  }

  void SetRanges(int32_t switch_base, int32_t var_base) {
    std::lock_guard lock(mutex_);
    switch_base_id_ = switch_base < 1 ? 1 : switch_base;
    variable_base_id_ = var_base < 1 ? 1 : var_base;
  }

  void GetRanges(int32_t& switch_base, int32_t& var_base) const {
    std::lock_guard lock(mutex_);
    switch_base = switch_base_id_;
    var_base = variable_base_id_;
  }

  void UpdateSnapshot(ToolboxSnapshot snapshot) {
    std::lock_guard lock(mutex_);
    snapshot_ = std::move(snapshot);
  }

  ToolboxSnapshot Snapshot() const {
    std::lock_guard lock(mutex_);
    return snapshot_;
  }

  void SetStatus(const std::string& status) {
    std::lock_guard lock(mutex_);
    snapshot_.last_status = status;
  }

  void SetEvalOutput(const std::string& output) {
    std::lock_guard lock(mutex_);
    snapshot_.eval_output = output;
  }

  void RequestCloseOverlay() {
    std::lock_guard lock(mutex_);
    close_overlay_requested_ = true;
  }

  bool ConsumeCloseOverlay() {
    std::lock_guard lock(mutex_);
    const bool v = close_overlay_requested_;
    close_overlay_requested_ = false;
    return v;
  }

 private:
  ToolboxBridge() = default;

  mutable std::mutex mutex_;
  std::deque<ToolboxCommand> commands_;
  ToolboxSnapshot snapshot_;
  int32_t switch_base_id_ = 1;
  int32_t variable_base_id_ = 1;
  bool close_overlay_requested_ = false;
};

}  // namespace urge
