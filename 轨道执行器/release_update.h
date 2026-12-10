#pragma once
#include <filesystem>
#include <fstream>
#include <objbase.h>
#include "../release_version.h"

#pragma comment(lib, "ole32.lib")

namespace release_update
{
namespace fs = std::filesystem;
static HANDLE worker = nullptr;
static fs::path scratch;
static ULONGLONG nextCheck = 0;

static fs::path InstallRoot()
{
  wchar_t exe[MAX_PATH] = {};
  const DWORD len = GetModuleFileNameW(nullptr, exe, _countof(exe));
  return len && len < _countof(exe) ? fs::path(exe).parent_path() : fs::path();
}

static bool WriteMarker(const fs::path &path, const char *value)
{
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
    FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return false;
  const DWORD size = static_cast<DWORD>(strlen(value));
  DWORD written = 0;
  const bool ok = WriteFile(file, value, size, &written, nullptr) && written == size;
  CloseHandle(file);
  if (!ok)
    DeleteFileW(path.c_str());
  return ok;
}

static bool StartWorker()
{
  wchar_t temp[MAX_PATH] = {}, system[MAX_PATH] = {};
  const fs::path root = InstallRoot();
  const DWORD tempLen = GetTempPathW(_countof(temp), temp);
  const UINT systemLen = GetSystemDirectoryW(system, _countof(system));
  if (root.empty() || !tempLen || tempLen >= _countof(temp)
    || !systemLen || systemLen >= _countof(system))
    return false;
  const fs::path updater = root / L"updater";
  if (GetFileAttributesW((updater / L"update_worker.ps1").c_str()) == INVALID_FILE_ATTRIBUTES)
    return false;

  GUID id;
  wchar_t name[40] = {};
  if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, _countof(name)))
    return false;
  scratch = fs::path(temp) / (std::wstring(L"fvm-release-update-") + name);
  if (!CreateDirectoryW(scratch.c_str(), nullptr))
    return false;
  const fs::path script = scratch / L"update_worker.ps1";
  const fs::path key = scratch / L"update-public-key.xml";
  const auto discard = [&]()
  {
    DeleteFileW(script.c_str());
    DeleteFileW(key.c_str());
    RemoveDirectoryW(scratch.c_str());
  };
  if (!CopyFileW((updater / script.filename()).c_str(), script.c_str(), TRUE)
    || !CopyFileW((updater / key.filename()).c_str(), key.c_str(), TRUE))
  {
    discard();
    return false;
  }

  const fs::path ps = fs::path(system) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
  std::wstring args = L"\"" + ps.wstring() + L"\" -NoProfile -Sta -NonInteractive -ExecutionPolicy Bypass -File \""
    + script.wstring() + L"\" -Root \"" + root.wstring() + L"\" -Scratch \"" + scratch.wstring()
    + L"\" -OwnerPid " + std::to_wstring(GetCurrentProcessId());
  // 本机验证可使用环回 HTTP。测试源也必须使用同一发布签名。
  wchar_t testPort[8] = {};
  const DWORD portLen = GetEnvironmentVariableW(L"FVM_UPDATE_TEST_PORT", testPort, _countof(testPort));
  if (portLen && portLen < _countof(testPort))
  {
    wchar_t *end = nullptr;
    const unsigned long port = wcstoul(testPort, &end, 10);
    if (!*end && port && port <= 65535)
      args += L" -TestBase http://127.0.0.1:" + std::to_wstring(port) + L"/releases";
  }
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process = {};
  if (!CreateProcessW(ps.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
    nullptr, scratch.c_str(), &startup, &process))
  {
    discard();
    return false;
  }
  CloseHandle(process.hThread);
  worker = process.hProcess;
  return true;
}

static bool Poll(bool enabled, bool idle)
{
  wchar_t health[MAX_PATH] = {};
  const DWORD len = GetEnvironmentVariableW(L"FVM_UPDATE_HEALTH", health, _countof(health));
  if (len)
  {
    SetEnvironmentVariableW(L"FVM_UPDATE_HEALTH", nullptr);
    if (len < _countof(health))
      WriteMarker(fs::path(health), FVM_RELEASE_VERSION);
  }
  if (!enabled)
    return false;
  if (worker && WaitForSingleObject(worker, 0) != WAIT_TIMEOUT)
  {
    CloseHandle(worker);
    worker = nullptr;
    nextCheck = GetTickCount64() + 30 * 60 * 1000;
  }
  if (worker)
    return idle && GetFileAttributesW((scratch / L"ready").c_str()) != INVALID_FILE_ATTRIBUTES
      && WriteMarker(scratch / L"apply", "");
  if (GetTickCount64() >= nextCheck && !StartWorker())
    nextCheck = GetTickCount64() + 30 * 60 * 1000;
  return false;
}

// 读取随包公告，用安装目录内的版本标记沿用原版只显示一次的行为。
static bool ShowNoticeOnce(HWND owner)
{
  const fs::path root = InstallRoot();
  if (root.empty())
    return false;
  std::ifstream file(root / L"release-notice.txt", std::ios::binary);
  if (!file)
    return false;

  const fs::path history = root / L"用户参数" / L"更新公告";
  const fs::path seen = history / (FVM_RELEASE_VERSION ".seen");
  if (GetFileAttributesW(seen.c_str()) != INVALID_FILE_ATTRIBUTES)
    return true;

  std::string bytes(16 * 1024 + 1, '\0');
  file.read(bytes.data(), bytes.size());
  const int size = static_cast<int>(file.gcount());
  if (file.bad() || size <= 0 || size > 16 * 1024)
    return true;
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
  if (!count)
    return true;
  std::wstring text(count, L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, text.data(), count) != count)
    return true;

  std::error_code error;
  fs::create_directories(history, error);
  if (!error && WriteMarker(seen, FVM_RELEASE_VERSION))
    MessageBoxW(owner, text.c_str(), L"更新公告", MB_OK | MB_ICONINFORMATION);
  return true;
}
}
