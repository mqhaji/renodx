// SPDX-License-Identifier: MIT
// Copyright and license notices: indirect/README.md#credits-and-license.

#ifndef RENODX_GAMES_MGSV_LIGHTING_LOGGING_HPP_
#define RENODX_GAMES_MGSV_LIGHTING_LOGGING_HPP_

#include <atomic>
#include <sstream>
#include <utility>

#include <include/reshade.hpp>

// The lighting features' log lines.
namespace mgsv::lighting {

template <typename... Args>
inline void LogLight(reshade::log::level level, Args&&... args) {
  std::ostringstream text;
  text << "MgsvLighting: ";
  (text << ... << std::forward<Args>(args));
  reshade::log::message(level, text.str().c_str());
}

// Report each diagnostic once per addon load, even when multiple contexts record it.
template <typename... Args>
inline void LogLightOnce(std::atomic_flag* reported, reshade::log::level level, Args&&... args) {
  if (reported->test(std::memory_order_relaxed)
      || reported->test_and_set(std::memory_order_relaxed)) return;
  LogLight(level, std::forward<Args>(args)...);
}

}  // namespace mgsv::lighting

#endif  // RENODX_GAMES_MGSV_LIGHTING_LOGGING_HPP_
