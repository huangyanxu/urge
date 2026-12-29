// Licensed under the MIT License <http://opensource.org/licenses/MIT>.
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Admenri Adev <admenri0504@gmail.com>.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#include "core/render/imgui_manager.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <string>
#include <utility>

#include "SDL3/SDL_clipboard.h"
#include "SDL3/SDL_keyboard.h"
#include "SDL3/SDL_misc.h"
#include "SDL3/SDL_stdinc.h"
#include "SDL3/SDL_timer.h"

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_wgpu.h"

#include "core/audio/audio.h"
#include "core/common/logger.h"
#include "core/font/font_context.h"
#include "core/graphics/graphics.h"
#include "core/graphics/upscaler.h"
#include "core/input/input.h"
#include "core/render/device.h"
#include "core/render/render_stats.h"
#include "core/render/toolbox_bridge.h"
#include "core/system/config.h"
#include "core/system/system_info.h"

#include <cfloat>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#endif

namespace urge {

namespace {

constexpr SDL_Scancode kToggleSettingsKey = SDL_SCANCODE_F1;
constexpr SDL_Scancode kToggleFPSKey = SDL_SCANCODE_F2;
constexpr SDL_Scancode kCycleSpeedKey = SDL_SCANCODE_F5;
constexpr SDL_Scancode kScreenshotKey = SDL_SCANCODE_F8;

bool DetectChineseLocale() {
#if defined(_WIN32)
  const LANGID lang = GetUserDefaultUILanguage();
  return PRIMARYLANGID(lang) == LANG_CHINESE;
#else
  const char* lang = std::getenv("LC_ALL");
  if (!lang || !*lang)
    lang = std::getenv("LANG");
  return lang && (SDL_strncasecmp(lang, "zh", 2) == 0);
#endif
}

std::string PathBaseName(const std::string& path) {
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool ContainsCaseInsensitive(const std::string& haystack, const char* needle) {
  if (!needle || !*needle)
    return true;
  const size_t nlen = std::strlen(needle);
  if (nlen > haystack.size())
    return false;
  for (size_t i = 0; i + nlen <= haystack.size(); ++i) {
    if (SDL_strncasecmp(haystack.c_str() + i, needle, nlen) == 0)
      return true;
  }
  return false;
}

constexpr const char* kKeySlots[] = {
    "DOWN", "LEFT", "RIGHT", "UP", "A", "B", "C", "X", "Y", "Z", "L", "R",
};
constexpr int32_t kKeySlotCount = static_cast<int32_t>(std::size(kKeySlots));

constexpr const char* kDefaultOutputLabel = "System default";

constexpr float kUiFontSize = 16.0f;

const char kLicenseSource[] = R"(MIT License

Copyright (c) 2026 Admenri Adev

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.)";

const std::string& LicenseText() {
  static const std::string text = [] {
    std::string result = kLicenseSource;
    result.erase(std::remove(result.begin(), result.end(), '\r'), result.end());
    return result;
  }();
  return text;
}

ImGuiStyle& BaseStyle() {
  static ImGuiStyle base = ImGui::GetStyle();
  return base;
}

std::string RgssLabel(int32_t version) {
  switch (version) {
    case 1:
      return "RGSS1 (RPG Maker XP)";
    case 2:
      return "RGSS2 (RPG Maker VX)";
    case 3:
      return "RGSS3 (RPG Maker VX Ace)";
    default:
      break;
  }
  return "Unknown (" + std::to_string(version) + ")";
}

void DrawInfoRows(
    const char* id,
    std::initializer_list<std::pair<const char*, std::string>> rows) {
  if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingFixedFit))
    return;

  ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed);
  ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
  for (const auto& [label, value] : rows) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextDisabled("%s", label);
    ImGui::TableSetColumnIndex(1);
    ImGui::TextWrapped("%s", value.c_str());
  }

  ImGui::EndTable();
}

}

ImGuiManager::ImGuiManager(SDL_Window* window) : window_(window) {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();

  ImGuiIO& io = ImGui::GetIO();

  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigWindowsMoveFromTitleBarOnly = true;

  if (Config::Get().HasCommandLine("fpsmonitor")) {
    fps_visible_ = true;
    LOGGER_INFO("frame monitor shown (command line)");
  }

  ImGui::StyleColorsDark();
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowRounding = 4.0f;
  style.FrameRounding = 3.0f;
  style.GrabRounding = 3.0f;
  style.TabRounding = 3.0f;
  style.WindowTitleAlign = ImVec2(0.5f, 0.5f);
  style.WindowBorderSize = 1.0f;

  bool font_loaded = false;
  const std::string& ui_font = FontContext::Get().default_font();
  if (const FontContext::FontData* data =
          FontContext::Get().FindFont(ui_font)) {
    ImFontConfig config;
    config.SizePixels = kUiFontSize;
    config.FontDataOwnedByAtlas = false;

    if (io.Fonts->AddFontFromMemoryTTF(data->data, static_cast<int>(data->size),
                                       kUiFontSize, &config)) {
      font_loaded = true;
      LOGGER_INFO("debug UI font: {} ({} KiB)", ui_font, data->size / 1024);
    }
  }

  if (!font_loaded) {
    io.Fonts->AddFontDefault();
    LOGGER_WARN("no UI font was found; the debug UI uses the embedded face");
  }

  if (ImGui_ImplSDL3_InitForOther(window_))
    platform_ready_ = true;
  else
    LOGGER_ERROR("the SDL3 platform backend of the debug UI did not start");

  RefreshLanguage();
}

void ImGuiManager::RefreshLanguage() {
  const std::string& pref = Config::Get().platform.ui_language;
  if (SDL_strcasecmp(pref.c_str(), "zh") == 0)
    use_zh_ = true;
  else if (SDL_strcasecmp(pref.c_str(), "en") == 0)
    use_zh_ = false;
  else
    use_zh_ = DetectChineseLocale();
}

void ImGuiManager::ShowToast(std::string message, double duration_sec) {
  toast_message_ = std::move(message);
  toast_expire_ms_ =
      SDL_GetTicks() + static_cast<uint64_t>(std::max(0.5, duration_sec) * 1000.0);
}

ImGuiManager::~ImGuiManager() {
  if (!ImGui::GetCurrentContext())
    return;

  if (renderer_ready_) {
    ImGui_ImplWGPU_Shutdown();
    renderer_ready_ = false;
  }

  if (platform_ready_) {
    ImGui_ImplSDL3_Shutdown();
    platform_ready_ = false;
  }

  ImGui::DestroyContext();
}

void ImGuiManager::CaptureBinding(const Input::KeySym& binding) {
  auto bindings = Input::Get().GetKeyBindings();
  if (std::find(bindings.begin(), bindings.end(), binding) == bindings.end())
    bindings.push_back(binding);

  Input::Get().SetKeyBindings(bindings);
  LOGGER_INFO("key binding {} += {}", binding.name,
              Input::Get().BindingName(binding));
  capture_slot_ = -1;
  SaveSettings();
}

