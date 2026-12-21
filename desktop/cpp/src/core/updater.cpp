#include "core/updater.hpp"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include "core/json.hpp"
#include "core/util.hpp"

#ifndef PIIK_APP_VERSION
#define PIIK_APP_VERSION "1.2.8"
#endif

namespace piik::core {

namespace {

constexpr const char* kOwner = "Nth2Miss";
constexpr const char* kRepo = "Piik-RTC";
constexpr const char* kApiUrl = "https://api.github.com/repos/Nth2Miss/Piik-RTC/releases/latest";
constexpr const char* kVersionUrl = "https://github.com/Nth2Miss/Piik-RTC/releases/latest/download/version.json";
constexpr const char* kReleasesAtomUrl = "https://github.com/Nth2Miss/Piik-RTC/releases.atom";

const char* kProxyBases[] = {
    "https://gh-proxy.org/",
    "https://v4.gh-proxy.org/",
    "https://v6.gh-proxy.org/",
    "https://cdn.gh-proxy.org/",
};

bool is_hex64(const std::string& s) {
  if (s.size() != 64) return false;
  for (unsigned char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
  }
  return true;
}

std::string extract_version_token(const std::string& raw) {
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] < '0' || raw[i] > '9') continue;
    size_t j = i;
    int dots = 0;
    while (j < raw.size() && ((raw[j] >= '0' && raw[j] <= '9') || raw[j] == '.')) {
      if (raw[j] == '.') ++dots;
      ++j;
    }
    if (dots >= 2) {
      std::string cand = raw.substr(i, j - i);
      while (!cand.empty() && cand.back() == '.') cand.pop_back();
      if (cand.find('.') != std::string::npos) return cand;
    }
  }
  return {};
}

std::string normalize_tag(const std::string& raw) {
  std::string v = extract_version_token(raw);
  if (v.empty()) return {};
  return "v" + v;
}

void add_unique(std::vector<std::string>& vec, const std::string& val) {
  if (val.empty()) return;
  for (const auto& item : vec) {
    if (_stricmp(item.c_str(), val.c_str()) == 0) return;
  }
  vec.push_back(val);
}

std::string extract_atom_tag(const std::string& xml) {
  size_t entry = xml.find("<entry>");
  if (entry == std::string::npos) return {};
  size_t entry_end = xml.find("</entry>", entry);
  std::string sub = entry_end == std::string::npos ? xml.substr(entry) : xml.substr(entry, entry_end - entry);
  size_t t0 = sub.find("<title");
  if (t0 != std::string::npos) {
    size_t gt = sub.find('>', t0);
    size_t t1 = sub.find("</title>", gt == std::string::npos ? t0 : gt);
    if (gt != std::string::npos && t1 != std::string::npos) {
      std::string v = extract_version_token(sub.substr(gt + 1, t1 - gt - 1));
      if (!v.empty()) return v;
    }
  }
  size_t tag_pos = sub.find("/releases/tag/");
  if (tag_pos != std::string::npos) return extract_version_token(sub.substr(tag_pos + 14));
  return {};
}

void add_fallback_assets(ReleaseInfo& rel) {
  if (rel.version.empty()) return;
  std::string tag = rel.tag.empty() ? ("v" + rel.version) : rel.tag;
  std::string base = std::string("https://github.com/") + kOwner + "/" + kRepo + "/releases/download/" + tag + "/";
  add_unique(rel.asset_urls, base + "Piik-RTC-v" + rel.version + ".exe");
  add_unique(rel.asset_urls, base + "Piik-v" + rel.version + ".exe");
  add_unique(rel.asset_urls, base + "Piik.exe");
}

