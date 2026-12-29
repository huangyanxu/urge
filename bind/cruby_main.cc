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

#include "bind/cruby_main.h"

#include "bind/autogen/binding_init.h"
#include "bind/cruby_utils.h"
#include "bind/legacy-ruby-compat/legacy_ruby_compat.h"
#include "bind/script_loop.h"
#include "core/common/logger.h"
#include "core/font/font.h"
#include "core/graphics/graphics.h"
#include "core/render/toolbox_bridge.h"
#include "core/system/config.h"
#include "core/system/filesystem.h"
#include "core/system/ini_encoding.h"

#include "bind/rpg_rgss1.h"
#include "bind/rpg_rgss2.h"
#include "bind/rpg_rgss3.h"

#include "zlib.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "SDL3/SDL_iostream.h"
#include "SDL3/SDL_timer.h"

extern "C" void rb_call_builtin_inits(void);
extern "C" void Init_enc(void);
extern "C" void Init_ext(void);
extern "C" void Init_zlib(void);
#if defined(_WIN32)
extern "C" int ruby_enable_coredump;
#endif

namespace binding {

#if defined(_WIN32)
void BindingMain::UseNativeCrashHandler() {
  // CRuby's Init_signal uses this flag to leave the native fatal handlers
  // alone. On Windows the CRT otherwise calls Ruby's SIGSEGV/SIGILL handler
  // on the main thread before SEH can see the original exception context.
  ruby_enable_coredump = 1;
}
#endif

namespace {

void SetupRuntimeSwitches(const urge::Config& config) {
  if (config.xp() && config.HasCommandLine("debug"))
    rb_gv_set("DEBUG", Qtrue);
  if (!config.xp() && config.HasCommandLine("test"))
    rb_gv_set("TEST", Qtrue);
  if (config.HasCommandLine("btest"))
    rb_gv_set("BTEST", Qtrue);
}

static VALUE RGSSLoadData(urge::ExceptionState& exception_state,
                          const char* filename) {
  auto stream = urge::IOService::Get().OpenReadRaw(exception_state, filename);
  if (exception_state.HadException())
    return Qnil;
  size_t data_size = 0;
  auto data_ptr = SDL_LoadFile_IO(stream, &data_size, true);

  if (!data_ptr) {
    exception_state.Throw(urge::ExceptionState::kIOError,
                          "could not read {}: {}", filename, SDL_GetError());
    return Qnil;
  }

  struct FileBuffer {
    void* data;
    size_t size;
  } buffer{data_ptr, data_size};
  const VALUE raw = reinterpret_cast<VALUE>(&buffer);
  VALUE data = rb_ensure(
      [](VALUE raw) -> VALUE {
        const auto& buffer = *reinterpret_cast<FileBuffer*>(raw);
        if (buffer.size > static_cast<size_t>(std::numeric_limits<long>::max()))
          rb_raise(rb_eRangeError, "save data is too large");
        return rb_str_new(static_cast<const char*>(buffer.data),
                          static_cast<long>(buffer.size));
      },
      raw,
      [](VALUE raw) -> VALUE {
        SDL_free(reinterpret_cast<FileBuffer*>(raw)->data);
        return Qnil;
      },
      raw);

  VALUE marshal_klass = rb_const_get(rb_cObject, rb_intern("Marshal"));
  return rb_funcall(marshal_klass, rb_intern("load"), 1, data);
}

RB_FUNC(marshal_load_utf8) {
  VALUE port, proc = Qnil;
  ParseArgs(argc, argv, "o|o", &port, &proc);

  auto string_utf8 = [](VALUE yielded, VALUE self, int argc, const VALUE* argv,
                        VALUE blockarg) -> VALUE {
    // Legacy RGSS byte strings need UTF-8 tagging; explicitly encoded Ruby
    // strings must retain their encoding when restored from a save file.
    if (RB_TYPE_P(yielded, RUBY_T_STRING) &&
        rb_enc_get_index(yielded) == rb_ascii8bit_encindex())
      rb_enc_associate(yielded, rb_utf8_encoding());
    return yielded;
  };

  auto utf8_conv = [](VALUE yielded, VALUE self, int argc, const VALUE* argv,
                      VALUE blockarg) -> VALUE {
    // Legacy RGSS byte strings need UTF-8 tagging; explicitly encoded Ruby
    // strings must retain their encoding when restored from a save file.
    if (RB_TYPE_P(yielded, RUBY_T_STRING) &&
        rb_enc_get_index(yielded) == rb_ascii8bit_encindex())
      rb_enc_associate(yielded, rb_utf8_encoding());
    return rb_funcall(self, rb_intern("call"), 1, yielded);
  };

  VALUE utf8Proc;
  if (NIL_P(proc))
    utf8Proc = rb_proc_new(RUBY_METHOD_FUNC(+string_utf8), Qnil);
  else
    utf8Proc = rb_proc_new(RUBY_METHOD_FUNC(+utf8_conv), proc);

  VALUE marsh = rb_const_get(rb_cObject, rb_intern("Marshal"));
  return rb_funcall(marsh, rb_intern("_load_utf8_"), 2, port, utf8Proc);
}

RB_FUNC(rgss_main) {
  return rb_funcall(rb_block_proc(), rb_intern("call"), 0);
}

RB_FUNC(rgss_stop) {
  urge::ExceptionState exception_state;
  for (;;) {
    urge::Graphics::Get().Update(exception_state);
    RaiseException(exception_state);
  }
  return Qnil;
}

RB_FUNC(load_data) {
  VALUE path = Qnil;
  ParseArgs(argc, argv, "o", &path);
  const char* filename = StringValueCStr(path);

  urge::ExceptionState exception_state;
  VALUE result = RGSSLoadData(exception_state, filename);
  RaiseException(exception_state);
  RB_GC_GUARD(path);
  return result;
}

RB_FUNC(save_data) {
  VALUE data = Qnil, path = Qnil;
  ParseArgs(argc, argv, "oo", &data, &path);
  StringValueCStr(path);
  // Marshal can call the script. Keep the validated path independent of
  // changes to the caller's string and borrow its bytes after the callback.
  path = rb_str_dup(path);
  VALUE dumped = rb_marshal_dump(data, Qnil);
  const char* filename = RSTRING_PTR(path);
  const char* bytes = RSTRING_PTR(dumped);
  long length = RSTRING_LEN(dumped);

  {
    urge::ExceptionState exception_state;
    auto stream = urge::IOService::Get().OpenWrite(exception_state, filename);
    if (stream) {
      // SDL_SaveFile_IO does not propagate errors from automatic close.
      const bool written = SDL_SaveFile_IO(stream, bytes, length, false);
      const bool closed = SDL_CloseIO(stream);
      if (!written || !closed)
        exception_state.Throw(urge::ExceptionState::kStreamError,
                              "Cannot save {}: {}", filename, SDL_GetError());
    }
    RaiseException(exception_state);
  }
  RB_GC_GUARD(path);
  RB_GC_GUARD(dumped);

  return Qnil;
}

std::string RubyExceptionMessage(VALUE exception) {
  VALUE message = rb_obj_as_string(exception);
  VALUE backtrace = rb_funcall(exception, rb_intern("backtrace"), 0);
  VALUE joined = NIL_P(backtrace) ? Qnil :
      rb_funcall(backtrace, rb_intern("join"), 1, rb_str_new_cstr("\n"));
  std::string result = rb_class2name(CLASS_OF(exception));
  result += ": ";
  result.append(RSTRING_PTR(message), RSTRING_LEN(message));
  if (!NIL_P(joined)) {
    result += "\n";
    result.append(RSTRING_PTR(joined), RSTRING_LEN(joined));
  }
  return result;
}

VALUE EvalString(VALUE string, VALUE filename, int32_t* state) {
  using EvaluteContext = struct {
    VALUE string;
    VALUE filename;
  };

  auto evaluate = [](VALUE parameter) -> VALUE {
    EvaluteContext* context = reinterpret_cast<EvaluteContext*>(parameter);
    return EvalRubyScript(context->string, context->filename);
  };

  EvaluteContext context = {string, filename};
  return rb_protect(evaluate, reinterpret_cast<VALUE>(&context), state);
}

struct LoopState {
  enum class Command { kNone, kRun, kCleanup };
  Command command = Command::kNone;