void ImGuiManager::ProcessEvent(const SDL_Event& event) {
  if (!platform_ready_)
    return;

  ImGui_ImplSDL3_ProcessEvent(&event);

  if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
    if (capture_slot_ >= 0)
      CaptureBinding(Input::KeySym{kKeySlots[capture_slot_],
                                   static_cast<int32_t>(event.gbutton.button),
                                   true});
    return;
  }

  if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat)
    return;

  const SDL_Scancode scancode = event.key.scancode;

  if (capture_slot_ >= 0) {
    CaptureBinding(Input::KeySym{kKeySlots[capture_slot_],
                                 static_cast<int32_t>(scancode), false});
    return;
  }

  const auto& input = Config::Get().input;
  const bool no_mods =
      (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_SHIFT |
                        SDL_KMOD_GUI)) == 0;
  // If the setting changes while the panel is open, F1 can still close it.
  if (scancode == kToggleSettingsKey && (!input.disable_f1 || settings_visible_)) {
    settings_visible_ = !settings_visible_;
    if (!settings_visible_) {
      capture_slot_ = -1;

      SaveSettings();
    } else {
      ToolboxBridge::Get().PushCommand({ToolboxCommand::Type::kRefresh});
    }
    LOGGER_INFO("settings overlay {}", settings_visible_ ? "shown" : "hidden");
  } else if (scancode == kToggleFPSKey && !input.disable_f2) {
    fps_visible_ = !fps_visible_;
    LOGGER_INFO("frame monitor {}", fps_visible_ ? "shown" : "hidden");
  } else if (scancode == kCycleSpeedKey && no_mods && !settings_visible_) {
    const float mult = Graphics::Get().CycleSpeedMultiplier();
    char buf[64] = {};
    std::snprintf(buf, sizeof(buf),
                  use_zh_ ? "游戏倍速: %.1fx (F5)" : "Speed: %.1fx (F5)",
                  static_cast<double>(mult));
    ShowToast(buf, 1.8);
  } else if (scancode == kScreenshotKey && no_mods) {
    Graphics::Get().RequestScreenshot();
  }
}

void ImGuiManager::SetRenderTargetFormat(wgpu::TextureFormat format) {
  if (!platform_ready_ || format == wgpu::TextureFormat::Undefined)
    return;

  if (renderer_ready_ && format == render_format_)
    return;

  if (renderer_ready_) {
    ImGui_ImplWGPU_Shutdown();
    renderer_ready_ = false;
  }

  ImGui_ImplWGPU_InitInfo info;
  info.Device = GPUDevice::Get().device().Get();
  info.NumFramesInFlight = 3;
  info.RenderTargetFormat = static_cast<WGPUTextureFormat>(format);
  info.DepthStencilFormat = WGPUTextureFormat_Undefined;
  info.PipelineMultisampleState.count = 1;

  if (!ImGui_ImplWGPU_Init(&info)) {
    LOGGER_ERROR("the wgpu renderer backend of the debug UI did not start");
    return;
  }

  render_format_ = format;
  renderer_ready_ = true;
}

void ImGuiManager::Update() {
  if (!renderer_ready_)
    return;

  if (ToolboxBridge::Get().ConsumeCloseOverlay() && settings_visible_) {
    settings_visible_ = false;
    capture_slot_ = -1;
  }

  ImGui_ImplSDL3_NewFrame();
  ImGui_ImplWGPU_NewFrame();
  ApplyUIScale();
  ImGui::NewFrame();

  BuildHudOverlay();

  if (fps_visible())
    BuildFPSWindow();

  if (settings_visible_)
    BuildSettingsWindow();

  ImGui::Render();
}

void ImGuiManager::BuildHudOverlay() {
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  const float speed = Graphics::Get().speed_multiplier();
  const uint64_t now = SDL_GetTicks();
  const bool show_speed = std::abs(speed - 1.0f) >= 0.05f && !settings_visible_;
  const bool show_toast = !toast_message_.empty() && now < toast_expire_ms_;

  const ImGuiWindowFlags hud_flags =
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
      ImGuiWindowFlags_NoNav;

  if (show_speed) {
    ImGui::SetNextWindowBgAlpha(0.68f);
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + viewport->Size.x - U(10.0f),
               viewport->Pos.y + U(10.0f)),
        ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    if (ImGui::Begin("##urge_plus_speed_badge", nullptr, hud_flags)) {
      ImGui::TextColored(ImVec4(1.0f, 0.84f, 0.25f, 1.0f), ">> %.1fx  [F5]",
                         static_cast<double>(speed));
    }
    ImGui::End();
  }

  if (show_toast) {
    ImGui::SetNextWindowBgAlpha(0.78f);
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
               viewport->Pos.y + viewport->Size.y - U(18.0f)),
        ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    if (ImGui::Begin("##urge_plus_toast", nullptr, hud_flags)) {
      ImGui::TextUnformatted(toast_message_.c_str());
    }
    ImGui::End();
  }
}

void ImGuiManager::RenderDrawData(wgpu::RenderPassEncoder pass) {
  if (!renderer_ready_)
    return;

  ImDrawData* draw_data = ImGui::GetDrawData();
  if (!draw_data || draw_data->CmdListsCount == 0)
    return;

  ImGui_ImplWGPU_RenderDrawData(draw_data, pass.Get());
}

void ImGuiManager::BuildSettingsWindow() {
  const ImGuiViewport* viewport = ImGui::GetMainViewport();

  ImGui::SetNextWindowPos(viewport->Pos);
  ImGui::SetNextWindowSize(viewport->Size);
  ImGui::SetNextWindowViewport(viewport->ID);

  const ImGuiWindowFlags flags =
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
      ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoCollapse;

  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(U(14.0f), U(12.0f)));

  const bool open = ImGui::Begin("##urge_settings", nullptr, flags);
  ImGui::PopStyleVar(3);
  if (!open) {
    ImGui::End();
    return;
  }

  if (ImGui::BeginTabBar("##settings_tabs")) {
    if (ImGui::BeginTabItem(Tr("画面与超分###tab_gfx", "Graphics###tab_gfx"))) {
      BuildGraphicsPanel();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(Tr("音频与MIDI###tab_audio", "Audio###tab_audio"))) {
      BuildAudioPanel();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(
            Tr("按键绑定###tab_keys", "Key bindings###tab_keys"))) {
      BuildKeyboardPanel();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(
            Tr("玩家工具箱###tab_tools", "Toolbox###tab_tools"))) {
      BuildToolboxPanel();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(
            Tr("实时日志###tab_console", "Console###tab_console"))) {
      BuildConsolePanel();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(
            Tr("引擎与兼容###tab_engine", "Engine###tab_engine"))) {
      BuildEnginePanel();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(Tr("关于###tab_about", "About###tab_about"))) {
      BuildAboutPanel();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }

  ImGui::End();
}

