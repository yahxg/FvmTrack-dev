// 原生自解压引导器。发布脚本将 ZIP 直接附加到 PE 之后。
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <utility>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../third_party/miniz/miniz.h"
#include "../release_version.h"

namespace fs = std::filesystem;
using namespace std::literals;

namespace
{
struct Error
{
  std::wstring text;
  DWORD code = 0;
};

[[noreturn]] void Fail(std::wstring message, DWORD code = 0)
{
  throw Error{std::move(message), code};
}

class Handle
{
public:
  explicit Handle(HANDLE handle) : value(handle) {}
  ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;
  explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
  HANDLE get() const { return value; }
private:
  HANDLE value;
};

constexpr std::wstring_view programs[] = {
  L"轨道执行器.exe", L"轨道编辑器.exe", L"轨道模拟器.exe", L"综合截图工具.exe",
  L"骏卡充值.exe", L"用户参数\\综合截图工具.exe", L"附加程序\\工具\\junka_pay.exe"
};

bool Equals(std::wstring_view a, std::wstring_view b)
{
  return a.size() == b.size()
    && CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool StartsWith(std::wstring_view name, std::wstring_view prefix)
{
  return name.size() >= prefix.size() && Equals(name.substr(0, prefix.size()), prefix);
}

bool IsPublic(std::wstring_view path)
{
  for (std::wstring_view item : {L"附加程序"sv, L"资源文件"sv, L"预制轨道"sv, L"预制列表"sv})
    if (Equals(path, item) || (path.size() > item.size() && path[item.size()] == L'\\' && StartsWith(path, item)))
      return true;
  return false;
}

bool PreserveExisting(std::wstring_view path)
{
  return Equals(path, L"qqbot\\config.json") || Equals(path, L"k1p.txt") || Equals(path, L"k2p.txt")
    || Equals(path, L"预制列表\\打卡.txt")
    || StartsWith(path, L"预制列表\\营地配置\\")
    || Equals(path, L"用户参数\\文本\\秒杀站点.txt")
    || Equals(path, L"附加程序\\文本\\骏卡池.txt")
    || Equals(path, L"附加程序\\文本\\骏卡日氪.txt");
}

bool CanUpgrade(std::wstring_view path, bool directory)
{
  if (IsPublic(path))
    return true;
  if (directory)
    return Equals(path, L"用户参数") || StartsWith(path, L"用户参数\\");
  for (auto program : programs)
    if (Equals(path, program))
      return true;
  return Equals(path, L"release-version.txt") || Equals(path, L"release-notice.txt") || Equals(path, L"track-defaults.json")
    || Equals(path, L"updater") || Equals(path, L"updater\\update_worker.ps1")
    || Equals(path, L"updater\\update-public-key.xml") || Equals(path, L"updater\\guild-overwrite.txt")
    || Equals(path, L"k1p.txt") || Equals(path, L"k2p.txt")
    || Equals(path, L"使用说明.txt") || Equals(path, L"Miniz-LICENSE.txt") || Equals(path, L"qqbot\\main.py")
    || Equals(path, L"qqbot\\start.bat") || Equals(path, L"qqbot\\使用说明.txt")
    || PreserveExisting(path);
}

DWORD Attributes(const fs::path &path)
{
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES)
  {
    const DWORD error = GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
      Fail(L"无法访问路径 " + path.native(), error);
  }
  return attributes;
}

bool HasTrackInstall(const fs::path &root)
{
  for (auto name : {L"轨道执行器.exe", L"预制列表", L"用户参数"})
    if (Attributes(root / name) != INVALID_FILE_ATTRIBUTES)
      return true;
  return false;
}

void CheckBusyPrograms(const fs::path &root, const std::vector<fs::path> &replacedPrograms)
{
  const Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snapshot)
    Fail(L"无法检查正在运行的程序", GetLastError());
  PROCESSENTRY32W entry = {};
  entry.dwSize = sizeof(entry);
  if (!Process32FirstW(snapshot.get(), &entry))
    Fail(L"无法读取正在运行的程序", GetLastError());
  do
  {
    for (const fs::path &rel : replacedPrograms)
    {
      if (!Equals(entry.szExeFile, rel.filename().native()))
        continue;
      const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
      wchar_t name[32768] = {};
      DWORD length = static_cast<DWORD>(std::size(name));
      if (process && QueryFullProcessImageNameW(process.get(), 0, name, &length)
        && Equals(std::wstring_view(name, length), (root / rel).native()))
        Fail(L"目标目录中的程序正在运行，请先关闭 " + rel.native());
    }
  } while (Process32NextW(snapshot.get(), &entry));
}

