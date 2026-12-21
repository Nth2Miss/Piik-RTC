#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <wincrypt.h>
#include <shlobj.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include "core/models.hpp"

namespace piik::util {

inline std::wstring to_wide(const std::string& utf8) {
  if (utf8.empty()) return {};
  int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (len <= 0) return {};
  std::wstring out(static_cast<size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
  return out;
}

inline std::string to_utf8(const std::wstring& wide) {
  if (wide.empty()) return {};
  int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
  if (len <= 0) return {};
  std::string out(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), len, nullptr, nullptr);
  return out;
}

inline std::string trim(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  size_t b = s.size();
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

inline std::string to_lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

inline std::string to_upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  return s;
}

inline int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

inline int64_t monotonic_us() {
  static const LARGE_INTEGER freq = [] {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    return f;
  }();
  LARGE_INTEGER counter{};
  QueryPerformanceCounter(&counter);
  return static_cast<int64_t>((static_cast<double>(counter.QuadPart) * 1'000'000.0) / static_cast<double>(freq.QuadPart));
}

inline std::wstring data_directory() {
  PWSTR path = nullptr;
  std::wstring dir;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)) && path) {
    dir = std::wstring(path) + L"\\PiikRTC";
    CoTaskMemFree(path);
  } else {
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    dir = std::wstring(temp) + L"PiikRTC";
  }
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

inline std::wstring exe_path() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0) return L"";
    if (len < buf.size() - 1) {
      buf.resize(len);
      return buf;
    }
    buf.resize(buf.size() * 2);
    if (buf.size() > 32768) return L"";
  }
}

inline std::wstring exe_directory() {
  std::wstring full = exe_path();
  if (full.empty()) return L".";
  size_t pos = full.find_last_of(L"\\/");
  return pos == std::wstring::npos ? L"." : full.substr(0, pos);
}

inline std::string sha256_file(const std::wstring& path) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (h == INVALID_HANDLE_VALUE) return {};

  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  std::string hex;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
    DWORD obj_len = 0, data_len = 0, hash_len = 0;
    BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &data_len, 0);
    BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hash_len), sizeof(hash_len), &data_len, 0);
    std::vector<uint8_t> obj(obj_len);
    std::vector<uint8_t> digest(hash_len);
    if (obj_len > 0 && hash_len == 32 &&
        BCryptCreateHash(alg, &hash, obj.data(), obj_len, nullptr, 0, 0) == 0) {
      std::vector<uint8_t> buf(65536);
      DWORD read = 0;
      bool ok = true;
      while (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr)) {
        if (read == 0) break;
        if (BCryptHashData(hash, buf.data(), read, 0) != 0) {
          ok = false;
          break;
        }
      }
      if (ok && BCryptFinishHash(hash, digest.data(), hash_len, 0) == 0) {
        static const char kHex[] = "0123456789abcdef";
        hex.reserve(64);
        for (uint8_t b : digest) {
          hex.push_back(kHex[b >> 4]);
          hex.push_back(kHex[b & 0x0F]);
        }
      }
      BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
  }
  CloseHandle(h);
  return hex;
}

inline void delete_directory_recursive(const std::wstring& dir) {
  if (dir.empty()) return;
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
      std::wstring child = dir + L"\\" + fd.cFileName;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        delete_directory_recursive(child);
      } else {
        SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(child.c_str());
      }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  RemoveDirectoryW(dir.c_str());
}

inline void parse_semver(const std::string& raw, int out[3]) {
  out[0] = out[1] = out[2] = 0;
  std::string s = trim(raw);
  if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
  int idx = 0;
  for (size_t i = 0; i < s.size() && idx < 3; ++i) {
    if (s[i] >= '0' && s[i] <= '9') {
      out[idx] = out[idx] * 10 + (s[i] - '0');
    } else if (s[i] == '.') {
      ++idx;
    } else {
      break;
    }
  }
}

inline int compare_semver(const std::string& a, const std::string& b) {
  int va[3]{}, vb[3]{};
  parse_semver(a, va);
  parse_semver(b, vb);
  for (int i = 0; i < 3; ++i) {
    if (va[i] != vb[i]) return va[i] > vb[i] ? 1 : -1;
  }
  return 0;
}

