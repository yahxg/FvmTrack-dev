#pragma once
#include <filesystem>
#include <objbase.h>
#include "../release_version.h"

#pragma comment(lib, "ole32.lib")

namespace release_update
{
namespace fs = std::filesystem;
static HANDLE worker = nullptr;
static fs::path scratch;
static ULONGLONG nextCheck = 0;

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
  wchar_t exe[MAX_PATH] = {}, temp[MAX_PATH] = {}, system[MAX_PATH] = {};
  const DWORD exeLen = GetModuleFileNameW(nullptr, exe, _countof(exe));
  const DWORD tempLen = GetTempPathW(_countof(temp), temp);
  const UINT systemLen = GetSystemDirectoryW(system, _countof(system));
  if (!exeLen || exeLen >= _countof(exe) || !tempLen || tempLen >= _countof(temp)
    || !systemLen || systemLen >= _countof(system))
    return false;
  const fs::path root = fs::path(exe).parent_path();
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
  std::wstring args = L"\"" + ps.wstring() + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \""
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
}