fs::path ModulePath()
{
  std::wstring result(32768, L'\0');
  const DWORD size = GetModuleFileNameW(nullptr, result.data(), static_cast<DWORD>(result.size()));
  if (!size || size >= result.size())
    Fail(L"无法确定安装包位置", GetLastError());
  result.resize(size);
  return fs::path(result);
}

std::vector<unsigned char> ReadPackage(const fs::path &path)
{
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  const auto size = file.tellg();
  if (size < 22)
    Fail(L"无法读取安装包");
  std::vector<unsigned char> contents(static_cast<size_t>(size));
  file.seekg(0);
  if (!file.read(reinterpret_cast<char *>(contents.data()), static_cast<std::streamsize>(contents.size())))
    Fail(L"无法完整读取安装包");
  return contents;
}

uint32_t LittleEndian(const unsigned char *data, int length)
{
  uint32_t value = 0;
  for (int i = 0; i < length; i++)
    value |= static_cast<uint32_t>(data[i]) << (i * 8);
  return value;
}

size_t FindZipStart(const std::vector<unsigned char> &contents)
{
  const size_t first = contents.size() > 65557 ? contents.size() - 65557 : 1;
  for (size_t pos = contents.size() - 22; pos >= first && pos > 0; --pos)
  {
    const auto *eocd = contents.data() + pos;
    if (LittleEndian(eocd, 4) != 0x06054b50 || pos + 22 + LittleEndian(eocd + 20, 2) != contents.size())
      continue;
    if (LittleEndian(eocd + 4, 4) != 0 || LittleEndian(eocd + 8, 2) != LittleEndian(eocd + 10, 2))
      continue;
    const uint64_t central = uint64_t{LittleEndian(eocd + 12, 4)} + LittleEndian(eocd + 16, 4);
    if (central < pos && pos - central <= contents.size() - 4
      && LittleEndian(contents.data() + (pos - central), 4) == 0x04034b50)
      return static_cast<size_t>(pos - central);
  }
  Fail(L"找不到有效的内嵌 ZIP，安装包可能已损坏");
}

class Archive
{
public:
  explicit Archive(const std::vector<unsigned char> &contents)
  {
    const size_t offset = FindZipStart(contents);
    if (!mz_zip_reader_init_mem(&zip, contents.data() + offset, contents.size() - offset, 0))
      Fail(L"无法读取内嵌 ZIP 目录");
  }
  ~Archive() { mz_zip_reader_end(&zip); }
  Archive(const Archive &) = delete;
  Archive &operator=(const Archive &) = delete;
  mz_zip_archive zip = {};
};

std::wstring DecodeName(const std::string &name)
{
  const int length = static_cast<int>(name.size());
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), length, nullptr, 0);
  if (count <= 0)
    Fail(L"安装包中有无法读取的文件名");
  std::wstring result(count, L'\0');
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), length, result.data(), count))
    Fail(L"安装包中有无法读取的文件名");
  return result;
}

bool IsDeviceName(std::wstring_view name)
{
  auto part = name.substr(0, name.find(L'.'));
  while (!part.empty() && part.back() == L' ')
    part.remove_suffix(1);
  for (auto device : {L"CON"sv, L"PRN"sv, L"AUX"sv, L"NUL"sv, L"CONIN$"sv, L"CONOUT$"sv})
    if (Equals(part, device))
      return true;
  return part.size() == 4 && (StartsWith(part, L"COM") || StartsWith(part, L"LPT"))
    && std::wstring_view(L"123456789¹²³").find(part.back()) != std::wstring_view::npos;
}

std::wstring EntryName(mz_zip_archive &zip, mz_uint index, bool directory)
{
  const mz_uint count = mz_zip_reader_get_filename(&zip, index, nullptr, 0);
  if (count < 2 || count > 32768)
    Fail(L"安装包中有无效的路径");
  std::string raw(count, '\0');
  if (mz_zip_reader_get_filename(&zip, index, raw.data(), count) != count)
    Fail(L"无法读取安装包中的路径");
  raw.pop_back();
  std::wstring name = DecodeName(raw);
  if (directory && !name.empty() && name.back() == L'/')
    name.pop_back();
  if (name.empty() || name.front() == L'/' || name.back() == L'/')
    Fail(L"安装包中有无效的路径");
  for (size_t start = 0; start < name.size(); )
  {
    const auto slash = name.find(L'/', start);
    const auto length = (slash == std::wstring::npos ? name.size() : slash) - start;
    const auto part = std::wstring_view(name).substr(start, length);
    if (part.empty() || part.back() == L' ' || part.back() == L'.' || IsDeviceName(part)
      || std::any_of(part.begin(), part.end(), [](wchar_t c) { return c < 32 || wcschr(L"\\:*?\"<>|", c) != nullptr; }))
      Fail(L"安装包中有无效的路径 " + name);
    if (slash == std::wstring::npos)
      break;
    start = slash + 1;
  }
  std::replace(name.begin(), name.end(), L'/', L'\\');
  return name;
}