inline bool file_exists(const std::wstring& path) {
  DWORD attr = GetFileAttributesW(path.c_str());
  return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline bool dir_exists(const std::wstring& path) {
  DWORD attr = GetFileAttributesW(path.c_str());
  return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline std::string read_text_file(const std::wstring& path) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return {};
  std::ostringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
}

inline bool write_text_file(const std::wstring& path, const std::string& content) {
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs) return false;
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  return ofs.good();
}

inline void log_write(const std::string& message) {
  static std::mutex gate;
  std::lock_guard<std::mutex> lock(gate);
  static const std::wstring log_path = [] {
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    return std::wstring(temp) + L"piik-native.log";
  }();
  SYSTEMTIME st{};
  GetLocalTime(&st);
  char prefix[64];
  std::snprintf(prefix, sizeof(prefix), "%02d:%02d:%02d.%03d [%lu] ",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
  std::ofstream ofs(log_path, std::ios::binary | std::ios::app);
  if (!ofs) return;
  ofs << prefix << message << "\r\n";
}

inline bool system_prefers_dark() {
  DWORD value = 1;
  DWORD size = sizeof(value);
  LSTATUS status = RegGetValueW(
      HKEY_CURRENT_USER,
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
      L"AppsUseLightTheme",
      RRF_RT_REG_DWORD, nullptr, &value, &size);
  if (status != ERROR_SUCCESS) return false;
  return value == 0;
}

inline int os_build_number() {
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (!ntdll) return 0;
  auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
  if (!fn) return 0;
  OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  if (fn(&info) != 0) return 0;
  return static_cast<int>(info.dwBuildNumber);
}

inline double process_memory_mb() {
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
    return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
  }
  return 0.0;
}

inline double process_cpu_percent() {
  static std::mutex gate;
  static uint64_t last_sys = 0;
  static uint64_t last_proc = 0;
  static double last_value = 0.0;
  static int cpus = [] {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    return std::max(1, static_cast<int>(si.dwNumberOfProcessors));
  }();

  std::lock_guard<std::mutex> lock(gate);
  FILETIME ft_now{}, ft_create{}, ft_exit{}, ft_kernel{}, ft_user{};
  GetSystemTimeAsFileTime(&ft_now);
  if (!GetProcessTimes(GetCurrentProcess(), &ft_create, &ft_exit, &ft_kernel, &ft_user)) return last_value;
  auto to_u64 = [](const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  };
  uint64_t sys = to_u64(ft_now);
  uint64_t proc = to_u64(ft_kernel) + to_u64(ft_user);
  if (last_sys > 0 && sys > last_sys) {
    double delta_sys = static_cast<double>(sys - last_sys);
    double delta_proc = static_cast<double>(proc - last_proc);
    if (delta_sys >= 2'500'000.0) {  // >= 250ms window
      last_value = std::clamp((delta_proc / delta_sys) * 100.0 / cpus, 0.0, 100.0);
      last_sys = sys;
      last_proc = proc;
    }
  } else {
    last_sys = sys;
    last_proc = proc;
  }
  return last_value;
}

inline std::string base64_encode(const uint8_t* data, size_t len) {
  if (!data || len == 0) return {};
  DWORD out_len = 0;
  CryptBinaryToStringA(data, static_cast<DWORD>(len), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &out_len);
  if (out_len == 0) return {};
  std::string out(out_len, '\0');
  CryptBinaryToStringA(data, static_cast<DWORD>(len), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &out_len);
  while (!out.empty() && out.back() == '\0') out.pop_back();
  return out;
}

inline std::vector<uint8_t> base64_decode(const std::string& b64) {
  if (b64.empty()) return {};
  DWORD out_len = 0;
  if (!CryptStringToBinaryA(b64.c_str(), static_cast<DWORD>(b64.size()), CRYPT_STRING_BASE64, nullptr, &out_len, nullptr, nullptr))
    return {};
  std::vector<uint8_t> out(out_len);
  if (!CryptStringToBinaryA(b64.c_str(), static_cast<DWORD>(b64.size()), CRYPT_STRING_BASE64, out.data(), &out_len, nullptr, nullptr))
    return {};
  out.resize(out_len);
  return out;
}

