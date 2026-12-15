// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "network.hpp"
#include "image_loader.hpp"
#include "archives.hpp"
#include "packages.hpp"
#include "pkg_proxy.hpp"
#include "removals.hpp"
#include "browser_capture.hpp"
#include "lan.hpp"
#include "app_config.hpp"
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

extern "C" {
#include "er_runtime.h"
#include "er_scene.h"
#include "native_renderer.h"
#include "software_backend.h"
void er_register_assets(void);
extern const char ps4_react_bundle[];
extern const unsigned long ps4_react_bundle_length;
}
#include "baked_sounds.h"
#include "damage_tracker.hpp"
#include "frame_stats.hpp"
#include "host_api.hpp"
#include "host_platform.hpp"
#include "actions.hpp"
#include "control.hpp"
#include "input_script.hpp"
#include "js_heap.hpp"
#include "js_profiler.hpp"
#include "render_workers.hpp"
#include "screenshot.hpp"
#include "text_shaper.hpp"
#include "video_api.hpp"
#include "storage_stats.hpp"
#include "directory_records.hpp"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include <sys/stat.h>

namespace {
constexpr int width = PS5_REACT_WIDTH, height = PS5_REACT_HEIGHT;

std::int64_t now_us() {
  static const Uint64 frequency = SDL_GetPerformanceFrequency();
  const Uint64 ticks = SDL_GetPerformanceCounter();
  return static_cast<std::int64_t>(ticks / frequency * 1000000 + ticks % frequency * 1000000 / frequency);
}

std::uint32_t perf_clock() { return static_cast<std::uint32_t>(now_us()); }

constexpr std::pair<SDL_GameControllerButton, HostAction> kButtonActions[] = {
  {SDL_CONTROLLER_BUTTON_DPAD_UP, HostAction::up}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, HostAction::down},
  {SDL_CONTROLLER_BUTTON_DPAD_LEFT, HostAction::left}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, HostAction::right},
  {SDL_CONTROLLER_BUTTON_A, HostAction::confirm}, {SDL_CONTROLLER_BUTTON_B, HostAction::back},
  {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, HostAction::l1}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, HostAction::r1},
  {SDL_CONTROLLER_BUTTON_Y, HostAction::triangle}, {SDL_CONTROLLER_BUTTON_X, HostAction::square},
  {SDL_CONTROLLER_BUTTON_START, HostAction::options},
};

float stick(SDL_GameController* controller, SDL_GameControllerAxis axis) {
  constexpr float deadzone = 0.16f;
  const float value = std::clamp(SDL_GameControllerGetAxis(controller, axis) / 32767.0f, -1.0f, 1.0f);
  if (std::abs(value) < deadzone) return 0;
  return std::copysign((std::abs(value) - deadzone) / (1 - deadzone), value);
}

// Triggers are analog: an action on crossing half travel, re-armed below a quarter.
bool crossed(bool& down, float travel) {
  if (!down && travel > 0.5f) return down = true;
  if (down && travel < 0.25f) down = false;
  return false;
}

GamepadState read_gamepad(SDL_GameController* controller) {
#if !SDL_VERSION_ATLEAST(2, 0, 14)
#define SDL_CONTROLLER_BUTTON_TOUCHPAD -1
#endif
  GamepadState state;
  constexpr int buttons[] = {
    SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT,
    SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_Y,
    SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, -1, -1,
    SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK, SDL_CONTROLLER_BUTTON_START,
    SDL_CONTROLLER_BUTTON_TOUCHPAD,
  };
  if (controller && SDL_GameControllerGetAttached(controller)) {
    state.connected = true;
    state.left_x = stick(controller, SDL_CONTROLLER_AXIS_LEFTX);
    state.left_y = stick(controller, SDL_CONTROLLER_AXIS_LEFTY);
    state.right_x = stick(controller, SDL_CONTROLLER_AXIS_RIGHTX);
    state.right_y = stick(controller, SDL_CONTROLLER_AXIS_RIGHTY);
    state.l2 = std::max(0.0f, SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT) / 32767.0f);
    state.r2 = std::max(0.0f, SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) / 32767.0f);
    for (std::uint32_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); ++i)
      if (buttons[i] >= 0 && SDL_GameControllerGetButton(controller, static_cast<SDL_GameControllerButton>(buttons[i])))
        state.buttons |= 1u << i;
    if (state.l2 > 0.5f) state.buttons |= 1u << 10;
    if (state.r2 > 0.5f) state.buttons |= 1u << 11;
  }
  return state;
}

