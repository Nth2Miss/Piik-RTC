#include "rtc/native_runtime.hpp"
#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <mutex>
#include "core/json.hpp"
#include "core/util.hpp"

#ifndef PIIK_HAS_VOLC_HEADERS
#define PIIK_HAS_VOLC_HEADERS 0
#endif
#ifndef PIIK_HAS_AGORA_HEADERS
#define PIIK_HAS_AGORA_HEADERS 0
#endif
#ifndef PIIK_HAS_ZEGO_HEADERS
#define PIIK_HAS_ZEGO_HEADERS 0
#endif

namespace piik::rtc {

namespace {

std::string runtime_title(const std::string& key, const std::string& fallback) {
  if (key == "volc") return t("native.runtime.volc.title");
  if (key == "agora") return t("native.runtime.agora.title");
  if (key == "zego") return t("native.runtime.zego.title");
  return fallback;
}

std::string runtime_size_hint(const std::string& key, const std::string& fallback) {
  if (key == "volc") return t("native.runtime.volc.size");
  if (key == "agora") return t("native.runtime.agora.size");
  if (key == "zego") return t("native.runtime.zego.size");
  return fallback;
}

const RuntimeSpec& volc_spec() {
  static const RuntimeSpec s{
      "volc",
      "native-volc",
      "火山原生组件",
      "3.60.107",
      "3.60.107.2100",
      "https://portal.volccdn.com/obj/volcfe/cloud-universal-doc/upload_ea0375d4e0a1dba99e6c4adc082da1b3.zip",
      54226331LL,
      "3c90a7cb0e57a4e6b1f5eda3fa8dbfdb190635360a149cb739098713623463d7",
      "VolcEngineRTC_Windows_3.60.107.2100/VolcEngineRTC/bin/x64/",
      4,
      {"VolcEngineRTC.dll", "RTCFFmpeg.dll", "openh264-4.dll", "libEGL.dll", "libGLESv2.dll", "pthreadVC2.dll"},
      true,
      "约 52 MB",
  };
  return s;
}

const RuntimeSpec& agora_spec() {
  static const RuntimeSpec s{
      "agora",
      "native-agora",
      "声网原生组件",
      "4.6.2.70",
      "4.6.2.70",
      "https://download.agora.io/sdk/release/Agora_Native_SDK_for_Windows_rel.v4.6.2.70_31618_FULL_20260211_1724_1009714.zip",
      106031646LL,
      "1fea98acb1172a04ac6f75abba27453d1fb24b84143fda6b05701252d9c9678f",
      "Agora_Native_SDK_for_Windows_FULL/sdk/x86_64/",
      3,
      {
          "agora_rtc_sdk.dll",
          "libaosl.dll",
          "libagora-ffmpeg.dll",
          "libagora-soundtouch.dll",
          "libagora-fdkaac.dll",
          "video_dec.dll",
          "video_enc.dll",
          "libagora_video_encoder_extension.dll",
          "libagora-wgc.dll",
          "libagora_screen_capture_extension.dll",
      },
      false,
      "约 101 MB",
  };
  return s;
}

const RuntimeSpec& zego_spec() {
  static const RuntimeSpec s{
      "zego",
      "native-zego",
      "即构原生组件",
      "3.25.0.50976",
      "3.25.0.50976",
      "https://artifact-node.zego.cloud/generic/rtc/public/native/ZegoExpressVideo/win/ZegoExpressVideo-win-shared-cpp.zip?version=3.25.0.50976",
      29386420LL,
      "36f6e28383ff5bba5df54dae7deee90194eeed4e7cdcdbdadcf629f209a7cd04",
      "release/Library/x64/",
      3,
      {"ZegoExpressEngine.dll"},
      false,
      "约 28 MB",
  };
  return s;
}

bool dir_has_all_dlls(const std::wstring& dir, const RuntimeSpec& spec) {
  if (dir.empty() || !util::dir_exists(dir)) return false;
  for (const auto& dll : spec.required_dlls) {
    if (!util::file_exists(dir + L"\\" + util::to_wide(dll))) return false;
  }
  return true;
}

std::wstring install_root(const RuntimeSpec& spec) {
  return util::data_directory() + L"\\" + util::to_wide(spec.folder);
}

std::wstring bundled_directory(const RuntimeSpec& spec) {
  std::wstring exe_dir = util::exe_directory();
  std::wstring wfolder = util::to_wide(spec.folder);
  const std::wstring candidates[] = {
      exe_dir + L"\\" + wfolder,
      exe_dir + L"\\..\\" + wfolder,
      exe_dir + L"\\..\\..\\release\\" + wfolder,
      exe_dir + L"\\..\\..\\..\\release\\" + wfolder,
  };
  for (const auto& c : candidates) {
    if (dir_has_all_dlls(c, spec)) return c;
  }
  return {};
}

std::string read_manifest_version(const std::wstring& dir) {
  std::string text = util::read_text_file(dir + L"\\version.json");
  if (text.empty()) return {};
  auto j = json::parse_or_null(text);
  return j.is_object() ? j["version"].str() : std::string{};
}

std::wstring quote_arg(const std::wstring& s) {
  std::wstring out = L"\"";
  for (wchar_t c : s) {
    if (c == L'"') out += L"\\\"";
    else out.push_back(c);
  }
  out.push_back(L'"');
  return out;
}

bool run_hidden_command(const std::wstring& cmd_line, DWORD timeout_ms, DWORD& exit_code) {
  exit_code = 1;
  std::vector<wchar_t> buf(cmd_line.begin(), cmd_line.end());
  buf.push_back(L'\0');
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    return false;
  }
  DWORD wait = WaitForSingleObject(pi.hProcess, timeout_ms);
  if (wait != WAIT_OBJECT_0) {
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return false;
  }
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return exit_code == 0;
}

bool extract_with_tar(const std::wstring& zip_path, const std::wstring& staging_dir, const RuntimeSpec& spec) {
  wchar_t sys_dir[MAX_PATH]{};
  GetSystemDirectoryW(sys_dir, MAX_PATH);
  std::wstring tar_exe = std::wstring(sys_dir) + L"\\tar.exe";
  if (!util::file_exists(tar_exe)) tar_exe = L"tar.exe";

  std::wstring cmd = quote_arg(tar_exe) + L" -xf " + quote_arg(zip_path) + L" -C " + quote_arg(staging_dir) +
                     L" --strip-components=" + std::to_wstring(spec.strip_components);
  for (const auto& dll : spec.required_dlls) {
    cmd += L" " + quote_arg(util::to_wide(spec.zip_prefix + dll));
  }
  DWORD code = 1;
  return run_hidden_command(cmd, 120000, code) && dir_has_all_dlls(staging_dir, spec);
}

std::wstring escape_ps(const std::wstring& s) {
  std::wstring out;
  out.reserve(s.size() + 8);
  for (wchar_t c : s) {
    if (c == L'\'') out += L"''";
    else out.push_back(c);
  }
  return out;
}

bool extract_with_powershell(const std::wstring& zip_path, const std::wstring& staging_dir, const RuntimeSpec& spec) {
  std::wstring wanted_list;
  for (size_t i = 0; i < spec.required_dlls.size(); ++i) {
    if (i > 0) wanted_list += L",";
    wanted_list += L"'" + escape_ps(util::to_wide(spec.zip_prefix + spec.required_dlls[i])) + L"'";
  }
  std::wstring script =
      L"$ErrorActionPreference = 'Stop'; "
      L"Add-Type -AssemblyName System.IO.Compression.FileSystem; "
      L"$zip = [System.IO.Compression.ZipFile]::OpenRead('" + escape_ps(zip_path) + L"'); "
      L"$wanted = @(" + wanted_list + L"); "
      L"$dest = '" + escape_ps(staging_dir) + L"'; "
      L"try { "
      L"  foreach ($entry in $zip.Entries) { "
      L"    if ($wanted -contains $entry.FullName) { "
      L"      [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $dest $entry.Name), $true); "
      L"    } "
      L"  } "
      L"} finally { $zip.Dispose() }";
  std::string encoded = util::base64_encode(reinterpret_cast<const uint8_t*>(script.data()),
                                            script.size() * sizeof(wchar_t));
  std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -EncodedCommand " +
                     util::to_wide(encoded);
  DWORD code = 1;
  return run_hidden_command(cmd, 180000, code) && dir_has_all_dlls(staging_dir, spec);
}

void cleanup_other_dirs(const std::wstring& root, const std::wstring& keep_dir) {
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    std::wstring child = root + L"\\" + fd.cFileName;
    if (!keep_dir.empty() && _wcsicmp(child.c_str(), keep_dir.c_str()) == 0) continue;
    util::delete_directory_recursive(child);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
}

std::wstring runtime_cache_root() {
  return util::data_directory() + L"\\.runtime-cache";
}

bool create_dir_tree(const std::wstring& dir) {
  if (dir.empty()) return false;
  if (util::dir_exists(dir)) return true;
  size_t slash = dir.find_last_of(L"\\/");
  if (slash != std::wstring::npos && slash > 0) {
    std::wstring parent = dir.substr(0, slash);
    if (!parent.empty() && parent.back() != L':') {
      create_dir_tree(parent);
    }
  }
  return CreateDirectoryW(dir.c_str(), nullptr) != FALSE || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool copy_directory_files(const std::wstring& src, const std::wstring& dst) {
  if (!create_dir_tree(dst)) return false;
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((src + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  bool ok = true;
  do {
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    std::wstring sfile = src + L"\\" + fd.cFileName;
    std::wstring dfile = dst + L"\\" + fd.cFileName;
    if (!CopyFileW(sfile.c_str(), dfile.c_str(), FALSE)) {
      ok = false;
      break;
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return ok;
}

bool is_all_digits(const wchar_t* s) {
  if (!s || !*s) return false;
  for (const wchar_t* p = s; *p; ++p) {
    if (*p < L'0' || *p > L'9') return false;
  }
  return true;
}

bool can_delete_tree(const std::wstring& dir) {
  if (dir.empty() || !util::dir_exists(dir)) return true;
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return true;
  bool ok = true;
  do {
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    std::wstring child = dir + L"\\" + fd.cFileName;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (!can_delete_tree(child)) { ok = false; break; }
    } else {
      HANDLE fh = CreateFileW(child.c_str(), DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (fh == INVALID_HANDLE_VALUE) { ok = false; break; }
      CloseHandle(fh);
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return ok;
}

bool merge_staging_into_existing(const std::wstring& staging, const std::wstring& target) {
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((staging + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  bool ok = true;
  do {
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    std::wstring src = staging + L"\\" + fd.cFileName;
    std::wstring dst = target + L"\\" + fd.cFileName;
    if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) continue;
    if (util::file_exists(dst)) {
      std::string src_hash = util::sha256_file(src);
      std::string dst_hash = util::sha256_file(dst);
      if (!src_hash.empty() && _stricmp(src_hash.c_str(), dst_hash.c_str()) == 0) {
        DeleteFileW(src.c_str());
        continue;
      }
    }
    ok = false;
    break;
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return ok;
}

}  // namespace

std::string NativeRuntime::canonical_key(const std::string& provider) {
  if (provider == "volc" || provider == "volc2") return "volc";
  if (provider == "agora") return "agora";
  if (provider == "zego") return "zego";
  return "";
}

const RuntimeSpec* NativeRuntime::spec_for(const std::string& provider) {
  std::string key = canonical_key(provider);
  if (key == "volc") return &volc_spec();
  if (key == "agora") return &agora_spec();
  if (key == "zego") return &zego_spec();
  return nullptr;
}

bool NativeRuntime::headers_compiled_for(const std::string& provider) {
  std::string key = canonical_key(provider);
  if (key == "volc") return PIIK_HAS_VOLC_HEADERS != 0;
  if (key == "agora") return PIIK_HAS_AGORA_HEADERS != 0;
  if (key == "zego") return PIIK_HAS_ZEGO_HEADERS != 0;
  return false;
}

std::wstring NativeRuntime::resolve_directory(const std::string& provider) {
  const RuntimeSpec* spec = spec_for(provider);
  if (!spec) return {};

  std::wstring bundled = bundled_directory(*spec);
  if (!bundled.empty()) return bundled;

  std::wstring root = install_root(*spec);
  std::wstring exact = root + L"\\" + util::to_wide(spec->version);
  if (dir_has_all_dlls(exact, *spec)) return exact;

  if (!util::dir_exists(root)) return {};
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return {};
  std::wstring best;
  do {
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    if (wcsncmp(fd.cFileName, L".staging-", 9) == 0) continue;
    std::wstring cand = root + L"\\" + fd.cFileName;
    if (dir_has_all_dlls(cand, *spec) && cand > best) best = cand;
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return best;
}

std::wstring NativeRuntime::prepare_load_directory(const std::string& provider) {
  const RuntimeSpec* spec = spec_for(provider);
  if (!spec) return {};
  std::wstring bundled = bundled_directory(*spec);
  if (!bundled.empty()) return bundled;

  std::wstring src = resolve_directory(provider);
  if (src.empty()) return {};

  size_t slash = src.find_last_of(L"\\/");
  std::wstring leaf = (slash == std::wstring::npos) ? util::to_wide(spec->version) : src.substr(slash + 1);
  if (leaf.empty()) leaf = util::to_wide(spec->version);

  static std::mutex g_prepare_gate;
  std::lock_guard<std::mutex> lock(g_prepare_gate);
  std::wstring dst = runtime_cache_root() + L"\\" + std::to_wstring(GetCurrentProcessId()) +
                     L"\\" + util::to_wide(spec->key) + L"\\" + leaf;
  if (dir_has_all_dlls(dst, *spec)) return dst;

  util::delete_directory_recursive(dst);
  if (!copy_directory_files(src, dst) || !dir_has_all_dlls(dst, *spec)) {
    util::delete_directory_recursive(dst);
    return {};
  }
  return dst;
}

void NativeRuntime::cleanup_stale_caches() {
  std::wstring root = runtime_cache_root();
  if (!util::dir_exists(root)) return;
  DWORD self_pid = GetCurrentProcessId();
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    std::wstring child = root + L"\\" + fd.cFileName;
    if (!is_all_digits(fd.cFileName)) {
      util::delete_directory_recursive(child);
      continue;
    }
    DWORD pid = static_cast<DWORD>(std::wcstoul(fd.cFileName, nullptr, 10));
    if (pid == self_pid) continue;
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool alive = false;
    if (hp) {
      DWORD code = 0;
      if (GetExitCodeProcess(hp, &code) && code == STILL_ACTIVE) alive = true;
      CloseHandle(hp);
    } else if (GetLastError() == ERROR_ACCESS_DENIED) {
      alive = true;
    }
    if (!alive) util::delete_directory_recursive(child);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
}

RuntimeStatus NativeRuntime::status(const std::string& provider) {
  RuntimeStatus st;
  const RuntimeSpec* spec = spec_for(provider);
  if (!spec) return st;
  st.supported = headers_compiled_for(provider);
  st.key = spec->key;
  st.title = runtime_title(spec->key, spec->title);
  st.version = spec->version;
  st.size_hint = runtime_size_hint(spec->key, spec->size_hint);
  if (!st.supported) return st;

  std::wstring bundled = bundled_directory(*spec);
  if (!bundled.empty()) {
    st.available = true;
    st.bundled = true;
    st.directory = bundled;
    st.installed_version = read_manifest_version(bundled);
    if (st.installed_version.empty()) st.installed_version = spec->version;
    return st;
  }

  std::wstring dir = resolve_directory(provider);
  if (!dir.empty()) {
    st.available = true;
    st.bundled = false;
    st.directory = dir;
    st.installed_version = read_manifest_version(dir);
    if (st.installed_version.empty()) st.installed_version = spec->version;
  }
  return st;
}

bool NativeRuntime::uninstall(const std::string& provider, std::string& error) {
  error.clear();
  const RuntimeSpec* spec = spec_for(provider);
  if (!spec) {
    error = t("native.runtime.unsupported");
    return false;
  }
  if (bundled_directory(*spec).size() > 0) {
    error = t("native.runtime.bundled");
    return false;
  }
  std::wstring root = install_root(*spec);
  if (!util::dir_exists(root)) return true;
  if (!can_delete_tree(root)) {
    error = t("native.runtime.uninstallBusy", {{"title", runtime_title(spec->key, spec->title)}});
    return false;
  }
  util::delete_directory_recursive(root);
  if (util::dir_exists(root)) {
    error = t("native.runtime.uninstallBusy", {{"title", runtime_title(spec->key, spec->title)}});
    return false;
  }
  util::log_write("native runtime uninstalled: " + spec->key);
  return true;
}

bool NativeRuntime::install(net::HttpClient& http,
                            const std::string& provider,
                            const std::atomic<bool>& cancel_flag,
                            std::function<void(const RuntimeProgress&)> on_progress,
                            std::string& error) {
  error.clear();
  const RuntimeSpec* spec = spec_for(provider);
  if (!spec) {
    error = t("native.runtime.unsupported");
    return false;
  }
  if (!headers_compiled_for(provider)) {
    error = t("native.runtime.buildMissingInterface", {{"title", runtime_title(spec->key, spec->title)}});
    return false;
  }

  std::wstring root = install_root(*spec);
  CreateDirectoryW(root.c_str(), nullptr);
  std::wstring target = root + L"\\" + util::to_wide(spec->version);
  if (dir_has_all_dlls(target, *spec)) {
    if (on_progress) on_progress({"done", 100, spec->archive_size, spec->archive_size, 0.0});
    return true;
  }

  // Clean up any leftover staging directories before starting
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((root + L"\\.staging-*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        util::delete_directory_recursive(root + L"\\" + fd.cFileName);
      }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }

  wchar_t temp_dir[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp_dir);
  std::wstring temp_root = std::wstring(temp_dir) + L"PiikRTC";
  CreateDirectoryW(temp_root.c_str(), nullptr);
  std::wstring zip_path = temp_root + L"\\" + util::to_wide(spec->folder) + L"-" + std::to_wstring(GetCurrentProcessId()) + L".zip";
  std::wstring staging = root + L"\\.staging-" + std::to_wstring(GetCurrentProcessId());
  util::delete_directory_recursive(staging);
  CreateDirectoryW(staging.c_str(), nullptr);

  auto cleanup_temp = [&] {
    DeleteFileW(zip_path.c_str());
    util::delete_directory_recursive(staging);
  };

  if (on_progress) on_progress({"downloading", 0, 0, spec->archive_size, 0.0});
  std::string dl_err;
  bool dl_ok = http.download_file(
      spec->url, zip_path, 45000,
      [&](int64_t received, int64_t total, double bps) {
        int64_t denom = total > 0 ? total : spec->archive_size;
        int pct = denom > 0 ? static_cast<int>(std::min<int64_t>(99, received * 100 / denom)) : 0;
        if (on_progress) on_progress({"downloading", pct, received, denom, bps});
      },
      &cancel_flag, dl_err);
  if (!dl_ok) {
    cleanup_temp();
    error = t("native.runtime.downloadFailed", {{"title", runtime_title(spec->key, spec->title)}, {"error", dl_err}});
    return false;
  }

  if (on_progress) on_progress({"verifying", 100, spec->archive_size, spec->archive_size, 0.0});
  std::string actual_sha = util::sha256_file(zip_path);
  if (actual_sha.empty() || _stricmp(actual_sha.c_str(), spec->sha256.c_str()) != 0) {
    cleanup_temp();
    error = t("native.runtime.sha256Failed", {{"title", runtime_title(spec->key, spec->title)}});
    return false;
  }

  if (on_progress) on_progress({"extracting", 100, spec->archive_size, spec->archive_size, 0.0});
  bool extracted = extract_with_tar(zip_path, staging, *spec);
  if (!extracted) {
    util::delete_directory_recursive(staging);
    CreateDirectoryW(staging.c_str(), nullptr);
    extracted = extract_with_powershell(zip_path, staging, *spec);
  }
  DeleteFileW(zip_path.c_str());

  if (!extracted) {
    util::delete_directory_recursive(staging);
    error = t("native.runtime.extractFailed", {{"title", runtime_title(spec->key, spec->title)}});
    return false;
  }

  json::Value meta = json::Value::object();
  meta["provider"] = spec->key;
  meta["version"] = spec->version;
  meta["sdk"] = spec->sdk;
  meta["archiveSha256"] = spec->sha256;
  util::write_text_file(staging + L"\\version.json", meta.dump() + "\n");

  if (util::dir_exists(target)) {
    util::delete_directory_recursive(target);
    if (util::dir_exists(target)) {
      bool merged = merge_staging_into_existing(staging, target) && dir_has_all_dlls(target, *spec);
      util::delete_directory_recursive(staging);
      if (!merged) {
        error = t("native.runtime.oldVersionInUse");
        return false;
      }
    } else if (!MoveFileW(staging.c_str(), target.c_str())) {
      util::delete_directory_recursive(staging);
      error = t("native.runtime.installDirFailed", {{"title", runtime_title(spec->key, spec->title)}, {"code", std::to_string(GetLastError())}});
      return false;
    }
  } else if (!MoveFileW(staging.c_str(), target.c_str())) {
    util::delete_directory_recursive(staging);
    error = t("native.runtime.installDirFailed", {{"title", runtime_title(spec->key, spec->title)}, {"code", std::to_string(GetLastError())}});
    return false;
  }

  cleanup_other_dirs(root, target);
  if (on_progress) on_progress({"done", 100, spec->archive_size, spec->archive_size, 0.0});
  util::log_write("native runtime installed: " + spec->key + " " + spec->version + " -> " + util::to_utf8(target));
  return true;
}

}  // namespace piik::rtc