inline std::string dpapi_protect(const std::string& plain) {
  if (plain.empty()) return {};
  DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
  DATA_BLOB out{};
  if (!CryptProtectData(&in, L"PiikRTC", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
  std::string encoded = base64_encode(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return encoded;
}

inline std::string dpapi_unprotect(const std::string& encoded) {
  auto bytes = base64_decode(encoded);
  if (bytes.empty()) return {};
  DATA_BLOB in{static_cast<DWORD>(bytes.size()), bytes.data()};
  DATA_BLOB out{};
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
  std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
  LocalFree(out.pbData);
  return plain;
}

inline std::string normalize_origin(const std::string& raw) {
  std::string s = trim(raw);
  if (s.empty()) return {};
  if (s.find("://") == std::string::npos) s = "https://" + s;
  size_t scheme_end = s.find("://");
  std::string scheme = to_lower(s.substr(0, scheme_end));
  if (scheme != "http" && scheme != "https") return {};
  std::string rest = s.substr(scheme_end + 3);
  size_t slash = rest.find_first_of("/?#");
  std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
  size_t at = authority.rfind('@');
  if (at != std::string::npos) authority = authority.substr(at + 1);
  if (authority.empty()) return {};
  return scheme + "://" + authority;
}

inline bool parse_url(const std::string& url, bool& https, std::string& host, int& port, std::string& path) {
  size_t scheme_end = url.find("://");
  if (scheme_end == std::string::npos) return false;
  std::string scheme = to_lower(url.substr(0, scheme_end));
  if (scheme == "https" || scheme == "wss") https = true;
  else if (scheme == "http" || scheme == "ws") https = false;
  else return false;
  std::string rest = url.substr(scheme_end + 3);
  size_t slash = rest.find('/');
  std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
  path = slash == std::string::npos ? "/" : rest.substr(slash);
  size_t at = authority.rfind('@');
  if (at != std::string::npos) authority = authority.substr(at + 1);
  if (authority.empty()) return false;
  if (authority.front() == '[') {
    size_t close = authority.find(']');
    if (close == std::string::npos) return false;
    host = authority.substr(1, close - 1);
    if (close + 1 < authority.size() && authority[close + 1] == ':') port = std::atoi(authority.c_str() + close + 2);
    else port = https ? 443 : 80;
  } else {
    size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
      host = authority.substr(0, colon);
      port = std::atoi(authority.c_str() + colon + 1);
    } else {
      host = authority;
      port = https ? 443 : 80;
    }
  }
  return !host.empty() && port > 0 && port <= 65535;
}

inline std::string format_bitrate(int64_t bps) {
  if (bps <= 0) return "—";
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.1f Mbps", static_cast<double>(bps) / 1'000'000.0);
  return buf;
}

inline std::string format_fps(double fps) {
  if (fps <= 0.0 || !std::isfinite(fps)) return "—";
  char buf[32];
  if (fps >= 10.0) std::snprintf(buf, sizeof(buf), "%.0f fps", fps);
  else std::snprintf(buf, sizeof(buf), "%.1f fps", fps);
  return buf;
}

inline std::string format_amount(double value, bool valid) {
  if (!valid || !std::isfinite(value)) return "—";
  double v = value <= 500.0 ? std::floor(value * 100.0) / 100.0 : value;
  char buf[64];
  if (std::fabs(v - std::round(v)) < 0.005) std::snprintf(buf, sizeof(buf), "%.0f", v);
  else std::snprintf(buf, sizeof(buf), "%.2f", v);
  return buf;
}

inline std::string username_error(const std::string& raw) {
  std::string s = trim(raw);
  if (s.empty()) return t("username.empty");
  // Count Unicode codepoints (UTF-8)
  size_t len = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) != 0x80) ++len;
  }
  if (len > 24) return t("username.maxLength");
  return {};
}

inline void copy_to_clipboard(HWND hwnd, const std::string& utf8) {
  std::wstring w = to_wide(utf8);
  if (!OpenClipboard(hwnd)) return;
  EmptyClipboard();
  size_t bytes = (w.size() + 1) * sizeof(wchar_t);
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (mem) {
    void* ptr = GlobalLock(mem);
    if (ptr) {
      std::memcpy(ptr, w.c_str(), bytes);
      GlobalUnlock(mem);
      SetClipboardData(CF_UNICODETEXT, mem);
    } else {
      GlobalFree(mem);
    }
  }
  CloseClipboard();
}

inline std::string read_from_clipboard(HWND hwnd) {
  if (!OpenClipboard(hwnd)) return {};
  std::string out;
  HANDLE data = GetClipboardData(CF_UNICODETEXT);
  if (data) {
    auto* ptr = static_cast<const wchar_t*>(GlobalLock(data));
    if (ptr) {
      out = to_utf8(ptr);
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
  return out;
}

}  // namespace piik::util