  bool initialized = false;
  bool finished = false;
  bool cleaned_up = false;

  bool failed = false;
  bool exited = false;
  std::string message;

  double smooth = 1.0;
  double elapsed = 0.0;
  uint64_t last_tick = 0;
};

LoopState g_loop;

urge::ExceptionState* g_init_exception = nullptr;

int32_t FramesDue(double delta_rate) {
  g_loop.smooth = g_loop.smooth * 0.8 + std::min(delta_rate, 2.0) * 0.2;

  if (g_loop.smooth >= 0.9) {
    g_loop.elapsed = 0.0;
    return static_cast<int32_t>(std::lround(g_loop.smooth));
  }

  g_loop.elapsed += delta_rate;
  if (g_loop.elapsed >= 1.0) {
    g_loop.elapsed -= 1.0;
    return 1;
  }

  return 0;
}

#if !defined(URGE_RUNNER_POLL)

void PresentPacer() {
  script_loop::YieldToHost();
}

#endif

void RecordFailure(VALUE exception) {
  g_loop.failed = true;
  g_loop.exited = rb_obj_class(exception) == rb_eSystemExit;
  g_loop.message = RubyExceptionMessage(exception);
  rb_set_errinfo(Qnil);
}

// --- URGE-Plus Legacy Script Compatibility & Preload Helpers ---

void TranscodeLegacyScriptIfNeeded(std::string& source,
                                   std::string_view script_name) {
  if (source.size() >= 3 && static_cast<unsigned char>(source[0]) == 0xEF &&
      static_cast<unsigned char>(source[1]) == 0xBB &&
      static_cast<unsigned char>(source[2]) == 0xBF) {
    source.erase(0, 3);
  }
  if (source.empty() || urge::ini_encoding::IsUTF8(source))
    return;

  // Heuristic: count Shift_JIS hiragana/katakana two-byte sequences to choose
  // CP932 vs GB18030 ordering.
  size_t sjis_kana = 0;
  for (size_t i = 0; i + 1 < source.size(); ++i) {
    const unsigned char b0 = static_cast<unsigned char>(source[i]);
    const unsigned char b1 = static_cast<unsigned char>(source[i + 1]);
    if ((b0 == 0x82 && b1 >= 0x9F && b1 <= 0xF1) ||
        (b0 == 0x83 && b1 >= 0x40 && b1 <= 0x96)) {
      ++sjis_kana;
      ++i;
    }
  }

  const char* order[3] = {
      sjis_kana > 0 ? "CP932" : "GB18030",
      sjis_kana > 0 ? "GB18030" : "CP932",
      "CP1252",
  };

  std::string converted;
  for (const char* encoding : order) {
    if (urge::ini_encoding::Convert(source, encoding, "UTF-8", converted)) {
      source = std::move(converted);
      LOGGER_INFO("[Compat] Transcoded script '{}' from {} to UTF-8",
                  script_name, encoding);
      return;
    }
  }
}

void MigrateRuby18WhenColon(std::string& source, std::string_view script_name) {
  std::string out;
  out.reserve(source.size() + 64);
  size_t migrated = 0;
  size_t pos = 0;

  while (pos < source.size()) {
    size_t line_end = source.find('\n', pos);
    const bool has_nl = line_end != std::string::npos;
    if (!has_nl)
      line_end = source.size();

    std::string_view line(source.data() + pos, line_end - pos);
    size_t indent = 0;
    while (indent < line.size() &&
           (line[indent] == ' ' || line[indent] == '\t'))
      ++indent;

    size_t colon_pos = std::string::npos;
    if (line.size() >= indent + 5 && line.substr(indent, 4) == "when" &&
        (line[indent + 4] == ' ' || line[indent + 4] == '\t')) {
      bool in_single = false;
      bool in_double = false;
      int paren_depth = 0;
      int ternary_depth = 0;
      for (size_t i = indent + 5; i < line.size(); ++i) {
        const char ch = line[i];
        if (in_single) {
          if (ch == '\\' && i + 1 < line.size())
            ++i;
          else if (ch == '\'')
            in_single = false;
          continue;
        }
        if (in_double) {
          if (ch == '\\' && i + 1 < line.size())
            ++i;
          else if (ch == '"')
            in_double = false;
          continue;
        }
        if (ch == '#')
          break;
        if (ch == '\'') {
          in_single = true;
          continue;
        }
        if (ch == '"') {
          in_double = true;
          continue;
        }
        if (ch == '(' || ch == '[' || ch == '{') {
          ++paren_depth;
          continue;
        }
        if (ch == ')' || ch == ']' || ch == '}') {
          if (paren_depth > 0)
            --paren_depth;
          continue;
        }
        if (paren_depth == 0) {
          if (ch == '?' && i + 1 < line.size() &&
              (line[i + 1] == ' ' || line[i + 1] == '\t')) {
            ++ternary_depth;
            continue;
          }
          if (ch == ':') {
            const char prev = i > 0 ? line[i - 1] : '\0';
            const char next = i + 1 < line.size() ? line[i + 1] : '\0';
            if (prev != ':' && next != ':' &&
                (next == '\0' || next == ' ' || next == '\t' || next == '\r' ||
                 next == '#' || next == ';')) {
              if (ternary_depth > 0) {
                --ternary_depth;
              } else {
                colon_pos = i;
                break;
              }
            }
          }
        }
      }
    }

    if (colon_pos != std::string::npos) {
      out.append(line.substr(0, colon_pos));
      out.append(" then");
      out.append(line.substr(colon_pos + 1));
      ++migrated;
    } else {
      out.append(line);
    }

    if (has_nl)
      out.push_back('\n');
    pos = has_nl ? line_end + 1 : source.size();
  }

  if (migrated > 0) {
    source = std::move(out);
    LOGGER_INFO("[Compat] Migrated {} Ruby 1.8 'when ...:' clause(s) in '{}'",
                migrated, script_name);
  }
}

void RunPreloadScriptIfConfigured() {
  const auto& config = urge::Config::Get();
  std::string path = config.compat.preload_script;
  if (path.empty())
    return;

  std::replace(path.begin(), path.end(), '\\', '/');
  SDL_IOStream* stream = nullptr;
  const bool absolute = !path.empty() &&
                        (path[0] == '/' ||
                         (path.size() > 2 && path[1] == ':' && path[2] == '/'));
  if (absolute) {
    stream = SDL_IOFromFile(path.c_str(), "rb");
  } else {
    urge::ExceptionState err;
    stream = urge::IOService::Get().OpenReadRaw(err, path);
    if (!stream && !config.platform.launcher_dir.empty()) {
      const std::string fallback = config.platform.launcher_dir + "/" + path;
      stream = SDL_IOFromFile(fallback.c_str(), "rb");
    }
  }
  if (!stream) {
    LOGGER_WARN("[Compat] PreloadScript '{}' could not be opened", path);
    return;
  }

  size_t size = 0;
  void* ptr = SDL_LoadFile_IO(stream, &size, true);
  if (!ptr || size == 0) {
    if (ptr)
      SDL_free(ptr);
    return;
  }

  std::string source(static_cast<const char*>(ptr), size);
  SDL_free(ptr);
  if (config.compat.legacy_mode) {
    TranscodeLegacyScriptIfNeeded(source, path);
    MigrateRuby18WhenColon(source, path);
  }

  VALUE code = rb_utf8_str_new(source.data(), static_cast<long>(source.size()));
  VALUE name = rb_utf8_str_new(path.data(), static_cast<long>(path.size()));
  int state = 0;
  LOGGER_INFO("[Compat] Evaluating PreloadScript: {}", path);
  EvalString(code, name, &state);
  if (state) {
    VALUE exc = rb_errinfo();
    LOGGER_ERROR("[Compat] PreloadScript error: {}", RubyExceptionMessage(exc));
    rb_set_errinfo(Qnil);
  }
}

// --- URGE-Plus Safe Main-Thread Ruby Bridge for F1 Player Toolbox ---

bool SafeRubyCall0(VALUE receiver, ID method, VALUE& out) {
  struct Ctx {
    VALUE recv;
    ID mid;
  } ctx{receiver, method};
  int state = 0;
  out = rb_protect(
      [](VALUE arg) -> VALUE {
        auto* c = reinterpret_cast<Ctx*>(arg);
        return rb_funcall(c->recv, c->mid, 0);
      },
      reinterpret_cast<VALUE>(&ctx), &state);
  if (state) {
    rb_set_errinfo(Qnil);
    out = Qnil;
    return false;
  }
  return true;
}

bool SafeRubyCall1(VALUE receiver, ID method, VALUE a0, VALUE& out) {
  struct Ctx {
    VALUE recv;
    ID mid;
    VALUE arg0;
  } ctx{receiver, method, a0};
  int state = 0;
  out = rb_protect(
      [](VALUE arg) -> VALUE {
        auto* c = reinterpret_cast<Ctx*>(arg);
        return rb_funcall(c->recv, c->mid, 1, c->arg0);
      },
      reinterpret_cast<VALUE>(&ctx), &state);
  if (state) {
    rb_set_errinfo(Qnil);
    out = Qnil;
    return false;
  }
  return true;
}

bool SafeRubyCall2(VALUE receiver, ID method, VALUE a0, VALUE a1, VALUE& out) {
  struct Ctx {
    VALUE recv;
    ID mid;
    VALUE arg0;
    VALUE arg1;
  } ctx{receiver, method, a0, a1};
  int state = 0;
  out = rb_protect(
      [](VALUE arg) -> VALUE {
        auto* c = reinterpret_cast<Ctx*>(arg);
        return rb_funcall(c->recv, c->mid, 2, c->arg0, c->arg1);
      },
      reinterpret_cast<VALUE>(&ctx), &state);
  if (state) {
    rb_set_errinfo(Qnil);
    out = Qnil;
    return false;
  }
  return true;
}

std::string SafeValueToString(VALUE value) {
  if (NIL_P(value))
    return {};
  VALUE str = Qnil;
  if (!SafeRubyCall0(value, rb_intern("to_s"), str) ||
      !RB_TYPE_P(str, T_STRING))
    return {};
  return std::string(RSTRING_PTR(str), static_cast<size_t>(RSTRING_LEN(str)));
}

std::string SafeValueInspect(VALUE value) {
  VALUE str = Qnil;
  if (!SafeRubyCall0(value, rb_intern("inspect"), str) ||
      !RB_TYPE_P(str, T_STRING))
    return SafeValueToString(value);
  return std::string(RSTRING_PTR(str), static_cast<size_t>(RSTRING_LEN(str)));
}

void RefreshToolboxSnapshot(const std::string& status_override = {}) {
  auto& bridge = urge::ToolboxBridge::Get();
  urge::ToolboxSnapshot prev = bridge.Snapshot();
  urge::ToolboxSnapshot snap;
  snap.ready = true;
  snap.last_status = status_override.empty() ? prev.last_status : status_override;
  snap.eval_output = prev.eval_output;

  int32_t sw_base = 1;
  int32_t var_base = 1;
  bridge.GetRanges(sw_base, var_base);
  snap.switch_base_id = sw_base;
  snap.variable_base_id = var_base;

  // Scene name (RGSS1/2 $scene, RGSS3 SceneManager.scene).
  VALUE scene = rb_gv_get("$scene");
  if (NIL_P(scene) && rb_const_defined(rb_cObject, rb_intern("SceneManager"))) {
    VALUE sm = rb_const_get(rb_cObject, rb_intern("SceneManager"));
    SafeRubyCall0(sm, rb_intern("scene"), scene);
  }
  if (!NIL_P(scene)) {
    const char* cname = rb_obj_classname(scene);
    snap.scene_name = cname ? cname : "Object";
  }

  VALUE game_map = rb_gv_get("$game_map");
  VALUE game_player = rb_gv_get("$game_player");
  if (!NIL_P(game_map)) {
    VALUE v = Qnil;
    if (SafeRubyCall0(game_map, rb_intern("map_id"), v) && FIXNUM_P(v)) {
      snap.has_map = true;
      snap.map_id = static_cast<int32_t>(FIX2LONG(v));
    }
  }
  if (!NIL_P(game_player)) {
    VALUE v = Qnil;
    if (SafeRubyCall0(game_player, rb_intern("x"), v) && FIXNUM_P(v))
      snap.player_x = static_cast<int32_t>(FIX2LONG(v));
    if (SafeRubyCall0(game_player, rb_intern("y"), v) && FIXNUM_P(v))
      snap.player_y = static_cast<int32_t>(FIX2LONG(v));
    if (SafeRubyCall0(game_player, rb_intern("through"), v))
      snap.player_through = RTEST(v);
  }

  VALUE game_party = rb_gv_get("$game_party");
  if (!NIL_P(game_party)) {
    VALUE v = Qnil;
    if (SafeRubyCall0(game_party, rb_intern("gold"), v) && RB_INTEGER_TYPE_P(v)) {
      snap.has_party = true;
      snap.gold = NUM2LL(v);
    }
  }

  VALUE data_system = rb_gv_get("$data_system");
  VALUE switch_names = Qnil;
  VALUE var_names = Qnil;
  if (!NIL_P(data_system)) {
    SafeRubyCall0(data_system, rb_intern("switches"), switch_names);
    SafeRubyCall0(data_system, rb_intern("variables"), var_names);
  }

  VALUE game_switches = rb_gv_get("$game_switches");
  if (!NIL_P(game_switches)) {
    snap.switches.reserve(20);
    for (int32_t i = 0; i < 20; ++i) {
      const int32_t id = sw_base + i;
      urge::ToolboxSwitchItem item;
      item.id = id;
      if (RB_TYPE_P(switch_names, T_ARRAY) &&
          id < RARRAY_LEN(switch_names)) {
        item.name = SafeValueToString(rb_ary_entry(switch_names, id));
      }
      VALUE val = Qnil;
      if (SafeRubyCall1(game_switches, rb_intern("[]"), INT2NUM(id), val))
        item.value = RTEST(val);
      snap.switches.push_back(std::move(item));
    }
  }

  VALUE game_variables = rb_gv_get("$game_variables");
  if (!NIL_P(game_variables)) {
    snap.variables.reserve(20);
    for (int32_t i = 0; i < 20; ++i) {
      const int32_t id = var_base + i;
      urge::ToolboxVariableItem item;
      item.id = id;
      if (RB_TYPE_P(var_names, T_ARRAY) && id < RARRAY_LEN(var_names))
        item.name = SafeValueToString(rb_ary_entry(var_names, id));
      VALUE val = Qnil;
      if (SafeRubyCall1(game_variables, rb_intern("[]"), INT2NUM(id), val)) {
        if (RB_INTEGER_TYPE_P(val)) {
          item.is_integer = true;
          item.int_value = NUM2LL(val);
          item.value = std::to_string(item.int_value);
        } else {
          item.value = SafeValueInspect(val);
        }
      }
      snap.variables.push_back(std::move(item));
    }
  }

  bridge.UpdateSnapshot(std::move(snap));
}

void ProcessToolboxCommands() {
  auto& bridge = urge::ToolboxBridge::Get();
  std::deque<urge::ToolboxCommand> cmds;
  bridge.DrainCommands(cmds);
  if (cmds.empty())
    return;

  std::string status;
  bool need_refresh = false;

  for (const auto& cmd : cmds) {
    switch (cmd.type) {
      case urge::ToolboxCommand::Type::kRefresh:
        need_refresh = true;
        break;

      case urge::ToolboxCommand::Type::kSetSwitch: {
        VALUE sw = rb_gv_get("$game_switches");
        VALUE ignored = Qnil;
        if (!NIL_P(sw) &&
            SafeRubyCall2(sw, rb_intern("[]="), INT2NUM(cmd.id),
                          cmd.bool_value ? Qtrue : Qfalse, ignored)) {
          VALUE gm = rb_gv_get("$game_map");
          if (!NIL_P(gm))
            SafeRubyCall1(gm, rb_intern("need_refresh="), Qtrue, ignored);
          status = "Switch[" + std::to_string(cmd.id) + "] = " +
                   (cmd.bool_value ? "ON" : "OFF");
        }
        need_refresh = true;
        break;
      }

      case urge::ToolboxCommand::Type::kSetVariable: {
        VALUE vars = rb_gv_get("$game_variables");
        VALUE ignored = Qnil;
        if (!NIL_P(vars) &&
            SafeRubyCall2(vars, rb_intern("[]="), INT2NUM(cmd.id),
                          LL2NUM(cmd.int_value), ignored)) {
          VALUE gm = rb_gv_get("$game_map");
          if (!NIL_P(gm))
            SafeRubyCall1(gm, rb_intern("need_refresh="), Qtrue, ignored);
          status = "Variable[" + std::to_string(cmd.id) + "] = " +
                   std::to_string(cmd.int_value);
        }
        need_refresh = true;
        break;
      }

      case urge::ToolboxCommand::Type::kSetGold:
      case urge::ToolboxCommand::Type::kAddGold: {
        VALUE party = rb_gv_get("$game_party");
        VALUE cur = Qnil;
        if (!NIL_P(party) && SafeRubyCall0(party, rb_intern("gold"), cur) &&
            RB_INTEGER_TYPE_P(cur)) {
          const int64_t current_gold = NUM2LL(cur);
          const int64_t delta = cmd.type == urge::ToolboxCommand::Type::kSetGold
                                    ? (cmd.int_value - current_gold)
                                    : cmd.int_value;
          VALUE ignored = Qnil;
          if (SafeRubyCall1(party, rb_intern("gain_gold"), LL2NUM(delta),
                            ignored))
            status = "Gold updated";
        }
        need_refresh = true;
        break;
      }

      case urge::ToolboxCommand::Type::kSetNoClip: {
        VALUE player = rb_gv_get("$game_player");
        VALUE ignored = Qnil;
        if (!NIL_P(player) &&
            SafeRubyCall1(player, rb_intern("through="),
                          cmd.bool_value ? Qtrue : Qfalse, ignored)) {
          status = std::string("No-Clip: ") + (cmd.bool_value ? "ON" : "OFF");
        }
        need_refresh = true;
        break;
      }

      case urge::ToolboxCommand::Type::kOpenSaveMenu: {
        int state = 0;
        const char* code =
            "if defined?(SceneManager) && defined?(Scene_Save)\n"
            "  SceneManager.call(Scene_Save)\n"
            "elsif defined?(Scene_Save)\n"
            "  $scene = Scene_Save.new\n"
            "end";
        rb_eval_string_protect(code, &state);
        if (state) {
          status = "Save failed: " + RubyExceptionMessage(rb_errinfo());
          rb_set_errinfo(Qnil);
        } else {
          status = "Opened Scene_Save";
          bridge.RequestCloseOverlay();
        }
        need_refresh = true;
        break;
      }

      case urge::ToolboxCommand::Type::kHealParty: {
        int state = 0;
        const char* code =
            "if $game_party\n"
            "  list = $game_party.respond_to?(:members) ? $game_party.members : "
            "($game_party.respond_to?(:actors) ? $game_party.actors : [])\n"
            "  list.each { |a| a.recover_all if a && a.respond_to?(:recover_all) }\n"
            "end";
        rb_eval_string_protect(code, &state);
        if (state) {
          status = "Heal failed: " + RubyExceptionMessage(rb_errinfo());
          rb_set_errinfo(Qnil);
        } else {
          status = "Party fully healed";
        }
        need_refresh = true;
        break;
      }

      case urge::ToolboxCommand::Type::kEvalRuby: {
        if (!cmd.text.empty()) {
          int state = 0;
          VALUE res = rb_eval_string_protect(cmd.text.c_str(), &state);
          if (state) {
            bridge.SetEvalOutput("Error: " + RubyExceptionMessage(rb_errinfo()));
            rb_set_errinfo(Qnil);
          } else {
            bridge.SetEvalOutput("=> " + SafeValueInspect(res));
          }
          need_refresh = true;
        }
        break;
      }
    }
  }

  if (need_refresh)
    RefreshToolboxSnapshot(status);
}

void OnEngineFrame() {
  SyncNativeMemoryUsage();
  ProcessToolboxCommands();
}

VALUE EvaluateScripts(VALUE scripts) {
  for (long i = 0; i < RARRAY_LEN(scripts); ++i) {
    VALUE script = rb_ary_entry(scripts, i);
    if (!RB_TYPE_P(script, T_ARRAY) || RARRAY_LEN(script) < 3)
      continue;

    int state = 0;
    EvalString(rb_ary_entry(script, 2), rb_ary_entry(script, 1), &state);
    if (state) {
      RecordFailure(rb_errinfo());
      break;
    }
  }

  return Qnil;
}

void RunScripts() {
  RunPreloadScriptIfConfigured();

  VALUE scripts = rb_gv_get("$RGSS_SCRIPTS");
  if (!RB_TYPE_P(scripts, T_ARRAY)) {
    g_loop.failed = true;
    g_loop.message = "invalid scripts file.";
    return;
  }

  int state = 0;
  rb_protect(EvaluateScripts, scripts, &state);
  if (state && !g_loop.failed)
    RecordFailure(rb_errinfo());
}

}

void BindingMain::InitializeInterpreter(urge::ExceptionState& exception_state) {
  auto& config = urge::Config::Get();

  int argc = 0;
  char** argv = 0;
  ruby_sysinit(&argc, &argv);

#if defined(OS_EMSCRIPTEN)
  setenv("RUBY_FIBER_MACHINE_STACK_SIZE", "4194304", 1);
#endif

  LOGGER_INFO("[Ruby] starting the interpreter");
  RUBY_INIT_STACK;
  ruby_init();
  Init_enc();
  Init_ext();
  rb_call_builtin_inits();
  Init_zlib();
  rb_provide("zlib.so");
  LOGGER_INFO("[Ruby] VM ready");

  SyncNativeMemoryUsage();
  urge::Graphics::Get().SetFrameCallback(&OnEngineFrame);

  rb_enc_set_default_internal(rb_enc_from_encoding(rb_utf8_encoding()));
  rb_enc_set_default_external(rb_enc_from_encoding(rb_utf8_encoding()));

  SetupRuntimeSwitches(config);

  RegisterRGSSExceptionRoots();
  g_reset_exception = rb_define_class("RGSSReset", rb_eStandardError);
  g_rgss_exception = rb_define_class("RGSSError", rb_eStandardError);

  VALUE marshal_klass = rb_const_get(rb_cObject, rb_intern("Marshal"));
  rb_define_alias(rb_singleton_class(marshal_klass), "_load_utf8_", "load");
  DefineModuleFunction(marshal_klass, "load", marshal_load_utf8);

  DefineModuleFunction(rb_mKernel, "rgss_main", rgss_main);
  DefineModuleFunction(rb_mKernel, "rgss_stop", rgss_stop);
  DefineModuleFunction(rb_mKernel, "load_data", load_data);
  DefineModuleFunction(rb_mKernel, "save_data", save_data);

  rb_protect(
      [](VALUE version) -> VALUE {
        InitLegacyRubyCompat(NUM2INT(version));
        return Qnil;
      },
      INT2NUM(config.game.rgss), &error_state_);
  if (error_state_) {
    exception_state.Throw(urge::ExceptionState::kRGSSError,
                          "failed to initialize Ruby compatibility.");
    return;
  }

  InitBindings();

  // RGSS1/2/3 manuals specify default Font sizes of 22/20/24 respectively.
  // Set this for each game session before scripts can construct any fonts;
  // subsequent Font.default_size assignments retain their normal behavior.
  urge::Font::Attr_DefaultSize(config.xp() ? 22 : config.vx() ? 20 : 24);
  // Outline is an RGSS3 default; only RGSS2 enables shadow by default.
  urge::Font::Attr_DefaultOutline(!config.xp() && !config.vx());
  urge::Font::Attr_DefaultShadow(config.vx());

  auto tilemap_klass = rb_const_get(
      rb_cObject, rb_intern(config.xp() ? "TilemapXP" : "TilemapVX"));
  auto window_klass = rb_const_get(
      rb_cObject, rb_intern(config.xp() ? "WindowXP" : "WindowVX"));

  rb_const_set(rb_cObject, rb_intern("Tilemap"), tilemap_klass);
  rb_const_set(rb_cObject, rb_intern("Window"), window_klass);

  rb_const_set(rb_cObject, rb_intern("RGSS_VERSION"),
               LONG2NUM(config.game.rgss));

  const char* rpg_source = config.xp()   ? rpg_rgss1
                           : config.vx() ? rpg_rgss2
                                         : rpg_rgss3;
  rb_eval_string_protect(rpg_source, &error_state_);
  if (error_state_) {
    exception_state.Throw(urge::ExceptionState::kRGSSError,
                          "failed to load RPG database.");
    return;
  }

  VALUE scripts = RGSSLoadData(exception_state, config.game.scripts.c_str());
  if (exception_state.HadException())
    return;
  if (!RB_TYPE_P(scripts, T_ARRAY)) {
    exception_state.Throw(urge::ExceptionState::kRGSSError,
                          "invalid scripts file.");
    return;
  }

  std::vector<uint8_t> buffer(1024);
  for (long i = 0; i < RARRAY_LEN(scripts); ++i) {
    VALUE script = rb_ary_entry(scripts, i);
    if (!RB_TYPE_P(script, T_ARRAY) || RARRAY_LEN(script) < 3)
      continue;

    VALUE compressed = rb_ary_entry(script, 2);
    if (!RB_TYPE_P(compressed, T_STRING))
      continue;

    int result = 0;
    uLongf input_size = RSTRING_LEN(compressed);
    uLongf output_size;
    do {
      output_size = static_cast<uLongf>(buffer.size());
      result = ::uncompress(
          buffer.data(), &output_size,
          reinterpret_cast<const Bytef*>(RSTRING_PTR(compressed)), input_size);
      if (result == Z_BUF_ERROR)
        buffer.resize(buffer.size() + 1024);
    } while (result == Z_BUF_ERROR);
    if (result != Z_OK) {
      exception_state.Throw(urge::ExceptionState::kRGSSError,
                            "failed to decompress script");
      return;
    }

    std::string source(reinterpret_cast<const char*>(buffer.data()),
                       output_size);
    if (config.compat.legacy_mode) {
      VALUE name_val = rb_ary_entry(script, 1);
      std::string_view name_view =
          RB_TYPE_P(name_val, T_STRING)
              ? std::string_view(RSTRING_PTR(name_val),
                                 static_cast<size_t>(RSTRING_LEN(name_val)))
              : std::string_view("script");
      TranscodeLegacyScriptIfNeeded(source, name_view);
      MigrateRuby18WhenColon(source, name_view);
    }

    VALUE script_str =
        rb_str_new(source.data(), static_cast<long>(source.size()));
    script_str = TagUTF8IfValid(script_str);
    rb_ary_store(script, 2, script_str);
  }

  rb_gv_set("$RGSS_SCRIPTS", scripts);
}

#if !defined(URGE_RUNNER_POLL)

void BindingMain::RunOnLoopStack() {
  InitializeInterpreter(*g_init_exception);
  g_init_exception = nullptr;
  g_loop.initialized = true;
  script_loop::YieldToHost();

  if (g_loop.command == LoopState::Command::kRun) {
    g_loop.command = LoopState::Command::kNone;
    RunScripts();
    g_loop.finished = true;
    script_loop::YieldToHost();
  }

  if (g_loop.command == LoopState::Command::kCleanup) {
    g_loop.command = LoopState::Command::kNone;
    ruby_cleanup(error_state_);
    g_loop.cleaned_up = true;
    script_loop::YieldToHost();
  }
}

void BindingMain::LoopEntry(void* arg) {
  static_cast<BindingMain*>(arg)->RunOnLoopStack();
}

#endif

#if defined(URGE_RUNNER_POLL)

BindingMain::BindingMain(urge::ExceptionState& exception_state) {
  InitializeInterpreter(exception_state);
  if (!exception_state.HadException())
    g_loop.initialized = true;
}

BindingMain::Tick BindingMain::Run() {
  if (!g_loop.initialized)
    return Tick::kFailed;

  RunScripts();
  g_loop.finished = true;

  if (g_loop.failed && !g_loop.exited)
    return Tick::kFailed;
  return Tick::kFinished;
}

BindingMain::~BindingMain() {
  if (auto* graphics = urge::Graphics::TryGet()) {
    graphics->SetFrameCallback(nullptr);
    graphics->SetPresentCallback(nullptr);
  }

  if (g_loop.cleaned_up)
    return;

  g_loop.cleaned_up = true;
  ruby_cleanup(error_state_);
}

#else

BindingMain::BindingMain(urge::ExceptionState& exception_state) {
  if (!script_loop::Start(&BindingMain::LoopEntry, this)) {
    exception_state.Throw(urge::ExceptionState::kRGSSError,
                          "failed to allocate the script stack.");
    return;
  }

  g_init_exception = &exception_state;
  script_loop::Resume();
  g_init_exception = nullptr;

  if (!exception_state.HadException()) {
    g_loop.command = LoopState::Command::kRun;
    g_loop.last_tick = SDL_GetPerformanceCounter();
    urge::Graphics::Get().SetPresentCallback(&PresentPacer);
  }
}

BindingMain::~BindingMain() {
  if (auto* graphics = urge::Graphics::TryGet()) {
    graphics->SetFrameCallback(nullptr);
    graphics->SetPresentCallback(nullptr);
  }

  if (!script_loop::Started())
    return;

  if (!g_loop.initialized || g_loop.finished) {
    g_loop.command = LoopState::Command::kCleanup;
    while (!g_loop.cleaned_up)
      script_loop::Resume();
  }

  script_loop::Finish();
}

#endif

#if !defined(URGE_RUNNER_POLL)

namespace {

BindingMain::Tick OutcomeOfFinishedLoop() {
  if (g_loop.failed && !g_loop.exited)
    return BindingMain::Tick::kFailed;
  return BindingMain::Tick::kFinished;
}

}

BindingMain::Tick BindingMain::IterateMainLoop() {
  if (g_loop.finished)
    return OutcomeOfFinishedLoop();

  // An unfocused window with background running off leaves the script
  // suspended: the last presented frame stays on screen and the audio device
  // is paused, while SDL keeps delivering the events that bring the focus
  // back. Drain the host's queue while the script is paused and let a quit
  // resume the script so its ensure blocks can run.
  auto& graphics = urge::Graphics::Get();
  if (graphics.UpdateBackgroundState()) {
    if (!graphics.ProcessBackgroundEvents())
      return Tick::kContinue;
    script_loop::Resume();
    return g_loop.finished ? OutcomeOfFinishedLoop() : Tick::kContinue;
  }

  const uint64_t now = SDL_GetPerformanceCounter();
  const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
  const double delta = static_cast<double>(now - g_loop.last_tick) / freq;
  g_loop.last_tick = now;

  const int32_t rate = std::max(urge::Graphics::Get().frame_rate(), 1);
  const double period = 1.0 / static_cast<double>(rate);

  if (urge::Graphics::Get().ConsumeFrameReset() || delta > period * 2) {
    g_loop.smooth = 1.0;
    g_loop.elapsed = 0.0;
  }

  int32_t repeat = FramesDue(delta / period);

  if (!urge::Graphics::Get().frame_skip() && repeat > 1)
    repeat = 1;

  for (int32_t i = 0; i < repeat && !g_loop.finished; ++i)
    script_loop::Resume();

  if (g_loop.finished)
    return OutcomeOfFinishedLoop();

  return Tick::kContinue;
}

#endif

const std::string& BindingMain::ErrorMessage() const {
  return g_loop.message;
}

}