struct Host {
  SDL_Window* window = nullptr;
  SDL_GameController* controller = nullptr;
  FrameStats stats;
  bool log_frames = true, running = true, runtime_started = false, backend_started = false;
  bool exposed = false;
  int render_worker_count = 1;
  Uint32 previous_tick = 0, next_repeat = 0, next_image_stats = 0;
  std::int64_t previous_step_us = 0;
  std::int64_t display_frame_us = 16667;
  std::string image_stats;
  const char* held_action = nullptr;
  InputScript script;
  Control control;
  bool controlled = false;
  struct Wait { int client; Uint32 until; };
  std::vector<Wait> waits;
  Uint32 slow_frame_us = 33000;
  SDL_GameControllerButton held_button = SDL_CONTROLLER_BUTTON_INVALID;
  GcScheduler gc_scheduler{now_us};
  JsProfiler profiler{now_us};
  bool l2_down = false, r2_down = false;
  VirtualPad virtual_pad;

  ~Host() {
    ps5_react_stop_images();
    archives::stop();
    browser_capture::stop();
    lan::stop();
    packages::stop();
    pkg_proxy::stop();
    removals::stop();
    network::stop();
    video_layers::stop();
    if (runtime_started) er_runtime_shutdown();
    text_shaper::shutdown();
    ps5_react_stop_sound();
    render_workers::stop();
    if (backend_started) er_software_backend_destroy();
    desktop_set_controller(nullptr);
    if (controller) SDL_GameControllerClose(controller);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
  }

