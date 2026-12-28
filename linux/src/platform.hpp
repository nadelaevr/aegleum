#pragma once

// Types at the boundary of the shared viewer and the GTK desktop. Pixel and
// message payloads have fixed widths; coordinates are signed, even off-screen.
#include <epoxy/gl.h>
#include <gtk/gtk.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

#define CALLBACK
#define WINAPI
using DWORD = std::uint32_t;
using UINT = unsigned int;
using LONG = long;
using WORD = std::uint16_t;
using BYTE = std::uint8_t;
using BOOL = int;
using ULONGLONG = unsigned long long;
using HWND = GtkWidget*;
using HINSTANCE = void*;
using COLORREF = std::uint32_t;
using WPARAM = std::uintptr_t;
using LPARAM = std::intptr_t;
using LRESULT = std::intptr_t;
struct RECT { long left, top, right, bottom; };
struct POINT { long x, y; };
struct SIZE { long cx, cy; };
constexpr UINT WM_APP = 0x8000;
constexpr int MAX_PATH = 4096;

// Linux wchar_t is UCS-4. Never round-trip a filename through the process
// locale: on libstdc++ path(wstring) can throw even under a UTF-8 locale.
inline std::string linuxUtf8(std::wstring_view text) {
  std::string result;
  result.reserve(text.size());
  for (wchar_t wc : text) {
    char bytes[6];
    const int n = g_unichar_to_utf8(g_unichar_validate(wc) ? wc : 0xfffd, bytes);
    result.append(bytes, n);
  }
  return result;
}

inline std::wstring linuxWide(std::string_view text) {
  std::wstring result;
  while (!text.empty()) {
    const auto c = g_utf8_get_char_validated(text.data(), text.size());
    if (c == gunichar(-1) || c == gunichar(-2)) {
      result.push_back(0xfffd);
      text.remove_prefix(1);
    } else {
      result.push_back(static_cast<wchar_t>(c));
      text.remove_prefix(g_utf8_next_char(text.data()) - text.data());
    }
  }
  return result;
}

inline std::filesystem::path nativePath(std::wstring_view path) { return linuxUtf8(path); }
inline std::wstring widePath(const std::filesystem::path& path) { return linuxWide(path.native()); }
inline int _wtoi(const wchar_t* value) { return static_cast<int>(std::wcstol(value, nullptr, 10)); }
inline FILE* _wfopen(const wchar_t* path, const wchar_t* mode) {
  return std::fopen(linuxUtf8(path).c_str(), linuxUtf8(mode).c_str());
}

inline DWORD linuxCopyString(std::wstring_view text, wchar_t* dest, DWORD length) {
  if (!dest || text.size() >= length) return text.size() + 1;
  std::copy(text.begin(), text.end(), dest);
  dest[text.size()] = 0;
  return text.size();
}
inline HINSTANCE GetModuleHandleW(std::nullptr_t) { return nullptr; }
inline DWORD GetModuleFileNameW(HINSTANCE, wchar_t* dest, DWORD length) {
  std::error_code ec;
  const auto path = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec) return 0;
  const DWORD n = linuxCopyString(widePath(path), dest, length);
  return n < length ? n : 0;
}
inline DWORD GetEnvironmentVariableW(const wchar_t* name, wchar_t* dest, DWORD length) {
  const char* value = g_getenv(linuxUtf8(name).c_str());
  return value ? linuxCopyString(linuxWide(value), dest, length) : 0;
}
inline DWORD GetCurrentProcessId() { return getpid(); }
inline DWORD GetTempPathW(DWORD length, wchar_t* dest) {
  // PACS downloads and extracted studies are private. Don't scan or clean
  // other processes' files directly under the system's shared /tmp.
  const std::string root = std::string(g_get_user_cache_dir()) + "/pet-viewer/tmp/";
  if (g_mkdir_with_parents(root.c_str(), 0700) != 0) return 0;
  const DWORD n = linuxCopyString(linuxWide(root), dest, length);
  return n < length ? n : 0;
}
inline bool CreateDirectoryW(const wchar_t* path, std::nullptr_t) {
  return g_mkdir_with_parents(linuxUtf8(path).c_str(), 0700) == 0;
}
inline bool DeleteFileW(const wchar_t* path) { return unlink(linuxUtf8(path).c_str()) == 0; }

struct LARGE_INTEGER { std::int64_t QuadPart; };
inline void QueryPerformanceFrequency(LARGE_INTEGER* value) { value->QuadPart = G_USEC_PER_SEC; }
inline void QueryPerformanceCounter(LARGE_INTEGER* value) { value->QuadPart = g_get_monotonic_time(); }
inline ULONGLONG GetTickCount64() { return g_get_monotonic_time() / 1000; }
inline void Sleep(DWORD millis) { g_usleep(millis * 1000UL); }
struct SYSTEMTIME { int wYear, wMonth, wDay, wHour, wMinute, wSecond, wMilliseconds; };
inline void GetLocalTime(SYSTEMTIME* value) {
  const auto now = g_get_real_time();
  const std::time_t seconds = now / G_USEC_PER_SEC;
  std::tm tm{};
  localtime_r(&seconds, &tm);
  *value = {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
            static_cast<int>((now / 1000) % 1000)};
}

inline bool linuxLaunchViewer(const std::vector<std::wstring>& paths) {
  std::vector<std::string> args{"/proc/self/exe"};
  for (const auto& path : paths) args.push_back(linuxUtf8(path));
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  return g_spawn_async(nullptr, argv.data(), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr,
                       nullptr, nullptr);
}