bool parse_manifest_json(const std::string& text, ReleaseInfo& out, bool require_trusted) {
  auto j = json::parse_or_null(text);
  if (!j.is_object()) return false;
  std::string ver = extract_version_token(j["version"].str());
  if (ver.empty()) return false;
  out = ReleaseInfo{};
  out.version = ver;
  out.tag = "v" + ver;
  out.html_url = std::string("https://github.com/") + kOwner + "/" + kRepo + "/releases/tag/" + out.tag;

  std::string exe = util::trim(j["exe"].str());
  std::string sha = util::to_lower(util::trim(j["exeSha256"].str()));
  std::string expected_exe = "Piik-RTC-v" + ver + ".exe";
  bool has_digest = (_stricmp(exe.c_str(), expected_exe.c_str()) == 0) && is_hex64(sha);
  if (require_trusted && !has_digest) return false;
  if (has_digest) {
    add_unique(out.trusted_sha256s, sha);
  }
  if (!exe.empty() && exe.find('/') == std::string::npos && exe.find('\\') == std::string::npos &&
      exe.size() > 4 && _stricmp(exe.c_str() + exe.size() - 4, ".exe") == 0) {
    add_unique(out.asset_urls, std::string("https://github.com/") + kOwner + "/" + kRepo + "/releases/download/" + out.tag + "/" + exe);
  }
  if (!require_trusted) add_fallback_assets(out);
  return !out.asset_urls.empty();
}

bool parse_api_json(const std::string& text, ReleaseInfo& out, bool require_trusted) {
  auto j = json::parse_or_null(text);
  if (!j.is_object()) return false;
  std::string tag = j["tag_name"].str();
  std::string ver = extract_version_token(tag);
  if (ver.empty()) return false;
  out = ReleaseInfo{};
  out.version = ver;
  out.tag = normalize_tag(tag);
  out.html_url = j["html_url"].str(std::string("https://github.com/") + kOwner + "/" + kRepo + "/releases/tag/" + out.tag);

  // Also check embedded <!-- piik-version {...} --> manifest in body
  std::string body = j["body"].str();
  size_t mk = body.find("<!-- piik-version");
  if (mk != std::string::npos) {
    mk += 17;
    size_t mk_end = body.find("-->", mk);
    if (mk_end != std::string::npos) {
      ReleaseInfo body_rel;
      if (parse_manifest_json(body.substr(mk, mk_end - mk), body_rel, true) && body_rel.version == ver) {
        for (const auto& s : body_rel.trusted_sha256s) add_unique(out.trusted_sha256s, s);
        for (const auto& u : body_rel.asset_urls) add_unique(out.asset_urls, u);
      }
    }
  }

  for (const auto& a : j["assets"].as_array()) {
    std::string name = a["name"].str();
    std::string dl = a["browser_download_url"].str();
    if (name.size() <= 4 || _stricmp(name.c_str() + name.size() - 4, ".exe") != 0) continue;
    if (dl.empty()) continue;
    std::string canonical = std::string("https://github.com/") + kOwner + "/" + kRepo + "/releases/download/" + out.tag + "/" + name;
    std::string digest = util::to_lower(a["digest"].str());
    if (digest.rfind("sha256:", 0) == 0 && is_hex64(digest.substr(7)) && dl == canonical) {
      add_unique(out.trusted_sha256s, digest.substr(7));
      add_unique(out.asset_urls, dl);
    } else if (!require_trusted) {
      add_unique(out.asset_urls, dl);
    }
  }

  if (require_trusted && (out.trusted_sha256s.empty() || out.asset_urls.empty())) return false;
  if (!require_trusted) add_fallback_assets(out);
  return true;
}