  bool start() {
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) return false;
    window = SDL_CreateWindow(PS5_REACT_NAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              width, height, SDL_WINDOW_FULLSCREEN | SDL_WINDOW_SHOWN);
    if (!window) return false;
    if (SDL_DisplayMode mode; SDL_GetWindowDisplayMode(window, &mode) == 0 && mode.refresh_rate > 0)
      display_frame_us = 1000000 / mode.refresh_rate;
    for (int i = 0; i < SDL_NumJoysticks(); ++i)
      if (SDL_IsGameController(i) && (controller = SDL_GameControllerOpen(i))) break;
    std::printf("Physical controller: %s\n", controller ? SDL_GameControllerName(controller) : "not connected");
    desktop_set_controller(controller);
    previous_tick = SDL_GetTicks();
    previous_step_us = now_us();
    er_perf_set_clock(perf_clock);
    return true;
  }

  bool boot() {
    backend_started = er_software_backend_init(width, height);
    if (!backend_started || !damage_tracker_install(width, height)) return false;
    const char* layers = std::getenv("PS5_REACT_LAYERS");
    er_set_layers_enabled(!layers || std::atoi(layers) != 0);
    const char* workers = std::getenv("PS5_REACT_RENDER_WORKERS");
    render_worker_count = render_workers::start(workers && std::atoi(workers) > 0 ? std::atoi(workers)
                                                                                 : render_workers::available_cpus());
    std::printf("[PS5-REACT] render workers=%d of %d, cpus=%d\n", render_worker_count, render_workers::max_workers(),
                render_workers::available_cpus());
    if (network::start()) ps5_react_start_images();
    ps5_react_start_sound();
    ErRuntimeConfig cfg = {};
    cfg.screen_width = width; cfg.screen_height = height; cfg.screen_scale = 2;
    cfg.memory_limit = kJsMemoryLimit;
    cfg.malloc_functions = js_heap_functions();
    cfg.max_stack_size = 4 * 1024 * 1024;
    cfg.install_host_globals = ps5_react_install_host_api;
    runtime_started = er_runtime_init(&cfg);
    if (!runtime_started) return false;
    if (std::getenv("PS5_REACT_PROFILE")) profiler.start(JS_GetRuntime(er_runtime_context()), 1000);
    er_register_assets();
    text_shaper::install(PS5_REACT_FONT_DIR, [](const char* line) { std::printf("[PS5-REACT] %s\n", line); });
    return er_runtime_load_source(ps4_react_bundle, ps4_react_bundle_length, "app.jsx.bundle");
  }

  const char* hold(const char* action, SDL_GameControllerButton button = SDL_CONTROLLER_BUTTON_INVALID) {
    held_action = action; held_button = button;
    next_repeat = SDL_GetTicks() + 350;
    return action;
  }

  bool call_input(const char* name, int argc, JSValue* argv) {
    gc_scheduler.input(now_us());
    er_perf_phase_begin(ER_PERF_PHASE_JS);
    JSContext* ctx = er_runtime_context();
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue fn = JS_GetPropertyStr(ctx, global, name);
    JSValue result = JS_Call(ctx, fn, global, argc, argv);
    const bool ok = !JS_IsException(result);
    if (!ok) {
      JSValue error = JS_GetException(ctx);
      const char* message = JS_ToCString(ctx, error);
      std::fprintf(stderr, "Input failed: %s\n", message ? message : "JS exception");
      if (message) JS_FreeCString(ctx, message);
      JS_FreeValue(ctx, error);
    }
    JS_FreeValue(ctx, result);
    for (int i = 0; i < argc; ++i) JS_FreeValue(ctx, argv[i]);
    JS_FreeValue(ctx, fn); JS_FreeValue(ctx, global);
    er_perf_phase_end(ER_PERF_PHASE_JS);
    return ok;
  }

  bool dispatch(const char* action) {
    JSValue arg = JS_NewString(er_runtime_context(), action);
    return call_input("__ps5ReactDispatch", 1, &arg);
  }

  bool serve_control() {
    const Uint32 ticks = SDL_GetTicks();
    std::erase_if(waits, [&](const Wait& wait) {
      if (!SDL_TICKS_PASSED(ticks, wait.until)) return false;
      Control::reply(wait.client, "ok");
      return true;
    });
    for (int served = 0; served < 4; ++served) {
      int client = -1;
      const std::string line = control.next(client);
      if (client < 0) return true;
      const std::size_t space = line.find(' ');
      const std::string verb = line.substr(0, space), arg = space == std::string::npos ? "" : line.substr(space + 1);
      if (verb == "press") {
        const bool known = std::any_of(std::begin(kActionNames), std::end(kActionNames),
                                       [&](const char* name) { return arg == name; });
        if (known && !dispatch(arg.c_str())) return false;
        Control::reply(client, known ? "ok" : "unknown action: " + arg);
      } else if (verb == "hold" || verb == "release" || verb == "trigger") {
        std::string step = line;
        std::replace(step.begin(), step.end(), ' ', ':');
        char error[160];
        Control::reply(client, virtual_pad.apply(step, SDL_GetTicks(), error, sizeof error) ? "ok" : std::string(error));
      } else if (verb == "shot") {
        const bool full = arg.size() > 5 && arg.ends_with(" full");
        const std::string path = full ? arg.substr(0, arg.size() - 5) : arg;
        Control::reply(client, save_screenshot(path.c_str(), full ? 1 : 2) ? path : std::string("error: ") + std::strerror(errno));
      } else if (verb == "wait") {
        waits.push_back({client, ticks + static_cast<Uint32>(std::max(0, std::atoi(arg.c_str())))});
      } else if (verb == "quit") {
        running = false;
        Control::reply(client, "ok");
      } else {
        Control::reply(client, "unknown command: " + verb);
      }
    }
    return true;
  }

  bool play_script() {
    const char* action = script.next(SDL_GetTicks());
    if (!action) return true;
    if (log_frames) std::printf("[PS5-REACT] script: %s\n", action);
    if (!std::strcmp(action, "quit")) running = false;
    else if (VirtualPad::is_step(action)) {
      char error[160];
      if (!virtual_pad.apply(action, SDL_GetTicks(), error, sizeof error)) std::fprintf(stderr, "script: %s\n", error);
    } else if (!std::strncmp(action, "shot:", 5)) {
      char path[PATH_MAX];
      const std::string name = std::string("/temp0/") + (action + 5) + ".bmp";
      const bool saved = host::resolve_path(name.c_str(), path, sizeof path) && save_screenshot(path);
      std::printf("[PS5-REACT] shot %s: %s\n", path, saved ? "saved" : std::strerror(errno));
    } else if (!std::strncmp(action, "touch:", 6)) {
      float x = 0, y = 0;
      return touch(std::sscanf(action + 6, "%f,%f", &x, &y) == 2, x, y);
    } else return dispatch(action);
    return true;
  }

  bool touch(bool down, float x, float y) {
    JSContext* ctx = er_runtime_context();
    JSValue args[2] = {down ? JS_NewFloat64(ctx, x) : JS_NULL, down ? JS_NewFloat64(ctx, y) : JS_NULL};
    return call_input("__ps5ReactTouch", 2, args);
  }

  bool present() {
    SDL_Surface* screen = SDL_GetWindowSurface(window);
    if (!screen || !er_software_framebuffer()) return false;
    SDL_Surface* frame = SDL_CreateRGBSurfaceWithFormatFrom(er_software_framebuffer(), width, height, 32,
                                                            width * 4, SDL_PIXELFORMAT_ABGR8888);
    if (!frame) return false;
    const std::int64_t begin = now_us();
    const bool ok = SDL_BlitSurface(frame, nullptr, screen, nullptr) == 0 && SDL_UpdateWindowSurface(window) == 0;
    SDL_FreeSurface(frame);
    if (!ok) return false;
    stats.note_present(static_cast<std::int64_t>(now_us() - begin), 0,
                       static_cast<std::uint64_t>(width) * height * 4);
    return true;
  }

  bool frame(bool swap = true) {
    if (const char* line = stats.start_frame(now_us()); line && log_frames) {
      std::printf("[PS5-REACT] %s\n", line);
      std::fflush(stdout);
    }
    er_set_raster_deferred(true);
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      const char* action = nullptr;
      if (event.type == SDL_QUIT) running = false;
      if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_EXPOSED) exposed = true;
      if (event.type == SDL_CONTROLLERBUTTONDOWN) {
        const auto button = static_cast<SDL_GameControllerButton>(event.cbutton.button);
        for (const auto& [code, mapped] : kButtonActions) {
          if (code == button)
            action = repeats(mapped) ? hold(action_name(mapped), button) : action_name(mapped);
        }
#if SDL_VERSION_ATLEAST(2, 0, 14)
      } else if ((event.type == SDL_CONTROLLERTOUCHPADDOWN || event.type == SDL_CONTROLLERTOUCHPADMOTION ||
                  event.type == SDL_CONTROLLERTOUCHPADUP) && event.ctouchpad.touchpad == 0 && event.ctouchpad.finger == 0) {
        if (!touch(event.type != SDL_CONTROLLERTOUCHPADUP, event.ctouchpad.x, event.ctouchpad.y)) return false;
#endif
      } else if (event.type == SDL_CONTROLLERAXISMOTION) {
        const auto trigger = [&](bool& down, const char* name) {
          if (crossed(down, event.caxis.value / 32767.0f)) action = name;
        };
        if (event.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) trigger(l2_down, action_name(HostAction::l2));
        else if (event.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) trigger(r2_down, action_name(HostAction::r2));
      }
      if (action && !dispatch(action)) return false;
    }
    if (!play_script()) return false;
    if (controlled && !serve_control()) return false;
    if (held_action) {
      const bool down = controller && SDL_GameControllerGetButton(controller, held_button);
      const Uint32 ticks = SDL_GetTicks();
      if (!down) held_action = nullptr;
      else if (SDL_TICKS_PASSED(ticks, next_repeat)) {
        next_repeat = ticks + 110;
        if (!dispatch(held_action)) return false;
      }
    }
    if (!running) return true;
    GamepadState state = read_gamepad(controller);
    for (std::uint32_t pressed = virtual_pad.merge(state, SDL_GetTicks()), i = 0; pressed; pressed >>= 1, ++i) {
      const char* held = pressed & 1 ? VirtualPad::action(i) : nullptr;
      if (held && !dispatch(held)) return false;
    }
    ps5_react_set_gamepad(state);
    stats.lap(FrameStats::input, now_us());
    er_perf_phase_begin(ER_PERF_PHASE_JS);
    er_runtime_pump();
    const std::int64_t step_us = now_us();
    const bool stepped = ps5_react_frame(er_runtime_context(), std::min(50.0, (step_us - previous_step_us) / 1000.0));
    previous_step_us = step_us;
    er_perf_phase_end(ER_PERF_PHASE_JS);
    if (!stepped) {
      std::fprintf(stderr, "Frame callback failed\n");
      return false;
    }
    er_set_raster_deferred(false);
    er_commit();
    stats.lap(FrameStats::update, now_us());
    if (ps5_react_exit_requested()) {
      running = false;
      return true;
    }
    const std::size_t repainted = damage_tracker_area();
    if (!swap || exposed || repainted > 0) {
      er_perf_phase_begin(ER_PERF_PHASE_PRESENT);
      video_layers::update(now_us(), display_frame_us);
      if (!present()) return false;
      er_perf_phase_end(ER_PERF_PHASE_PRESENT);
    }
    exposed = false;
    damage_tracker_clear();
    stats.lap(FrameStats::present, now_us());
    if (swap) {
      SDL_DisplayMode mode{};
      SDL_Delay(1000 / (SDL_GetWindowDisplayMode(window, &mode) == 0 && mode.refresh_rate > 0 ? mode.refresh_rate : 60));
    }
    stats.lap(FrameStats::swap, now_us());
    if (const char* line = gc_scheduler.frame(JS_GetRuntime(er_runtime_context()), now_us(), repainted,
                                              static_cast<std::size_t>(width) * height);
        line && log_frames)
      std::printf("[PS5-REACT] %s\n", line);
    const Uint32 now = SDL_GetTicks();
    embedded_renderer_tick(std::min<Uint32>(now - previous_tick, 50));
    previous_tick = now;
    if (const char* line = stats.end_frame(slow_frame_us); line && log_frames) {
      std::printf("[PS5-REACT] %s\n", line);
      std::fflush(stdout);
    }
    if (const int hz = ps5_react_take_refresh_request()) {
      ps5_react_set_refresh_rate(hz);
      std::printf("[PS5-REACT] refresh switch to %d Hz\n", hz);
      std::fflush(stdout);
    }
    if (SDL_TICKS_PASSED(now, next_image_stats)) {
      next_image_stats = now + 2000;
      if (std::string line = images::stats(); line != image_stats) {
        std::printf("[PS5-REACT] images: %s\n", line.c_str());
        image_stats = std::move(line);
      }
    }
    return !*er_runtime_last_error();
  }
};
} // namespace