void ImGuiManager::BuildKeyboardPanel() {
  auto& input = Input::Get();

  std::vector<Input::KeySym> bindings = input.GetKeyBindings();
  if (!defaults_captured_) {
    default_bindings_ = bindings;
    defaults_captured_ = true;
  }

  bool changed = false;

  auto restore = [this, &bindings](const char* slot) {
    bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
                                  [slot](const Input::KeySym& entry) {
                                    return slot == nullptr ||
                                           entry.name == slot;
                                  }),
                   bindings.end());
    for (const auto& entry : default_bindings_)
      if (slot == nullptr || entry.name == slot)
        bindings.push_back(entry);
  };

  const ImGuiTableFlags table_flags = ImGuiTableFlags_BordersInnerH |
                                      ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_SizingStretchProp;

  const ImGuiStyle& style = ImGui::GetStyle();

  const GamepadManager& gamepads = input.gamepads();
  if (const GamepadDevice* pad = gamepads.primary()) {
    if (gamepads.count() > 1)
      ImGui::TextDisabled("Gamepad: %s (+%d)", pad->name().c_str(),
                          gamepads.count() - 1);
    else
      ImGui::TextDisabled("Gamepad: %s", pad->name().c_str());
  } else {
    ImGui::TextDisabled("Gamepad: not connected");
  }

  float slot_width = 0.0f;
  for (const char* slot : kKeySlots)
    slot_width = std::max(slot_width, ImGui::CalcTextSize(slot).x);
  slot_width += style.CellPadding.x * 4.0f;

  const float chip_suffix =
      ImGui::CalcTextSize(" x").x + style.FramePadding.x * 2.0f;
  float current_width = ImGui::CalcTextSize("(unbound)").x;
  for (int32_t s = 0; s < kKeySlotCount; ++s) {
    float width = 0.0f;
    int32_t count = 0;
    for (const auto& binding : bindings) {
      if (binding.name != kKeySlots[s])
        continue;
      if (count++)
        width += style.ItemSpacing.x;
      width += ImGui::CalcTextSize(input.BindingName(binding).c_str()).x +
               chip_suffix;
    }
    current_width = std::max(current_width, width);
  }

  if (ImGui::BeginTable("##key_bindings", 3, table_flags)) {
    ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed,
                            slot_width);
    ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthFixed,
                            current_width + style.CellPadding.x * 2.0f);
    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    for (int32_t slot = 0; slot < kKeySlotCount; ++slot) {
      ImGui::TableNextRow();
      ImGui::PushID(slot);

      ImGui::TableSetColumnIndex(0);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(kKeySlots[slot]);

      ImGui::TableSetColumnIndex(1);
      size_t dropped = bindings.size();
      int32_t chip = 0;
      if (capture_slot_ != slot) {
        for (size_t i = 0; i < bindings.size(); ++i) {
          const Input::KeySym& binding = bindings[i];
          if (binding.name != kKeySlots[slot])
            continue;

          if (chip++)
            ImGui::SameLine();
          ImGui::PushID(binding.gamepad ? -binding.code - 1 : binding.code);
          const std::string label = input.BindingName(binding) + " x";
          if (ImGui::SmallButton(label.c_str()))
            dropped = i;
          ImGui::PopID();
        }

        if (chip == 0) {
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted("(unbound)");
        }
      } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.24f, 1.0f),
                           "press a key or a pad button...");
      }

      if (dropped < bindings.size()) {
        LOGGER_INFO("key binding {} -= {}", kKeySlots[slot],
                    input.BindingName(bindings[dropped]));
        bindings.erase(bindings.begin() + dropped);
        changed = true;
      }

      ImGui::TableSetColumnIndex(2);
      if (capture_slot_ == slot) {
        if (ImGui::Button("Cancel"))
          capture_slot_ = -1;
      } else {
        if (ImGui::Button("Add"))
          capture_slot_ = slot;
        ImGui::SameLine();
        if (ImGui::Button("Default")) {
          restore(kKeySlots[slot]);
          changed = true;
        }
      }

      ImGui::PopID();
    }

    ImGui::EndTable();
  }

  ImGui::Spacing();
  if (ImGui::Button("Restore defaults")) {
    restore(nullptr);
    changed = true;
  }

  if (changed) {
    input.SetKeyBindings(bindings);
    SaveSettings();
  }
}

void ImGuiManager::BuildGraphicsPanel() {
  auto& graphics = Graphics::Get();
  auto& config = Config::Get();

  bool changed = false;

  bool fullscreen = graphics.Attr_Fullscreen().value_or(false);
  if (ImGui::Checkbox(Tr("全屏显示 (Alt+Enter)", "Fullscreen (Alt+Enter)"),
                      &fullscreen)) {
    graphics.Attr_Fullscreen(fullscreen);
    changed = true;
  }

  bool vsync = graphics.Attr_VSync().value_or(true);
  if (ImGui::Checkbox(Tr("垂直同步 (VSync)", "VSync"), &vsync)) {
    graphics.Attr_VSync(vsync);
    changed = true;
  }

  bool frame_skip = graphics.Attr_FrameSkip().value_or(true);
  if (ImGui::Checkbox(Tr("自动跳帧", "Frame skip"), &frame_skip)) {
    graphics.Attr_FrameSkip(frame_skip);
    changed = true;
  }

  const char* resizable_modes_zh[] = {"固定尺寸 (None)", "自由拉伸 (Free)",
                                      "等比缩放 (Ratio)"};
  const char* resizable_modes_en[] = {"None", "Free", "Ratio"};
  int resizable = static_cast<int>(graphics.resizable());
  if (ImGui::Combo(Tr("窗口缩放", "Resizable"), &resizable,
                   use_zh_ ? resizable_modes_zh : resizable_modes_en, 3)) {
    graphics.SetResizable(static_cast<WindowResizable>(resizable));
    changed = true;
  }

  bool background_running = config.display.background_running;
  if (ImGui::Checkbox(Tr("后台继续运行", "Run in background"),
                      &background_running)) {
    config.display.background_running = background_running;
    changed = true;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s",
        Tr("窗口失焦时保持画面、逻辑与音频运行。\n关闭后切出窗口会自动暂停。",
           "Keep the game running while the window is unfocused.\n"
           "When off, the picture, logic and audio pause."));
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  // Live speed multiplier (engine FrameLimiter) + quick presets.
  float speed = graphics.speed_multiplier();
  if (ImGui::SliderFloat(Tr("游戏倍速 (F5 切换)", "Game Speed (F5)"), &speed,
                         0.5f, 8.0f, "%.2fx")) {
    graphics.SetSpeedMultiplier(speed);
  }
  for (float preset : {1.0f, 2.0f, 3.0f, 4.0f}) {
    char label[16] = {};
    std::snprintf(label, sizeof(label), "%.0fx", static_cast<double>(preset));
    if (preset > 1.0f)
      ImGui::SameLine();
    if (ImGui::SmallButton(label))
      graphics.SetSpeedMultiplier(preset);
  }

  ImGui::Spacing();

  // Live Upscaler shader switcher (no restart required).
  static constexpr const char* kUpscalerValues[] = {
      "off", "nearest", "linear", "bicubic", "lanczos", "fsr1",
  };
  const char* upscaler_labels_zh[] = {
      "关闭 (off)",
      "像素锐利 (nearest)",
      "双线性平滑 (linear)",
      "双三次插值 (bicubic)",
      "Lanczos 锐化 (lanczos)",
      "AMD FSR1 锐化超分 (fsr1)",
  };
  const char* upscaler_labels_en[] = {
      "Off",     "Nearest (Sharp pixels)", "Linear (Bilinear)",
      "Bicubic", "Lanczos",                "AMD FSR1 (EASU + RCAS)",
  };
  int upscaler_idx = 0;
  for (int i = 0; i < static_cast<int>(std::size(kUpscalerValues)); ++i) {
    if (SDL_strcasecmp(config.gfx.upscaler.c_str(), kUpscalerValues[i]) == 0) {
      upscaler_idx = i;
      break;
    }
  }
  if (ImGui::Combo(Tr("实时超分着色器", "Live Upscaler"), &upscaler_idx,
                   use_zh_ ? upscaler_labels_zh : upscaler_labels_en,
                   static_cast<int>(std::size(kUpscalerValues)))) {
    graphics.SetUpscalerMode(kUpscalerValues[upscaler_idx]);
    changed = true;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s",
        Tr("放大窗口或全屏时立即生效（推荐搭配等比缩放或全屏使用 FSR1）。",
           "Active immediately when window is scaled or fullscreen."));
  }

  // Live Present Sampler switcher.
  static constexpr const char* kSamplerValues[] = {"nearest", "linear"};
  const char* sampler_labels_zh[] = {"邻近点采样 (nearest)", "线性滤波 (linear)"};
  const char* sampler_labels_en[] = {"Nearest", "Linear"};
  int sampler_idx =
      SDL_strcasecmp(config.gfx.present_sampler.c_str(), "linear") == 0 ? 1 : 0;
  if (ImGui::Combo(Tr("最终采样器", "Present Sampler"), &sampler_idx,
                   use_zh_ ? sampler_labels_zh : sampler_labels_en, 2)) {
    graphics.SetPresentSampler(kSamplerValues[sampler_idx]);
    changed = true;
  }

  ImGui::Spacing();
  if (ImGui::Button(Tr("无损 PNG 截图 (F8)", "Save PNG Screenshot (F8)")))
    graphics.RequestScreenshot();
  if (!graphics.last_screenshot_path().empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", graphics.last_screenshot_path().c_str());
  }

  if (changed) {
    StoreDisplaySettings();
    SaveSettings();
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  const auto text_or = [](const std::string& value, const char* fallback) {
    return value.empty() ? fallback : value.c_str();
  };

  ImGui::Text("%s  %d x %d", Tr("逻辑分辨率:", "Resolution:"), graphics.Width(),
              graphics.Height());

  const DeviceInfo& info = GPUDevice::Get().info();
  ImGui::TextWrapped("GPU:  %s", text_or(info.adapter_device, "unknown"));
  if (!info.adapter_vendor.empty() || info.vendor_id != 0) {
    ImGui::TextWrapped("%s  %s  (%04X:%04X)", Tr("厂商:", "Vendor:"),
                       text_or(info.adapter_vendor, "unknown"),
                       static_cast<unsigned>(info.vendor_id),
                       static_cast<unsigned>(info.device_id));
  }
  if (!info.adapter_architecture.empty())
    ImGui::TextWrapped("%s  %s", Tr("架构:", "Arch:"),
                       info.adapter_architecture.c_str());
  ImGui::Text("%s  %s", Tr("图形后端:", "Backend:"),
              text_or(info.backend, "unknown"));
}