struct CaseInsensitiveLess
{
  bool operator()(const std::wstring &a, const std::wstring &b) const
  {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
  }
};

struct Entry
{
  fs::path path;
  mz_uint index;
  bool directory;
  bool preserve;
  bool installed = false;
  bool replaced = false;
};

std::vector<Entry> ReadEntries(Archive &archive, bool full)
{
  std::vector<Entry> entries;
  std::set<std::wstring, CaseInsensitiveLess> names;
  const mz_uint count = mz_zip_reader_get_num_files(&archive.zip);
  if (count == 0)
    Fail(L"安装包没有文件");
  for (mz_uint i = 0; i < count; i++)
  {
    const bool directory = mz_zip_reader_is_file_a_directory(&archive.zip, i) != 0;
    const auto path = EntryName(archive.zip, i, directory);
    if (!names.insert(path).second)
      Fail(L"安装包中有重复的路径 " + path);
    if (full || CanUpgrade(path, directory))
      entries.push_back({fs::path(path), i, directory, !directory && PreserveExisting(path)});
  }
  return entries;
}

void EnsureDirectories(const fs::path &root, const fs::path &relative, std::vector<fs::path> *created = nullptr)
{
  fs::path current = root;
  for (const auto &part : relative)
  {
    current /= part;
    DWORD attrs = Attributes(current);
    if (attrs == INVALID_FILE_ATTRIBUTES)
    {
      if (CreateDirectoryW(current.c_str(), nullptr))
      {
        if (created)
          created->push_back(current);
        continue;
      }
      const DWORD error = GetLastError();
      if (error != ERROR_ALREADY_EXISTS)
        Fail(L"无法创建目录 " + current.native(), error);
      attrs = Attributes(current);
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
      Fail(L"目标路径不是普通目录 " + current.native());
  }
}

class Staging
{
public:
  explicit Staging(const fs::path &root)
  {
    GUID id = {};
    wchar_t name[40] = {};
    if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, name, static_cast<int>(std::size(name))) == 0)
      Fail(L"无法建立安装暂存目录");
    path = root / (L".fvm-install-"s + name);
    if (!CreateDirectoryW(path.c_str(), nullptr))
      Fail(L"无法建立安装暂存目录 " + path.native(), GetLastError());
  }

  ~Staging()
  {
    if (!keep)
    {
      std::error_code error;
      fs::remove_all(path, error);
    }
  }

  fs::path path;
  bool keep = false;
};

void ExtractFiles(Archive &archive, const fs::path &payload, const std::vector<Entry> &entries)
{
  for (const auto &entry : entries)
  {
    if (entry.directory)
      continue;
    mz_zip_archive_file_stat info = {};
    if (!mz_zip_reader_file_stat(&archive.zip, entry.index, &info)
      || info.m_uncomp_size >= static_cast<mz_uint64>((std::numeric_limits<std::streamsize>::max)()))
      Fail(L"无法读取安装文件 " + entry.path.native());
    const size_t size = static_cast<size_t>(info.m_uncomp_size);
    // 空文件也交给解压库处理，并核对实际内容的 CRC。
    std::vector<unsigned char> bytes(size ? size : 1);
    if (!mz_zip_reader_extract_to_mem(&archive.zip, entry.index, bytes.data(), size, 0)
      || mz_crc32(0, bytes.data(), size) != info.m_crc32)
      Fail(L"解压校验失败 " + entry.path.native());
    EnsureDirectories(payload, entry.path.parent_path());
    std::ofstream file(payload / entry.path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(size));
    file.close();
    if (!file)
      Fail(L"无法写入暂存文件 " + entry.path.native());
  }
}