int main(int argc, char** argv) {
  (void)argc; (void)argv;
  Host host;
  bool ok = host.start();
  if (ok) {
    if (const char* path = std::getenv("PS5_REACT_CONTROL")) {
      host.controlled = host.control.start(path);
      if (!host.controlled) std::fprintf(stderr, "PS5_REACT_CONTROL: cannot listen on %s: %s\n", path, std::strerror(errno));
      else std::printf("[PS5-REACT] control: %s\n", path);
    }
  }
  if (ok) ok = host.boot();
  if (ok) {
    if (const char* ms = std::getenv("PS5_REACT_SLOW_FRAME_MS")) {
      char* rest = nullptr;
      const long value = std::strtol(ms, &rest, 10);
      if (*ms && !*rest && value > 0 && value <= 60000) host.slow_frame_us = static_cast<Uint32>(value) * 1000;
      else std::fprintf(stderr, "PS5_REACT_SLOW_FRAME_MS: expected milliseconds (1-60000), got '%s'\n", ms);
    }
    if (const char* text = std::getenv("PS5_REACT_INPUT_SCRIPT")) {
      char error[160];
      ok = host.script.parse(text, error, sizeof error);
      if (!ok) std::fprintf(stderr, "PS5_REACT_INPUT_SCRIPT: %s\n", error);
    }
    while (ok && host.running) ok = host.frame();
    if (host.profiler.running()) {
      host.profiler.stop();
      const char* path = std::getenv("PS5_REACT_PROFILE");
      std::printf("profile: %llu samples, %s %s\n", static_cast<unsigned long long>(host.profiler.samples()),
                  host.profiler.write(path) ? "saved to" : "could not write", path);
    }
  }
  if (!ok) std::fprintf(stderr, "Host failed: %s / %s\n", SDL_GetError(), er_runtime_last_error());
  return ok ? 0 : 1;
}

void archives::trace(const char*, const char*) {}
std::size_t archives::pipeline_bytes(std::uint64_t, bool) { return 32 * 1024 * 1024; }
bool archives::hold_memory(bool hold, std::uint64_t, bool) { images::hold_memory(hold); return true; }
bool archives::downloading() { return network::downloading(); }
bool archives::list_directory(const char* path, void (*visit)(const char*, void*), void* user) { return host::read_dir(path, visit, user); }