bool race_manifest_proxies(const net::HttpClient& http,
                           const std::string& manifest_url,
                           bool require_trusted,
                           ReleaseInfo& out,
                           std::string& last_err,
                           const std::atomic<bool>& cancel_flag,
                           const std::string& expected_version = {}) {
  auto session = http.session_handle();
  if (!session) return false;
  struct State {
    std::mutex gate;
    std::condition_variable cv;
    size_t total = 0;
    size_t finished = 0;
    bool has_result = false;
    ReleaseInfo best;
    std::string err;
  };
  auto state = std::make_shared<State>();
  state->total = std::size(kProxyBases);
  for (const char* proxy : kProxyBases) {
    std::string url = std::string(proxy) + manifest_url;
    std::thread([state, session, url, require_trusted, expected_version] {
      auto resp = net::HttpClient::get_url(session, url, 4500);
      ReleaseInfo candidate;
      bool ok = resp.ok() && parse_manifest_json(resp.body, candidate, require_trusted);
      if (ok && !expected_version.empty() && util::compare_semver(candidate.version, expected_version) != 0) {
        ok = false;
      }
      std::lock_guard<std::mutex> lock(state->gate);
      ++state->finished;
      if (ok) {
        if (!state->has_result || util::compare_semver(candidate.version, state->best.version) > 0) {
          state->best = std::move(candidate);
          state->has_result = true;
        }
      } else if (!resp.error.empty() && state->err.empty()) {
        state->err = resp.error;
      }
      state->cv.notify_all();
    }).detach();
  }

  auto start = std::chrono::steady_clock::now();
  auto first_hit_deadline = std::chrono::steady_clock::time_point::max();
  std::unique_lock<std::mutex> lock(state->gate);
  while (state->finished < state->total) {
    if (cancel_flag.load()) return false;
    auto now = std::chrono::steady_clock::now();
    if (state->has_result && first_hit_deadline == std::chrono::steady_clock::time_point::max()) {
      first_hit_deadline = now + std::chrono::milliseconds(350);
    }
    auto hard_deadline = start + std::chrono::milliseconds(5000);
    auto deadline = std::min(hard_deadline, first_hit_deadline);
    if (now >= deadline) break;
    auto step = std::min(deadline, now + std::chrono::milliseconds(100));
    state->cv.wait_until(lock, step);
  }
  if (cancel_flag.load()) return false;
  if (state->has_result) {
    out = std::move(state->best);
    return true;
  }
  if (!state->err.empty()) last_err = state->err;
  return false;
}

bool find_verified_release(net::HttpClient& http,
                           const ReleaseInfo& announced,
                           ReleaseInfo& out,
                           const std::atomic<bool>& cancel_flag) {
  std::string tag = announced.tag.empty() ? ("v" + announced.version) : announced.tag;
  std::string api = std::string("https://api.github.com/repos/") + kOwner + "/" + kRepo + "/releases/tags/" + tag;
  std::string manifest = std::string("https://github.com/") + kOwner + "/" + kRepo + "/releases/download/" + tag + "/version.json";
  std::string ignored_err;
  if (race_manifest_proxies(http, manifest, true, out, ignored_err, cancel_flag, announced.version)) {
    return true;
  }
  struct Route {
    std::string url;
    bool is_api;
    int timeout_ms;
  } routes[] = {
      {std::string("https://gh-proxy.org/") + api, true, 5000},
      {manifest, false, 6000},
      {api, true, 6000},
  };
  for (const auto& r : routes) {
    if (cancel_flag.load()) return false;
    auto resp = http.get_external(r.url, r.timeout_ms);
    if (!resp.ok()) continue;
    ReleaseInfo candidate;
    bool parsed = r.is_api ? parse_api_json(resp.body, candidate, true) : parse_manifest_json(resp.body, candidate, true);
    if (parsed && util::compare_semver(candidate.version, announced.version) == 0 &&
        !candidate.trusted_sha256s.empty() && !candidate.asset_urls.empty()) {
      out = std::move(candidate);
      return true;
    }
  }
  return false;
}

bool matches_release(const std::wstring& path, const ReleaseInfo& release) {
  if (release.trusted_sha256s.empty() || !util::file_exists(path)) return false;
  std::string actual = util::sha256_file(path);
  if (actual.empty()) return false;
  for (const auto& digest : release.trusted_sha256s) {
    if (_stricmp(actual.c_str(), digest.c_str()) == 0) return true;
  }
  return false;
}