bool RestoreFiles(const fs::path &root, const fs::path &backup, const std::vector<Entry> &entries)
{
  bool restored = true;
  for (auto it = entries.rbegin(); it != entries.rend(); ++it)
  {
    if (!it->installed)
      continue;
    const fs::path destination = root / it->path;
    if (it->replaced)
      restored &= MoveFileExW((backup / it->path).c_str(), destination.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    else
      restored &= DeleteFileW(destination.c_str()) != 0;
  }
  return restored;
}

int InstallFiles(const fs::path &root, Staging &staging, std::vector<Entry> &entries,
  const fs::path &resetUserDirectory)
{
  const auto payload = staging.path / L"payload";
  const auto backup = staging.path / L"previous";
  std::vector<fs::path> created;
  int installed = 0;
  const auto userBackup = staging.path / L"previous-user";
  bool userMoved = false;
  try
  {
    if (!resetUserDirectory.empty())
    {
      const auto user = root / resetUserDirectory;
      EnsureDirectories(root, resetUserDirectory);
      for (const auto &item : fs::recursive_directory_iterator(user))
        if (Attributes(item.path()) & FILE_ATTRIBUTE_REPARSE_POINT)
          Fail(L"用户参数包含重解析路径 " + item.path().native());
      if (!MoveFileExW(user.c_str(), userBackup.c_str(), MOVEFILE_WRITE_THROUGH))
        Fail(L"无法备份单窗口用户参数 " + user.native(), GetLastError());
      userMoved = true;
    }
    for (auto &entry : entries)
    {
      if (entry.directory)
      {
        EnsureDirectories(root, entry.path, &created);
        continue;
      }

      EnsureDirectories(root, entry.path.parent_path(), &created);
      const fs::path destination = root / entry.path;
      const DWORD attrs = Attributes(destination);
      const bool exists = attrs != INVALID_FILE_ATTRIBUTES;
      if (exists && entry.preserve)
        continue;
      if (exists)
      {
        if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
          Fail(L"目标文件不是普通文件 " + entry.path.native());
        EnsureDirectories(backup, entry.path.parent_path());
        if (!CopyFileW(destination.c_str(), (backup / entry.path).c_str(), TRUE))
          Fail(L"无法备份文件 " + entry.path.native(), GetLastError());
      }
      const DWORD flags = MOVEFILE_WRITE_THROUGH | (exists ? MOVEFILE_REPLACE_EXISTING : 0);
      if (!MoveFileExW((payload / entry.path).c_str(), destination.c_str(), flags))
        Fail(L"无法写入文件 " + entry.path.native(), GetLastError());
      entry.replaced = exists;
      entry.installed = true;
      installed++;
    }
  }
  catch (...)
  {
    const bool filesRestored = RestoreFiles(root, backup, entries);
    for (auto it = created.rbegin(); it != created.rend(); ++it)
      RemoveDirectoryW(it->c_str());
    const bool userRestored = !userMoved || MoveFileExW(userBackup.c_str(),
      (root / resetUserDirectory).c_str(), MOVEFILE_WRITE_THROUGH);
    if (!filesRestored || !userRestored)
    {
      staging.keep = true;
      Fail(L"部分文件无法恢复，备份保留在 " + staging.path.native());
    }
    throw;
  }
  return installed;
}

#include "custom_slot_migration.h"

constexpr auto guildOverwriteFile = L"updater\\guild-overwrite.txt";

void AddGuildLabelEntries(const fs::path &root, const fs::path &payload,
  const std::vector<fs::path> &labels, std::vector<Entry> &entries, std::vector<Entry> &extra)
{
  std::ifstream file(payload / guildOverwriteFile, std::ios::binary);
  if (!file)
    Fail(L"无法读取公会任务覆盖清单");
  std::string line;
  while (std::getline(file, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto path = DecodeName(line);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    auto entry = std::find_if(entries.begin(), entries.end(), [&](const Entry &item) {
      return !item.directory && Equals(path, item.path.native());
    });
    if (entry == entries.end())
      Fail(L"公会任务覆盖文件未随包提供 " + path);
    entry->preserve = false;
    for (const auto &label : labels)
    {
      const auto relative = label / entry->path;
      if (Attributes(root / relative) != INVALID_FILE_ATTRIBUTES)
        extra.push_back({relative, entry->index, false, false});
    }
  }
}

bool ResetSingleWindowForThisUpgrade(const fs::path &root)
{
  if (std::string_view(FVM_RELEASE_VERSION) != "0.12.2")
    return false;
  const auto path = root / L"release-version.txt";
  if (Attributes(path) == INVALID_FILE_ATTRIBUTES)
    return true; // v0.11 及以前没有发行版本文件。
  std::ifstream version(path);
  unsigned major = 0, minor = 0, patch = 0;
  char first = 0, second = 0;
  if (!(version >> major >> first >> minor >> second >> patch) || first != '.' || second != '.')
    return false;
  return major == 0 && (minor < 12 || (minor == 12 && patch < 2));
}

std::wstring Install(const fs::path &package)
{
  const fs::path root = package.parent_path();
  const Handle lock(CreateFileW((root / L".fvm-install.lock").c_str(), GENERIC_WRITE | DELETE,
    0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
  if (!lock)
    Fail(L"无法锁定安装目录，请检查权限或是否已有安装正在进行", GetLastError());

  const bool full = !HasTrackInstall(root);
  const auto contents = ReadPackage(package);
  Archive archive(contents);
  auto entries = ReadEntries(archive, full);
  std::vector<fs::path> executables;
  for (const auto &entry : entries)
    if (!entry.directory && Equals(entry.path.extension().native(), L".exe"))
    {
      if (Equals((root / entry.path).native(), package.native()))
        Fail(L"安装包名称与待安装程序相同，请使用发布时的安装包文件名");
      executables.push_back(entry.path);
    }
  CheckBusyPrograms(root, executables);

  Staging staging(root);
  EnsureDirectories(staging.path, L"payload");
  EnsureDirectories(staging.path, L"previous");
  const auto payload = staging.path / L"payload";
  ExtractFiles(archive, payload, entries);
  fs::path resetUserDirectory;
  if (!full)
  {
    const auto labels = LegacySlotFolders(root);
    std::vector<Entry> extra;
    AddGuildLabelEntries(root, payload, labels, entries, extra);
    ExtractFiles(archive, payload, extra);

    if (labels.size() == 1 && ResetSingleWindowForThisUpgrade(root)
      && IsSlotDirectory(Attributes(root / labels.front() / L"用户参数")))
    {
      resetUserDirectory = labels.front() / L"用户参数";
      for (const auto &entry : entries)
        if (entry.directory && (Equals(entry.path.native(), L"用户参数")
          || StartsWith(entry.path.native(), L"用户参数\\")))
          extra.push_back({labels.front() / entry.path, entry.index, true, false});
    }
    entries.insert(entries.end(), extra.begin(), extra.end());
  }
  const int files = InstallFiles(root, staging, entries, resetUserDirectory);
  const auto migration = full ? std::wstring{} : MigrateLegacySlots(root, staging.path);
  return (full ? L"全新安装完成" : L"覆盖升级完成")
    + L"\n\n写入 "s + std::to_wstring(files) + L" 个文件到\n" + root.native() + migration
    + (resetUserDirectory.empty() ? L"" : L"\n已重置单窗口用户参数。");
}

bool Quiet()
{
  int argc = 0;
  LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv)
    return false;
  bool quiet = false;
  for (int i = 1; i < argc; i++)
    quiet |= Equals(argv[i], L"/quiet");
  LocalFree(argv);
  return quiet;
}

std::wstring Describe(const Error &error)
{
  if (!error.code)
    return error.text;
  return error.text + L"\nWindows 错误代码 " + std::to_wstring(error.code);
}

void ReportFailure(const fs::path &dir, const std::wstring &message, bool quiet)
{
  if (!quiet)
  {
    MessageBoxW(nullptr, message.c_str(), L"安装失败", MB_OK | MB_ICONERROR);
    return;
  }
  OutputDebugStringW(message.c_str());
  if (dir.empty())
    return;
  const int count = WideCharToMultiByte(CP_UTF8, 0, message.c_str(), -1, nullptr, 0, nullptr, nullptr);
  if (count <= 0)
    return;
  std::string text(count, '\0');
  if (!WideCharToMultiByte(CP_UTF8, 0, message.c_str(), -1, text.data(), count, nullptr, nullptr))
    return;
  text.pop_back();
  text += "\r\n";

  const Handle log(CreateFileW((dir / L"安装错误.log").c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  BY_HANDLE_FILE_INFORMATION info = {};
  if (!log || !GetFileInformationByHandle(log.get(), &info)
    || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
    return;
  DWORD written = 0;
  WriteFile(log.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
  const bool quiet = Quiet();
  fs::path root;
  try
  {
    const fs::path package = ModulePath();
    root = package.parent_path();
    const auto summary = Install(package);
    if (!quiet)
      MessageBoxW(nullptr, summary.c_str(), L"安装完成", MB_OK | MB_ICONINFORMATION);
    return 0;
  }
  catch (const Error &error)
  {
    ReportFailure(root, Describe(error), quiet);
  }
  catch (const fs::filesystem_error &error)
  {
    ReportFailure(root, Describe({L"处理安装文件失败 " + error.path1().native(),
      static_cast<DWORD>(error.code().value())}), quiet);
  }
  catch (const std::exception &)
  {
    ReportFailure(root, L"安装失败，无法处理安装包的数据。", quiet);
  }
  return 1;
}
