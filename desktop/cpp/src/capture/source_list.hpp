#pragma once
#include <vector>
#include "core/models.hpp"

namespace piik::capture {

struct SourceListResult {
  std::vector<DesktopSource> sources;
  std::vector<DesktopAppInfo> apps;
  bool process_loopback_supported = false;
};

class SourceList {
 public:
  static bool is_voice_name(const std::string& exe_stem);
  static SourceListResult enumerate(HWND exclude_hwnd = nullptr);
};

}  // namespace piik::capture