void ImGuiManager::BuildAudioPanel() {
  auto& audio = Audio::Get();

  auto save_on_release = [this] {
    if (ImGui::IsItemDeactivatedAfterEdit())
      SaveSettings();
  };

  int32_t master = audio.Attr_MasterVolume().value_or(100);
  if (ImGui::SliderInt(Tr("主音量", "Master volume"), &master, 0, 100))
    audio.Attr_MasterVolume(master);
  save_on_release();

  int32_t bgm = audio.Attr_BGMVolume().value_or(100);
  if (ImGui::SliderInt(Tr("背景音乐 (BGM)", "BGM volume"), &bgm, 0, 100))
    audio.Attr_BGMVolume(bgm);
  save_on_release();

  int32_t bgs = audio.Attr_BGSVolume().value_or(100);
  if (ImGui::SliderInt(Tr("环境音 (BGS)", "BGS volume"), &bgs, 0, 100))
    audio.Attr_BGSVolume(bgs);
  save_on_release();

  int32_t me = audio.Attr_MEVolume().value_or(100);
  if (ImGui::SliderInt(Tr("音乐效果 (ME)", "ME volume"), &me, 0, 100))
    audio.Attr_MEVolume(me);
  save_on_release();

  int32_t se = audio.Attr_SEVolume().value_or(100);
  if (ImGui::SliderInt(Tr("音效 (SE)", "SE volume"), &se, 0, 100))
    audio.Attr_SEVolume(se);
  save_on_release();

  ImGui::Spacing();

  const std::string& current = audio.output_device();
  const char* default_label = Tr("系统默认设备", kDefaultOutputLabel);
  const char* preview = current.empty() ? default_label : current.c_str();

  if (ImGui::BeginCombo(Tr("音频输出设备", "Output device"), preview)) {
    if (output_devices_stale_) {
      output_devices_ = audio.OutputDevices();
      output_devices_stale_ = false;
    }

    if (ImGui::Selectable(default_label, current.empty())) {
      if (audio.SetOutputDevice({}))
        SaveSettings();
    }

    for (const auto& device : output_devices_) {
      if (ImGui::Selectable(device.c_str(), device == current)) {
        if (audio.SetOutputDevice(device))
          SaveSettings();
      }
    }

    ImGui::EndCombo();
  } else {
    output_devices_stale_ = true;
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  ImGui::TextDisabled("%s", Tr("MIDI 合成器调音与音色热切换",
                               "MIDI Synth DSP & Live SoundFont"));

  float midi_gain = audio.midi_gain_db();
  if (ImGui::SliderFloat(Tr("MIDI 独立增益 (dB)", "MIDI Gain (dB)"), &midi_gain,
                         -12.0f, 12.0f, "%+.1f dB")) {
    audio.SetMIDIGainDb(midi_gain);
  }
  save_on_release();

  bool midi_reverb = audio.midi_reverb();
  if (ImGui::Checkbox(Tr("MIDI 空间混响 (Freeverb)", "MIDI Reverb (Freeverb)"),
                      &midi_reverb)) {
    audio.SetMIDIReverb(midi_reverb);
    SaveSettings();
  }

  const std::string active_sf = audio.active_midi_soundfont();
  const std::string sf_preview =
      active_sf.empty() ? std::string(Tr("自动/未加载", "Auto / Not loaded"))
                        : PathBaseName(active_sf);
  if (ImGui::BeginCombo(Tr("MIDI 音色库 (SF2/DLS)", "MIDI SoundFont"),
                        sf_preview.c_str())) {
    if (soundfonts_stale_) {
      soundfonts_ = audio.AvailableSoundFonts();
      soundfonts_stale_ = false;
    }
    if (soundfonts_.empty()) {
      ImGui::TextDisabled("%s", Tr("未发现 .sf2 / .dls 音色库",
                                   "No .sf2 / .dls soundfonts found"));
    }
    for (const auto& sf : soundfonts_) {
      const bool selected = (sf == active_sf);
      const std::string label = PathBaseName(sf) + "##" + sf;
      if (ImGui::Selectable(label.c_str(), selected)) {
        if (audio.SetMIDISoundFont(sf)) {
          SaveSettings();
          ShowToast(std::string("SoundFont: ") + PathBaseName(sf));
        }
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", sf.c_str());
    }
    ImGui::EndCombo();
  } else {
    soundfonts_stale_ = true;
  }
  if (!active_sf.empty())
    ImGui::TextDisabled("%s", active_sf.c_str());
}

void ImGuiManager::BuildToolboxPanel() {
  auto& bridge = ToolboxBridge::Get();
  const uint64_t now = SDL_GetTicks();
  if (now - last_toolbox_refresh_ms_ >= 400) {
    last_toolbox_refresh_ms_ = now;
    bridge.SetRanges(switch_base_id_, variable_base_id_);
    bridge.PushCommand({ToolboxCommand::Type::kRefresh});
  }

  const ToolboxSnapshot snap = bridge.Snapshot();

  ImGui::Text("%s %s", Tr("当前场景:", "Scene:"),
              snap.scene_name.empty() ? "-" : snap.scene_name.c_str());
  if (snap.has_map) {
    ImGui::SameLine();
    ImGui::TextDisabled("  |  %s #%d  (%d, %d)", Tr("地图", "Map"), snap.map_id,
                        snap.player_x, snap.player_y);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(Tr("刷新", "Refresh"))) {
    bridge.SetRanges(switch_base_id_, variable_base_id_);
    bridge.PushCommand({ToolboxCommand::Type::kRefresh});
  }

  ImGui::Spacing();

  bool noclip = snap.player_through;
  if (ImGui::Checkbox(Tr("穿墙模式 (No-Clip)", "No-Clip (Through)"), &noclip)) {
    ToolboxCommand cmd;
    cmd.type = ToolboxCommand::Type::kSetNoClip;
    cmd.bool_value = noclip;
    bridge.PushCommand(std::move(cmd));
  }
  ImGui::SameLine();
  if (ImGui::Button(Tr("随时存档 (Scene_Save)", "Force Save"))) {
    bridge.PushCommand({ToolboxCommand::Type::kOpenSaveMenu});
  }
  ImGui::SameLine();
  if (ImGui::Button(Tr("全员满血满蓝", "Full Heal"))) {
    bridge.PushCommand({ToolboxCommand::Type::kHealParty});
  }

  if (snap.has_party) {
    if (!gold_initialized_) {
      edit_gold_value_ = static_cast<int32_t>(
          std::clamp<int64_t>(snap.gold, 0, 99999999));
      gold_initialized_ = true;
    }
    ImGui::Text("%s %lld", Tr("当前金钱:", "Gold:"),
                static_cast<long long>(snap.gold));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(U(110.0f));
    ImGui::InputInt("##gold_edit", &edit_gold_value_, 0, 0);
    ImGui::SameLine();
    if (ImGui::SmallButton(Tr("设为该值", "Set"))) {
      ToolboxCommand cmd;
      cmd.type = ToolboxCommand::Type::kSetGold;
      cmd.int_value = std::max(0, edit_gold_value_);
      bridge.PushCommand(std::move(cmd));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+10000")) {
      ToolboxCommand cmd;
      cmd.type = ToolboxCommand::Type::kAddGold;
      cmd.int_value = 10000;
      bridge.PushCommand(std::move(cmd));
    }
  }

  ImGui::Spacing();
  if (ImGui::BeginTabBar("##toolbox_subtabs")) {
    if (ImGui::BeginTabItem(Tr("开关 ($game_switches)", "Switches"))) {
      ImGui::SetNextItemWidth(U(100.0f));
      if (ImGui::InputInt(Tr("起始编号##sw_base", "Start ID##sw_base"),
                          &switch_base_id_, 20, 100)) {
        switch_base_id_ = std::clamp(switch_base_id_, 1, 9980);
        bridge.SetRanges(switch_base_id_, variable_base_id_);
        bridge.PushCommand({ToolboxCommand::Type::kRefresh});
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("<< -20")) {
        switch_base_id_ = std::max(1, switch_base_id_ - 20);
        bridge.SetRanges(switch_base_id_, variable_base_id_);
        bridge.PushCommand({ToolboxCommand::Type::kRefresh});
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("+20 >>")) {
        switch_base_id_ = std::min(9980, switch_base_id_ + 20);
        bridge.SetRanges(switch_base_id_, variable_base_id_);
        bridge.PushCommand({ToolboxCommand::Type::kRefresh});
      }

      if (ImGui::BeginChild("##sw_scroll", ImVec2(0.0f, U(180.0f)),
                            ImGuiChildFlags_Borders)) {
        if (ImGui::BeginTable("##sw_table", 3,
                              ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_BordersInnerH)) {
          ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed,
                                  U(52.0f));
          ImGui::TableSetupColumn(Tr("名称", "Name"),
                                  ImGuiTableColumnFlags_WidthStretch);
          ImGui::TableSetupColumn(Tr("状态", "State"),
                                  ImGuiTableColumnFlags_WidthFixed, U(70.0f));
          ImGui::TableHeadersRow();
          for (const auto& sw : snap.switches) {
            ImGui::TableNextRow();
            ImGui::PushID(sw.id);
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%04d", sw.id);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(sw.name.empty() ? "-" : sw.name.c_str());
            ImGui::TableSetColumnIndex(2);
            if (sw.value) {
              ImGui::PushStyleColor(ImGuiCol_Button,
                                    ImVec4(0.18f, 0.56f, 0.28f, 1.0f));
            }
            if (ImGui::SmallButton(sw.value ? "ON " : "OFF")) {
              ToolboxCommand cmd;
              cmd.type = ToolboxCommand::Type::kSetSwitch;
              cmd.id = sw.id;
              cmd.bool_value = !sw.value;
              bridge.PushCommand(std::move(cmd));
            }
            if (sw.value)
              ImGui::PopStyleColor();
            ImGui::PopID();
          }
          ImGui::EndTable();
        }
      }
      ImGui::EndChild();
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(Tr("变量 ($game_variables)", "Variables"))) {
      ImGui::SetNextItemWidth(U(100.0f));
      if (ImGui::InputInt(Tr("起始编号##var_base", "Start ID##var_base"),
                          &variable_base_id_, 20, 100)) {
        variable_base_id_ = std::clamp(variable_base_id_, 1, 9980);
        bridge.SetRanges(switch_base_id_, variable_base_id_);
        bridge.PushCommand({ToolboxCommand::Type::kRefresh});
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("<< -20##v")) {
        variable_base_id_ = std::max(1, variable_base_id_ - 20);
        bridge.SetRanges(switch_base_id_, variable_base_id_);
        bridge.PushCommand({ToolboxCommand::Type::kRefresh});
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("+20 >>##v")) {
        variable_base_id_ = std::min(9980, variable_base_id_ + 20);
        bridge.SetRanges(switch_base_id_, variable_base_id_);
        bridge.PushCommand({ToolboxCommand::Type::kRefresh});
      }

      ImGui::SetNextItemWidth(U(85.0f));
      ImGui::InputInt(Tr("修改ID", "Edit ID"), &edit_var_id_, 1, 10);
      edit_var_id_ = std::clamp(edit_var_id_, 1, 9999);
      ImGui::SameLine();
      ImGui::SetNextItemWidth(U(100.0f));
      ImGui::InputInt(Tr("新值", "Value"), &edit_var_value_, 1, 100);
      ImGui::SameLine();
      if (ImGui::SmallButton(Tr("写入变量", "Apply"))) {
        ToolboxCommand cmd;
        cmd.type = ToolboxCommand::Type::kSetVariable;
        cmd.id = edit_var_id_;
        cmd.int_value = edit_var_value_;
        bridge.PushCommand(std::move(cmd));
      }

      if (ImGui::BeginChild("##var_scroll", ImVec2(0.0f, U(150.0f)),
                            ImGuiChildFlags_Borders)) {
        if (ImGui::BeginTable("##var_table", 3,
                              ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_BordersInnerH)) {
          ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed,
                                  U(52.0f));
          ImGui::TableSetupColumn(Tr("名称", "Name"),
                                  ImGuiTableColumnFlags_WidthStretch);
          ImGui::TableSetupColumn(Tr("当前值", "Value"),
                                  ImGuiTableColumnFlags_WidthFixed, U(100.0f));
          ImGui::TableHeadersRow();
          for (const auto& v : snap.variables) {
            ImGui::TableNextRow();
            ImGui::PushID(v.id);
            ImGui::TableSetColumnIndex(0);
            char id_btn[16] = {};
            std::snprintf(id_btn, sizeof(id_btn), "%04d", v.id);
            if (ImGui::SmallButton(id_btn)) {
              edit_var_id_ = v.id;
              if (v.is_integer)
                edit_var_value_ = static_cast<int32_t>(
                    std::clamp<int64_t>(v.int_value, -99999999, 99999999));
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(v.name.empty() ? "-" : v.name.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(v.value.c_str());
            ImGui::PopID();
          }
          ImGui::EndTable();
        }
      }
      ImGui::EndChild();
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(Tr("Ruby 控制台", "Ruby Eval"))) {
      ImGui::SetNextItemWidth(-U(84.0f));
      const bool enter_pressed = ImGui::InputText(
          "##ruby_eval", ruby_eval_buf_, sizeof(ruby_eval_buf_),
          ImGuiInputTextFlags_EnterReturnsTrue);
      ImGui::SameLine();
      if ((ImGui::Button(Tr("执行", "Run")) || enter_pressed) &&
          ruby_eval_buf_[0] != '\0') {
        ToolboxCommand cmd;
        cmd.type = ToolboxCommand::Type::kEvalRuby;
        cmd.text = ruby_eval_buf_;
        bridge.PushCommand(std::move(cmd));
      }
      if (!snap.eval_output.empty()) {
        if (ImGui::BeginChild("##eval_out", ImVec2(0.0f, U(140.0f)),
                              ImGuiChildFlags_Borders)) {
          ImGui::TextWrapped("%s", snap.eval_output.c_str());
        }
        ImGui::EndChild();
      }
      ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
  }

  if (!snap.last_status.empty()) {
    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.45f, 0.88f, 0.60f, 1.0f), "%s",
                       snap.last_status.c_str());
  }
}

void ImGuiManager::BuildConsolePanel() {
  std::vector<LogEntry> latest;
  const uint64_t serial = GetRecentLogs(latest);
  if (serial != log_cache_serial_) {
    log_cache_ = std::move(latest);
    log_cache_serial_ = serial;
  }

  ImGui::Checkbox("INFO", &log_show_info_);
  ImGui::SameLine();
  ImGui::Checkbox("WARN", &log_show_warn_);
  ImGui::SameLine();
  ImGui::Checkbox("ERROR", &log_show_error_);
  ImGui::SameLine();
  ImGui::Checkbox(Tr("自动滚底", "Auto-scroll"), &log_auto_scroll_);

  ImGui::SetNextItemWidth(U(180.0f));
  ImGui::InputTextWithHint("##log_filter", Tr("关键词过滤...", "Filter..."),
                           log_filter_buf_, sizeof(log_filter_buf_));
  ImGui::SameLine();
  if (ImGui::SmallButton(Tr("清空", "Clear"))) {
    ClearRecentLogs();
    log_cache_.clear();
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(Tr("复制全部", "Copy All"))) {
    std::string all;
    for (const auto& entry : log_cache_) {
      all += entry.text;
      all.push_back('\n');
    }
    SDL_SetClipboardText(all.c_str());
    ShowToast(Tr("日志已复制到剪贴板", "Logs copied to clipboard"), 1.8);
  }

  ImGui::Spacing();
  if (ImGui::BeginChild("##log_scroll", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    for (const auto& entry : log_cache_) {
      if (entry.level == LogLevel::kError && !log_show_error_)
        continue;
      if (entry.level == LogLevel::kWarn && !log_show_warn_)
        continue;
      if ((entry.level == LogLevel::kInfo || entry.level == LogLevel::kDebug ||
           entry.level == LogLevel::kTrace) &&
          !log_show_info_)
        continue;
      if (!ContainsCaseInsensitive(entry.text, log_filter_buf_))
        continue;

      ImVec4 color(0.88f, 0.90f, 0.93f, 1.0f);
      if (entry.level == LogLevel::kError)
        color = ImVec4(1.0f, 0.42f, 0.42f, 1.0f);
      else if (entry.level == LogLevel::kWarn)
        color = ImVec4(1.0f, 0.78f, 0.30f, 1.0f);
      ImGui::TextColored(color, "%s", entry.text.c_str());
    }
    if (log_auto_scroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 10.0f)
      ImGui::SetScrollHereY(1.0f);
  }
  ImGui::EndChild();
}

void ImGuiManager::BuildEnginePanel() {
  auto& config = Config::Get();
  const auto text_or = [](const std::string& value) {
    return value.empty() ? std::string("unknown") : value;
  };

  // Language switcher.
  static constexpr const char* kLangValues[] = {"", "zh", "en"};
  const char* lang_labels[] = {"自动 (Auto)", "简体中文", "English"};
  int lang_idx = 0;
  if (SDL_strcasecmp(config.platform.ui_language.c_str(), "zh") == 0)
    lang_idx = 1;
  else if (SDL_strcasecmp(config.platform.ui_language.c_str(), "en") == 0)
    lang_idx = 2;
  if (ImGui::Combo(Tr("界面语言 / UI Language", "UI Language / 界面语言"),
                   &lang_idx, lang_labels, 3)) {
    config.platform.ui_language = kLangValues[lang_idx];
    RefreshLanguage();
    SaveSettings();
  }

  ImGui::Spacing();
  bool legacy_mode = config.compat.legacy_mode;
  if (ImGui::Checkbox(
          Tr("老游戏兼容模式 (CP932/GBK自动转码 + Ruby 1.8语法修复，重启生效)",
             "Legacy Script Compat (CP932/GBK + Ruby 1.8 syntax, restart)"),
          &legacy_mode)) {
    config.compat.legacy_mode = legacy_mode;
    SaveSettings();
  }

  bool win32_shim = config.compat.win32_safe_shim;
  if (ImGui::Checkbox(
          Tr("Win32API 安全代理 (FindWindow/Alt+Enter/MCI 实时生效)",
             "Win32API Safe Hybrid Shim (FindWindow/Alt+Enter/MCI, live)"),
          &win32_shim)) {
    config.compat.win32_safe_shim = win32_shim;
    SaveSettings();
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  DrawInfoRows(
      "##engine_build",
      {
          {"Engine", "URGE-Plus (C++20 / Dawn WebGPU / CRuby 4.0)"},
          {"RGSS", RgssLabel(config.game.rgss)},
          {"INI", config.filename()},
          {"Preload", config.compat.preload_script.empty()
                          ? std::string("-")
                          : config.compat.preload_script},
          {"Commit", text_or(system_info::git_commit())},
          {"Build", text_or(system_info::build_time())},
      });

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  char memory[32] = {};
  const uint64_t memory_mb = system_info::memory_mb();
  if (memory_mb != 0) {
    std::snprintf(memory, sizeof(memory), "%.1f GB",
                  static_cast<double>(memory_mb) / 1024.0);
  } else {
    std::snprintf(memory, sizeof(memory), "unknown");
  }

  const std::string cpu = system_info::cpu_model() + "  (" +
                          std::to_string(system_info::cpu_cores()) + " cores)";

  DrawInfoRows("##engine_system",
               {
                   {"OS", text_or(system_info::os_version())},
                   {"CPU", cpu},
                   {"Memory", memory},
               });
}

void ImGuiManager::BuildAboutPanel() {
  ImGui::TextUnformatted("URGE-Plus — Next-Gen Universal RGSS1/2/3 Engine");
  ImGui::TextDisabled(
      "%s",
      Tr("基于 Admenri/urge (MIT) 深度定制：外部通用启动器、实时超分、倍速、MIDI "
         "调音、老游戏兼容与玩家工具箱。",
         "Customized fork of Admenri/urge (MIT): Universal launcher, live "
         "upscalers, speed control, MIDI DSP, legacy compat & player toolbox."));
  ImGui::Spacing();

  if (ImGui::Button(Tr("打开 URGE-Plus 仓库", "Open URGE-Plus Fork")))
    SDL_OpenURL("https://github.com/huangyanxu/urge");
  ImGui::SameLine();
  if (ImGui::Button(Tr("打开上游 Admenri/urge", "Open Upstream Admenri/urge")))
    SDL_OpenURL("https://github.com/Admenri/urge");

  ImGui::Spacing();
  if (ImGui::BeginChild("##license", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders)) {
    ImGui::TextUnformatted(LicenseText().c_str());
  }
  ImGui::EndChild();
}

namespace {

struct PhaseStyle {
  FramePhase phase;
  const char* label;
  ImVec4 color;
};

const PhaseStyle kPhaseStyles[kFramePhaseCount] = {
    {FramePhase::kScript, "Scripts", ImVec4(0.96f, 0.66f, 0.26f, 1.0f)},
    {FramePhase::kUpdate, "Graphics::Update",
     ImVec4(0.36f, 0.63f, 0.96f, 1.0f)},
    {FramePhase::kBitmap, "BitmapQueue", ImVec4(0.30f, 0.82f, 0.72f, 1.0f)},
    {FramePhase::kPresent, "Present", ImVec4(0.71f, 0.50f, 0.96f, 1.0f)},
    {FramePhase::kOther, "Other", ImVec4(0.55f, 0.58f, 0.63f, 1.0f)},
};

constexpr float kTwoPi = 6.28318530718f;

void DrawPhaseDonut(const FrameTimings& timings, float radius) {
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 center(origin.x + radius, origin.y + radius);

  int visible = 0;
  for (const PhaseStyle& style : kPhaseStyles) {
    if (timings.phase(style.phase) > 0.0)
      ++visible;
  }

  const double total = timings.total_ms;
  if (total > 0.0 && visible > 0) {
    const float gap = visible > 1 ? 0.02f : 0.0f;
    float angle = -kTwoPi * 0.25f;

    ImVector<ImVec2> points;
    for (const PhaseStyle& style : kPhaseStyles) {
      const double value = timings.phase(style.phase);
      if (value <= 0.0)
        continue;

      const float sweep = static_cast<float>(value / total) * kTwoPi;
      const float begin = angle + gap * 0.5f;
      const float end = angle + sweep - gap * 0.5f;
      angle += sweep;
      if (end <= begin)
        continue;

      const int segments = std::max(
          2, static_cast<int>(std::ceil((end - begin) / kTwoPi * 120.0f)));

      points.clear();
      points.push_back(center);
      for (int i = 0; i <= segments; ++i) {
        const float a =
            begin + (end - begin) * static_cast<float>(i) / segments;
        points.push_back(ImVec2(center.x + std::cos(a) * radius,
                                center.y + std::sin(a) * radius));
      }

      draw->AddConvexPolyFilled(points.Data, points.Size,
                                ImGui::GetColorU32(style.color));
    }
  } else {
    draw->AddCircleFilled(center, radius, ImGui::GetColorU32(ImGuiCol_FrameBg),
                          64);
  }

  draw->AddCircleFilled(center, radius * 0.62f,
                        ImGui::GetColorU32(ImGuiCol_WindowBg), 64);

  char value[32];
  snprintf(value, sizeof(value), "%.1f", total);
  const ImVec2 value_size = ImGui::CalcTextSize(value);
  const ImVec2 unit_size = ImGui::CalcTextSize("ms");
  draw->AddText(
      ImVec2(center.x - value_size.x * 0.5f, center.y - value_size.y * 0.92f),
      ImGui::GetColorU32(ImGuiCol_Text), value);
  draw->AddText(
      ImVec2(center.x - unit_size.x * 0.5f, center.y + value_size.y * 0.08f),
      ImGui::GetColorU32(ImGuiCol_TextDisabled), "ms");

  ImGui::Dummy(ImVec2(radius * 2.0f, radius * 2.0f));
}

void DrawPhaseLegend(const FrameTimings& timings, float width) {
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImGuiStyle& style = ImGui::GetStyle();

  const double total = timings.total_ms;
  const float line = ImGui::GetTextLineHeight();
  const float row_height = line + style.ItemSpacing.y * 0.5f;
  const float box = line * 0.7f;

  const ImVec2 start = ImGui::GetCursorScreenPos();
  const float right = start.x + width;
  float y = start.y;

  for (const PhaseStyle& style_entry : kPhaseStyles) {
    const double value = timings.phase(style_entry.phase);
    const double share = total > 0.0 ? value / total * 100.0 : 0.0;

    char text[64];
    snprintf(text, sizeof(text), "%.2f ms   %.1f%%", value, share);
    const ImVec2 text_size = ImGui::CalcTextSize(text);

    const float value_x = right - text_size.x;
    const float label_x = start.x + box + style.ItemSpacing.x;

    draw->AddRectFilled(ImVec2(start.x, y + (line - box) * 0.5f),
                        ImVec2(start.x + box, y + (line + box) * 0.5f),
                        ImGui::GetColorU32(style_entry.color), 2.0f);

    draw->PushClipRect(
        ImVec2(label_x, y),
        ImVec2(std::max(label_x, value_x - style.ItemSpacing.x), y + line),
        true);
    draw->AddText(ImVec2(label_x, y), ImGui::GetColorU32(ImGuiCol_Text),
                  style_entry.label);
    draw->PopClipRect();

    draw->AddText(ImVec2(value_x, y), ImGui::GetColorU32(ImGuiCol_TextDisabled),
                  text);

    y += row_height;
  }

  ImGui::Dummy(ImVec2(width, y - start.y));
}

float ParseGeometry(const std::string& text, float fallback) {
  if (text.empty())
    return fallback;

  char* end = nullptr;
  const float value = std::strtof(text.c_str(), &end);
  if (end == text.c_str() || *end != '\0' || !std::isfinite(value))
    return fallback;
  return value;
}

}

void ImGuiManager::LoadFpsGeometry() {
  fps_geometry_loaded_ = true;

  auto& config = Config::Get();

  fps_window_.width =
      ParseGeometry(config.GetValue("Debug", "FpsWindowWidth"), 0.0f);
  fps_window_.height =
      ParseGeometry(config.GetValue("Debug", "FpsWindowHeight"), 0.0f);
  fps_window_.custom = fps_window_.width > 0.0f && fps_window_.height > 0.0f;

  const float x = ParseGeometry(config.GetValue("Debug", "FpsWindowX"), -1.0f);
  const float y = ParseGeometry(config.GetValue("Debug", "FpsWindowY"), -1.0f);

  fps_window_has_position_ = x >= 0.0f && y >= 0.0f;
  fps_window_x_ = x;
  fps_window_y_ = y;
}

void ImGuiManager::SaveFpsGeometry() {
  auto& config = Config::Get();

  config.SetValue("Debug", "FpsWindowX",
                  std::to_string(static_cast<int>(fps_window_x_)));
  config.SetValue("Debug", "FpsWindowY",
                  std::to_string(static_cast<int>(fps_window_y_)));

  if (fps_window_.custom) {
    config.SetValue("Debug", "FpsWindowWidth",
                    std::to_string(static_cast<int>(fps_window_.width)));
    config.SetValue("Debug", "FpsWindowHeight",
                    std::to_string(static_cast<int>(fps_window_.height)));
  }

  ExceptionState save_state;
  config.Save(save_state);
  if (save_state.HadException())
    LOGGER_ERROR("[ImGui] {}", save_state.message());
}

void ImGuiManager::BuildFPSWindow() {
  const ImGuiViewport* viewport = ImGui::GetMainViewport();

  if (!fps_geometry_loaded_)
    LoadFpsGeometry();

  const float margin = U(12.0f);
  const ImVec2 display = viewport->Size;

  const ImVec2 default_size(U(340.0f), U(390.0f));

  FpsWindowGeometry& geometry = fps_window_;

  ImVec2 size(geometry.width * ui_scale_, geometry.height * ui_scale_);
  if (!geometry.custom || size.x < 1.0f || size.y < 1.0f)
    size = default_size;

  ImVec2 pos(fps_window_x_ * ui_scale_, fps_window_y_ * ui_scale_);
  if (!fps_window_has_position_)
    pos = ImVec2(viewport->Pos.x + display.x - size.x - margin,
                 viewport->Pos.y + margin);

  ImGui::SetNextWindowPos(pos, ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSizeConstraints(ImVec2(U(148.0f), U(44.0f)),
                                      ImVec2(display.x, display.y));

  if (!ImGui::Begin("Frame monitor", nullptr, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }

  {
    const ImVec2 actual_pos = ImGui::GetWindowPos();
    const ImVec2 actual_size = ImGui::GetWindowSize();

    if (std::abs(actual_size.x - size.x) > 1.0f ||
        std::abs(actual_size.y - size.y) > 1.0f)
      geometry.custom = true;

    const float width = actual_size.x / ui_scale_;
    const float height = actual_size.y / ui_scale_;
    if (std::abs(actual_pos.x / ui_scale_ - fps_window_x_) > 0.5f ||
        std::abs(actual_pos.y / ui_scale_ - fps_window_y_) > 0.5f ||
        std::abs(width - geometry.width) > 0.5f ||
        std::abs(height - geometry.height) > 0.5f) {
      fps_window_x_ = actual_pos.x / ui_scale_;
      fps_window_y_ = actual_pos.y / ui_scale_;
      geometry.width = width;
      geometry.height = height;
      fps_window_has_position_ = true;
      fps_geometry_dirty_ = true;
    }

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      const float right = viewport->Pos.x + display.x;
      const float bottom = viewport->Pos.y + display.y;

      ImVec2 fixed = actual_pos;
      if (fixed.x + actual_size.x > right)
        fixed.x = right - actual_size.x;
      if (fixed.y + actual_size.y > bottom)
        fixed.y = bottom - actual_size.y;

      fixed.x = std::min(std::max(fixed.x, viewport->Pos.x),
                         std::max(viewport->Pos.x, right - U(64.0f)));
      fixed.y = std::min(std::max(fixed.y, viewport->Pos.y),
                         std::max(viewport->Pos.y, bottom - U(28.0f)));

      if (fixed.x != actual_pos.x || fixed.y != actual_pos.y) {
        ImGui::SetWindowPos(fixed);
        fps_window_x_ = fixed.x / ui_scale_;
        fps_window_y_ = fixed.y / ui_scale_;
        fps_geometry_dirty_ = true;
      }
    }
  }

  if (fps_geometry_dirty_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    SaveFpsGeometry();
    fps_geometry_dirty_ = false;
  }

  const RenderStats& stats = GetRenderStats();
  const FrameTimeHistory& history = stats.present_history;

  // A short rolling rate keeps ordinary pacing jitter from dominating the
  // graph; divide the actual number of frames by the elapsed wall time.
  constexpr double kFpsWindowMs = 250.0;
  fps_samples_.clear();
  double elapsed_ms = 0.0;
  size_t first = 0;
  for (size_t i = 0; i < history.size(); ++i) {
    elapsed_ms += history.At(i);
    while (first < i && elapsed_ms - history.At(first) >= kFpsWindowMs)
      elapsed_ms -= history.At(first++);
    if (elapsed_ms >= kFpsWindowMs) {
      fps_samples_.push_back(
          static_cast<float>(1000.0 * (i - first + 1) / elapsed_ms));
    }
  }

  if (fps_samples_.empty())
    ImGui::TextUnformatted("Measuring FPS...");
  else
    ImGui::Text("Current FPS: %.1f", fps_samples_.back());

  const int plot_count = static_cast<int>(fps_samples_.size());
  if (plot_count >= 2) {
    const float peak = *std::max_element(fps_samples_.begin(), fps_samples_.end());
    const float plot_max = std::max(30.0f, std::ceil(peak * 1.1f / 15.0f) * 15.0f);
    ImGui::TextDisabled("FPS history (0-%.0f FPS)", plot_max);
    ImGui::PushStyleColor(ImGuiCol_PlotLines,
                          ImGui::GetStyleColorVec4(ImGuiCol_SliderGrab));
    ImGui::PushStyleColor(ImGuiCol_PlotLinesHovered,
                          ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
    ImGui::PlotLines("##fps_history", fps_samples_.data(), plot_count, 0, nullptr,
                     0.0f, plot_max, ImVec2(-FLT_MIN, U(64.0f)));
    ImGui::PopStyleColor(2);
  }

  ImGui::Spacing();
  const FrameTimings& timings = stats.timings;
  const float radius = U(50.0f);
  const float available = ImGui::GetContentRegionAvail().x;
  if (available > radius * 2.0f)
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         (available - radius * 2.0f) * 0.5f);
  DrawPhaseDonut(timings, radius);

  ImGui::Spacing();
  DrawPhaseLegend(timings, ImGui::GetContentRegionAvail().x);

  ImGui::Spacing();
  if (plot_count >= 2 && ImGui::TreeNode("FPS samples")) {
    if (ImGui::BeginTable("##fps_samples", 2, ImGuiTableFlags_RowBg)) {
      ImGui::TableSetupColumn("Sample");
      ImGui::TableSetupColumn("FPS");
      ImGui::TableHeadersRow();
      ImGuiListClipper clipper;
      clipper.Begin(plot_count);
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::Text("%d", i);
          ImGui::TableSetColumnIndex(1);
          ImGui::Text("%.1f", fps_samples_[i]);
        }
      }
      ImGui::EndTable();
    }
    ImGui::TreePop();
  }

  ImGui::End();
}

void ImGuiManager::StoreDisplaySettings() {
  auto& graphics = Graphics::Get();
  auto& settings = Config::Get().display;

  settings.fullscreen = graphics.Attr_Fullscreen().value_or(false);
  settings.vsync = graphics.Attr_VSync().value_or(true);
  settings.frame_skip = graphics.Attr_FrameSkip().value_or(true);
}

void ImGuiManager::SaveSettings() {
  Config::Get().key_bindings = Input::Get().GetKeyBindings();
  ExceptionState save_state;
  Config::Get().Save(save_state);
  if (save_state.HadException())
    LOGGER_ERROR("[ImGui] {}", save_state.message());
}

void ImGuiManager::ApplyUIScale() {
  ImGuiIO& io = ImGui::GetIO();
  ImGuiStyle& style = ImGui::GetStyle();

  const float logical_width =
      static_cast<float>(std::max(1, Graphics::Get().Width()));
  const float logical_height =
      static_cast<float>(std::max(1, Graphics::Get().Height()));
  const float scale =
      std::max(1.0f, std::min(io.DisplaySize.x / logical_width,
                              io.DisplaySize.y / logical_height));

  if (std::abs(scale - ui_scale_) < 0.01f)
    return;

  ui_scale_ = scale;
  LOGGER_INFO("debug UI scale {:.2f}", scale);

  style = BaseStyle();
  style.ScaleAllSizes(scale);
  style.FontScaleMain = scale;
}

}