bool same_path(const std::wstring& a, const std::wstring& b) {
  wchar_t fa[MAX_PATH]{}, fb[MAX_PATH]{};
  DWORD la = GetFullPathNameW(a.c_str(), MAX_PATH, fa, nullptr);
  DWORD lb = GetFullPathNameW(b.c_str(), MAX_PATH, fb, nullptr);
  const wchar_t* pa = (la > 0 && la < MAX_PATH) ? fa : a.c_str();
  const wchar_t* pb = (lb > 0 && lb < MAX_PATH) ? fb : b.c_str();
  return _wcsicmp(pa, pb) == 0;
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

bool launch_direct_child(const std::wstring& target_exe, const std::wstring& args) {
  std::wstring dir = target_exe;
  size_t slash = dir.find_last_of(L"\\/");
  dir = slash == std::wstring::npos ? L"." : dir.substr(0, slash);

  std::wstring cmd = L"\"" + target_exe + L"\" " + args;
  std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};

  BOOL started = CreateProcessW(target_exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE,
                                CREATE_BREAKAWAY_FROM_JOB, nullptr, dir.c_str(), &si, &pi);
  if (!started) {
    cmd_buf.assign(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');
    started = CreateProcessW(target_exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE,
                             0, nullptr, dir.c_str(), &si, &pi);
  }
  if (!started) {
    util::log_write("updater direct launch failed: " + std::to_string(GetLastError()));
    return false;
  }

  DWORD wait = WaitForSingleObject(pi.hProcess, 1200);
  CloseHandle(pi.hThread);
  if (wait == WAIT_OBJECT_0) {
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    util::log_write("updater child exited early code=" + std::to_string(code));
    return false;
  }
  DWORD pid = pi.dwProcessId;
  CloseHandle(pi.hProcess);
  util::log_write("updater handoff started child pid=" + std::to_string(pid));
  return true;
}

bool launch_powershell_fallback(const std::wstring& current_exe, const std::wstring& target_exe, DWORD old_pid) {
  std::wstring script =
      L"$oldPid = " + std::to_wstring(old_pid) + L"; "
      L"$target = '" + escape_ps(target_exe) + L"'; "
      L"$current = '" + escape_ps(current_exe) + L"'; "
      L"Start-Sleep -Milliseconds 600; "
      L"$sw = [System.Diagnostics.Stopwatch]::StartNew(); "
      L"while ((Get-Process -Id $oldPid -ErrorAction SilentlyContinue) -and $sw.ElapsedMilliseconds -lt 120000) { Start-Sleep -Milliseconds 300 }; "
      L"$p = Start-Process -FilePath $target -PassThru -ErrorAction SilentlyContinue; "
      L"if ($p) { Start-Sleep -Seconds 3; $p.Refresh(); if (-not $p.HasExited) { Remove-Item -LiteralPath $current -Force -ErrorAction SilentlyContinue } }";

  std::string encoded = util::base64_encode(reinterpret_cast<const uint8_t*>(script.data()),
                                            script.size() * sizeof(wchar_t));
  std::wstring ps_exe = L"powershell.exe";
  std::wstring args = L"-NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -EncodedCommand " + util::to_wide(encoded);
  std::wstring cmd = ps_exe + L" " + args;
  std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

}  // namespace

bool Updater::is_disabled() {
  wchar_t buf[32]{};
  DWORD len = GetEnvironmentVariableW(L"PIIK_DISABLE_UPDATE", buf, 32);
  if (len == 0 || len >= 32) return false;
  return _wcsicmp(buf, L"1") == 0 || _wcsicmp(buf, L"true") == 0;
}

std::wstring Updater::target_exe_path(const std::string& version) {
  return util::exe_directory() + L"\\Piik-RTC-v" + util::to_wide(version) + L".exe";
}

UpdateCheckResult Updater::check(net::HttpClient& http, bool manual, const std::atomic<bool>& cancel_flag) {
  UpdateCheckResult res;
  res.current_version = PIIK_APP_VERSION;
  if (!manual && is_disabled()) {
    res.state = "disabled";
    return res;
  }

  ReleaseInfo announced;
  std::string last_err;
  bool found_proxy_manifest = race_manifest_proxies(http, kVersionUrl, false, announced, last_err, cancel_flag);
  if (cancel_flag.load()) { res.state = "error"; res.error = t("updater.checkCanceled"); return res; }

  if (!found_proxy_manifest) {
    struct Probe {
      std::string url;
      int timeout_ms;
      enum Kind { Api, Manifest, Atom } kind;
    };
    static const Probe kFallbackRoutes[] = {
        {std::string("https://gh-proxy.org/") + kApiUrl, 4500, Probe::Api},
        {kVersionUrl, 6000, Probe::Manifest},
        {kApiUrl, 5000, Probe::Api},
        {kReleasesAtomUrl, 7000, Probe::Atom},
    };
    for (const auto& r : kFallbackRoutes) {
      if (cancel_flag.load()) { res.state = "error"; res.error = t("updater.checkCanceled"); return res; }
      auto resp = http.get_external(r.url, r.timeout_ms);
      if (!resp.ok()) {
        if (!resp.error.empty()) last_err = resp.error;
        continue;
      }
      bool ok = false;
      if (r.kind == Probe::Atom) {
        std::string ver = extract_atom_tag(resp.body);
        if (!ver.empty()) {
          announced.version = ver;
          announced.tag = "v" + ver;
          announced.html_url = std::string("https://github.com/") + kOwner + "/" + kRepo + "/releases/tag/" + announced.tag;
          add_fallback_assets(announced);
          ok = true;
        }
      } else if (r.kind == Probe::Api) {
        ok = parse_api_json(resp.body, announced, false);
      } else {
        ok = parse_manifest_json(resp.body, announced, false);
      }
      if (ok && !announced.version.empty()) break;
      last_err = t("updater.parseMetadataFailed");
    }
  }

  if (announced.version.empty()) {
    res.state = "error";
    res.error = last_err.empty() ? t("updater.checkNetworkRetry") : last_err;
    return res;
  }

  res.latest_version = announced.version;
  res.html_url = announced.html_url;
  if (util::compare_semver(announced.version, PIIK_APP_VERSION) <= 0) {
    res.state = "latest";
    res.release = std::move(announced);
    return res;
  }

  ReleaseInfo verified;
  if (!announced.trusted_sha256s.empty() && !announced.asset_urls.empty()) {
    verified = std::move(announced);
  } else if (!find_verified_release(http, announced, verified, cancel_flag)) {
    res.state = "error";
    res.error = t("updater.missingShaInfo");
    return res;
  }

  res.state = "available";
  res.latest_version = verified.version;
  res.html_url = verified.html_url;
  res.already_downloaded = matches_release(target_exe_path(verified.version), verified);
  res.release = std::move(verified);
  return res;
}

bool Updater::install(net::HttpClient& http,
                      const ReleaseInfo& release,
                      const std::atomic<bool>& cancel_flag,
                      std::function<void(const UpdateProgress&)> on_progress,
                      std::wstring& out_target_path,
                      std::string& error) {
  error.clear();
  if (release.version.empty() || release.trusted_sha256s.empty() || release.asset_urls.empty()) {
    error = t("updater.missingVerifyInfo");
    return false;
  }

  out_target_path = target_exe_path(release.version);
  if (matches_release(out_target_path, release)) {
    if (on_progress) on_progress({"starting", 100, 0.0});
    return true;
  }

  std::vector<std::string> proxy_urls;
  for (const auto& asset : release.asset_urls) {
    for (const char* proxy : kProxyBases) add_unique(proxy_urls, std::string(proxy) + asset);
  }
  std::vector<std::string> direct_urls;
  for (const auto& asset : release.asset_urls) add_unique(direct_urls, asset);

  if (on_progress) on_progress({"probing", -1, 0.0});

  struct RankedRoute {
    std::string url;
    double speed = 0.0;
  };
  auto probe_batch = [&](const std::vector<std::string>& urls) {
    std::vector<RankedRoute> ok;
    auto session = http.session_handle();
    if (!session || urls.empty()) return ok;
    struct State {
      std::mutex gate;
      std::condition_variable cv;
      std::atomic<bool> local_cancel{false};
      size_t total = 0;
      size_t finished = 0;
      std::vector<RankedRoute> ok;
    };
    auto state = std::make_shared<State>();
    state->total = urls.size();
    for (const auto& url : urls) {
      std::thread([state, session, url] {
        int64_t len = -1;
        double spd = 0.0;
        if (!state->local_cancel.load() &&
            net::HttpClient::probe_url(session, url, len, spd, 4500, &state->local_cancel) &&
            spd > 0.0) {
          std::lock_guard<std::mutex> lock(state->gate);
          state->ok.push_back({url, spd});
        }
        {
          std::lock_guard<std::mutex> lock(state->gate);
          ++state->finished;
        }
        state->cv.notify_all();
      }).detach();
    }

    auto start = std::chrono::steady_clock::now();
    auto grace_deadline = std::chrono::steady_clock::time_point::max();
    std::unique_lock<std::mutex> lock(state->gate);
    while (state->finished < state->total) {
      if (cancel_flag.load()) {
        state->local_cancel.store(true);
        return std::vector<RankedRoute>{};
      }
      auto now = std::chrono::steady_clock::now();
      if (!state->ok.empty() && grace_deadline == std::chrono::steady_clock::time_point::max()) {
        // Once at least one healthy mirror answers, wait up to 1.5s more for peers
        // instead of blocking on a dead/hanging host.
        grace_deadline = now + std::chrono::milliseconds(1500);
      }
      auto hard_deadline = start + std::chrono::milliseconds(5000);
      auto deadline = std::min(hard_deadline, grace_deadline);
      if (now >= deadline) break;
      auto step = std::min(deadline, now + std::chrono::milliseconds(100));
      state->cv.wait_until(lock, step);
    }
    state->local_cancel.store(true);
    ok = state->ok;
    std::sort(ok.begin(), ok.end(), [](const RankedRoute& a, const RankedRoute& b) {
      return a.speed > b.speed;
    });
    return ok;
  };

  std::vector<RankedRoute> ranked = probe_batch(proxy_urls);
  if (cancel_flag.load()) { error = t("updater.updateCanceled"); return false; }
  if (ranked.empty()) {
    ranked = probe_batch(direct_urls);
    if (cancel_flag.load()) { error = t("updater.updateCanceled"); return false; }
  }

  std::vector<std::string> ordered_urls;
  for (const auto& r : ranked) add_unique(ordered_urls, r.url);
  for (const auto& url : proxy_urls) add_unique(ordered_urls, url);
  for (const auto& url : direct_urls) add_unique(ordered_urls, url);

  std::wstring tmp_path = out_target_path + L"." + std::to_wstring(GetCurrentProcessId()) + L".download";
  std::vector<std::string> errors;
  for (const auto& url : ordered_urls) {
    if (cancel_flag.load()) {
      DeleteFileW(tmp_path.c_str());
      error = t("updater.updateCanceled");
      return false;
    }
    DeleteFileW(tmp_path.c_str());
    if (on_progress) on_progress({"downloading", 0, 0.0});
    std::string dl_err;
    bool downloaded = http.download_file(
        url, tmp_path, 30000,
        [&](int64_t received, int64_t total, double bps) {
          int pct = total > 0 ? static_cast<int>(std::min<int64_t>(99, received * 100 / total)) : -1;
          if (on_progress) on_progress({"downloading", pct, bps});
        },
        &cancel_flag, dl_err);
    if (!downloaded) {
      errors.push_back(dl_err);
      continue;
    }

    if (on_progress) on_progress({"verifying", 99, 0.0});
    if (!matches_release(tmp_path, release)) {
      DeleteFileW(tmp_path.c_str());
      errors.push_back(t("updater.sha256Mismatch"));
      continue;
    }

    if (!MoveFileExW(tmp_path.c_str(), out_target_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DeleteFileW(tmp_path.c_str());
      errors.push_back(t("updater.writeFailed", {{"code", std::to_string(GetLastError())}}));
      continue;
    }

    if (on_progress) on_progress({"starting", 100, 0.0});
    util::log_write("updater downloaded & verified: " + util::to_utf8(out_target_path));
    return true;
  }

  DeleteFileW(tmp_path.c_str());
  error = errors.empty() ? t("updater.noRoutes") : errors.front();
  return false;
}

bool Updater::handoff_and_launch(const std::wstring& target_exe, std::string& error) {
  error.clear();
  std::wstring current = util::exe_path();
  if (current.empty() || same_path(current, target_exe)) {
    error = t("updater.sameFilename");
    return false;
  }
  DWORD pid = GetCurrentProcessId();
  std::wstring args = L"--restart-after=" + std::to_wstring(pid) + L" --delete-old=\"" + current + L"\"";
  if (launch_direct_child(target_exe, args)) return true;
  if (launch_powershell_fallback(current, target_exe, pid)) return true;
  error = t("updater.handoffFailed");
  return false;
}

}  // namespace piik::core
