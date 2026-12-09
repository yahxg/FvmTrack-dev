// Legacy custom slot migration. Included after the installer's file helpers.

struct SlotMigration
{
  size_t moved = 0;
  std::vector<std::wstring> issues;
};

bool IsSlotDirectory(DWORD attributes)
{
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)
    && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool IsSlotFile(DWORD attributes)
{
  return attributes != INVALID_FILE_ATTRIBUTES
    && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

std::wstring DecodeSlotText(std::string_view bytes)
{
  const bool utf8 = bytes.size() >= 3 && bytes.substr(0, 3) == "\xef\xbb\xbf";
  if (utf8)
    bytes.remove_prefix(3);
  if (bytes.empty())
    return {};
  const int length = static_cast<int>(bytes.size());
  UINT encoding = CP_UTF8;
  int count = MultiByteToWideChar(encoding, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
  if (!count && !utf8)
  {
    encoding = 936;
    count = MultiByteToWideChar(encoding, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
  }
  if (!count)
    Fail(L"旧卡槽归属文件编码无法读取");
  std::wstring text(count, L'\0');
  if (!MultiByteToWideChar(encoding, MB_ERR_INVALID_CHARS, bytes.data(), length, text.data(), count))
    Fail(L"旧卡槽归属文件编码无法读取");
  return text;
}

std::wstring ReadSlotText(const fs::path &path)
{
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  const auto length = file.tellg();
  if (length < 0 || length >= 65536)
    Fail(L"旧卡槽归属文件无法完整读取 " + path.filename().native());
  std::string bytes(static_cast<size_t>(length), '\0');
  file.seekg(0);
  if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
    Fail(L"旧卡槽归属文件无法完整读取 " + path.filename().native());
  return DecodeSlotText(bytes);
}

std::wstring_view TrimSlotField(std::wstring_view text)
{
  const auto first = text.find_first_not_of(L" \t\r");
  if (first == std::wstring_view::npos)
    return {};
  return text.substr(first, text.find_last_not_of(L" \t\r") - first + 1);
}

bool ReadSlotNumber(std::wstring_view field, unsigned &value)
{
  field = TrimSlotField(field);
  if (field.empty() || field.size() > 2)
    return false;
  value = 0;
  for (const wchar_t c : field)
  {
    if (c < L'0' || c > L'9')
      return false;
    value = value * 10 + static_cast<unsigned>(c - L'0');
  }
  return true;
}

std::string LegacySlotSortKey(const std::wstring &name)
{
  BOOL substituted = FALSE;
  const int count = WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, name.data(),
    static_cast<int>(name.size()), nullptr, 0, nullptr, &substituted);
  if (count <= 0 || substituted || count >= 64)
    Fail(L"旧标签名称无法按旧版编码排序 " + name);
  std::string key(count, '\0');
  if (!WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, name.data(), static_cast<int>(name.size()),
    key.data(), count, nullptr, &substituted) || substituted)
    Fail(L"旧标签名称无法按旧版编码排序 " + name);
  return key;
}

std::vector<fs::path> LegacySlotFolders(const fs::path &root)
{
  std::vector<fs::path> folders;
  for (int i = 1; i <= 16; ++i)
  {
    const fs::path name = std::to_wstring(i);
    const DWORD attributes = Attributes(root / name);
    if (attributes == INVALID_FILE_ATTRIBUTES)
      continue;
    if (!IsSlotDirectory(attributes))
      Fail(L"旧标签目录无效，无法确认卡槽归属 " + name.native());
    folders.push_back(name);
  }
  std::vector<std::pair<std::string, fs::path>> named;
  for (const auto &item : fs::directory_iterator(root))
  {
    const fs::path name = item.path().filename();
    const auto &text = name.native();
    if (text.empty() || text.front() == L'.'
      || std::all_of(text.begin(), text.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
      continue;
    const DWORD attributes = Attributes(item.path());
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || attributes == INVALID_FILE_ATTRIBUTES)
      continue;
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
    {
      if (Attributes(item.path() / L"用户参数") != INVALID_FILE_ATTRIBUTES)
        Fail(L"旧标签包含重解析目录，无法确认卡槽归属 " + text);
      continue;
    }
    const DWORD parameters = Attributes(item.path() / L"用户参数");
    if (parameters == INVALID_FILE_ATTRIBUTES)
      continue;
    if (!IsSlotDirectory(parameters))
      Fail(L"旧标签的用户参数目录无效 " + text);
    named.emplace_back(LegacySlotSortKey(text), name);
  }
  if (folders.size() + named.size() > 16)
    Fail(L"旧标签多于 16 个，无法确认卡槽归属顺序");
  std::sort(named.begin(), named.end(),
    [](const auto &a, const auto &b) { return a.first < b.first; });
  for (const auto &label : named)
    folders.push_back(label.second);
  return folders;
}

// Some older builds retained explicit display label names in addition to the
// directory scan. A contradictory, still-present name is evidence of reordering.
std::set<unsigned> AmbiguousSlotLabels(const fs::path &root, const std::vector<fs::path> &folders)
{
  const fs::path path = root / L"用户参数" / L"列表名称.txt";
  const DWORD attributes = Attributes(path);
  if (attributes == INVALID_FILE_ATTRIBUTES)
    return {};
  if (!IsSlotFile(attributes))
    Fail(L"旧标签名称文件不是普通文件，无法确认卡槽归属");
  std::wistringstream lines(ReadSlotText(path));
  std::wstring line;
  std::set<unsigned> ambiguous;
  while (std::getline(lines, line))
  {
    const auto equal = line.find(L'=');
    if (equal == std::wstring::npos)
      continue;
    unsigned declared = 0;
    if (!ReadSlotNumber(std::wstring_view(line).substr(0, equal), declared)
      || declared == 0 || declared > 16)
      continue;
    const auto name = TrimSlotField(std::wstring_view(line).substr(equal + 1));
    for (size_t i = 0; i < folders.size(); ++i)
      if (declared != i + 1 && Equals(name, folders[i].native()))
      {
        ambiguous.insert(declared);
        ambiguous.insert(static_cast<unsigned>(i + 1));
        break;
      }
  }
  return ambiguous;
}

struct SlotOwner
{
  std::set<unsigned> labels;
  bool valid = true;
  bool matched = false;
};

std::map<std::wstring, SlotOwner, CaseInsensitiveLess> ReadSlotOwners(const std::wstring &text,
  size_t folderCount, SlotMigration &result)
{
  std::map<std::wstring, SlotOwner, CaseInsensitiveLess> owners;
  std::wistringstream lines(text);
  std::wstring line;
  size_t row = 0;
  while (std::getline(lines, line))
  {
    ++row;
    const auto content = TrimSlotField(line);
    if (content.empty())
      continue;
    const auto tab = content.find(L'\t');
    const auto name = TrimSlotField(content.substr(0, tab));
    SlotOwner owner;
    owner.valid = !name.empty() && tab != std::wstring_view::npos
      && std::none_of(name.begin(), name.end(), [](wchar_t c) { return c < 32; });
    if (owner.valid)
    {
      std::wstring_view values = content.substr(tab + 1);
      while (true)
      {
        const auto comma = values.find(L',');
        unsigned value = 0;
        if (!ReadSlotNumber(values.substr(0, comma), value) || value > folderCount)
        {
          owner.valid = false;
          break;
        }
        owner.labels.insert(value);
        if (comma == std::wstring_view::npos)
          break;
        values.remove_prefix(comma + 1);
      }
    }
    if (!name.empty() && std::none_of(name.begin(), name.end(), [](wchar_t c) { return c < 32; }))
    {
      const auto [position, inserted] = owners.emplace(std::wstring(name), owner);
      if (!inserted)
        position->second.valid = owner.valid = false;
    }
    if (!owner.valid)
      result.issues.push_back(L"归属记录第 " + std::to_wstring(row) + L" 行格式或编号无效，保留原始记录");
  }
  return owners;
}

std::wstring SlotBase(const std::wstring &stem)
{
  const auto separator = stem.rfind(L'_');
  if (separator == std::wstring::npos || separator == 0)
    return stem;
  auto suffix = std::wstring_view(stem).substr(separator + 1);
  if (!suffix.empty() && suffix.front() == L'-')
    suffix.remove_prefix(1);
  unsigned priority = 0;
  return ReadSlotNumber(suffix, priority) && priority <= 9 ? stem.substr(0, separator) : stem;
}

bool SameSlotImage(const fs::path &a, const fs::path &b)
{
  std::ifstream left(a, std::ios::binary | std::ios::ate);
  std::ifstream right(b, std::ios::binary | std::ios::ate);
  if (!left || !right || left.tellg() != right.tellg())
    return false;
  left.seekg(0);
  right.seekg(0);
  char bytesA[8192], bytesB[8192];
  do
  {
    left.read(bytesA, sizeof(bytesA));
    right.read(bytesB, sizeof(bytesB));
    if (left.bad() || right.bad() || left.gcount() != right.gcount()
      || !std::equal(bytesA, bytesA + left.gcount(), bytesB))
      return false;
  } while (left.gcount() != 0);
  return left.eof() && right.eof();
}

void CopySlotToLabels(const fs::path &root, const fs::path &image, const fs::path &backup,
  const fs::path &pending, const std::vector<fs::path> &folders, const SlotOwner &owner)
{
  const Handle source(CreateFileW(image.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  BY_HANDLE_FILE_INFORMATION info = {};
  if (!source || !GetFileInformationByHandle(source.get(), &info) || !IsSlotFile(info.dwFileAttributes))
    Fail(L"无法读取公共图片，保留原图");
  const fs::path original = backup / image.filename();
  if (Attributes(original) != INVALID_FILE_ATTRIBUTES)
    Fail(L"已存在同名迁移备份，保留公共图片");
  std::vector<fs::path> targets;
  for (unsigned label : owner.labels)
  {
    const fs::path directory = folders[label - 1] / L"用户参数" / L"自定卡槽";
    EnsureDirectories(root, directory);
    const fs::path target = root / directory / image.filename();
    const DWORD attrs = Attributes(target);
    if (attrs == INVALID_FILE_ATTRIBUTES)
      targets.push_back(target);
    else if (!IsSlotFile(attrs) || !SameSlotImage(image, target))
      Fail(L"目标列表已有不同内容的同名图片 " + folders[label - 1].native());
  }
  for (const auto &target : targets)
  {
    if (!CopyFileW(image.c_str(), pending.c_str(), TRUE))
      Fail(L"无法暂存图片", GetLastError());
    if (!MoveFileExW(pending.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
    {
      const DWORD error = GetLastError();
      DeleteFileW(pending.c_str());
      Fail(L"无法写入目标列表图片", error);
    }
  }
  // 所有目标都已有同一内容后，原图才会离开公共目录。备份始终使用无覆盖移动。
  if (!MoveFileExW(image.c_str(), original.c_str(), MOVEFILE_WRITE_THROUGH))
    Fail(L"无法备份公共图片，保留原图", GetLastError());
}

void MigrateSlots(const fs::path &root, const fs::path &staging, SlotMigration &result)
{
  const fs::path user = root / L"用户参数";
  if (!IsSlotDirectory(Attributes(user)))
    return;
  const fs::path pictures = user / L"自定卡槽";
  if (!IsSlotDirectory(Attributes(pictures)))
    return;
  const fs::path ownership = pictures / L"归属.txt";
  const DWORD ownerAttributes = Attributes(ownership);
  if (ownerAttributes == INVALID_FILE_ATTRIBUTES)
    return;
  if (!IsSlotFile(ownerAttributes))
    Fail(L"旧卡槽归属不是普通文件，保留原始记录");

  const auto folders = LegacySlotFolders(root);
  auto owners = ReadSlotOwners(ReadSlotText(ownership), folders.size(), result);
  const auto ambiguous = AmbiguousSlotLabels(root, folders);
  for (auto &[name, owner] : owners)
    if (owner.valid && !owner.labels.count(0)
      && std::any_of(owner.labels.begin(), owner.labels.end(),
        [&](unsigned label) { return ambiguous.count(label) != 0; }))
    {
      owner.valid = false;
      result.issues.push_back(name + L"：旧标签名称与当前列表顺序冲突，保留原图与归属");
    }
  const fs::path backupName = L".custom-slots-legacy";
  const fs::path backup = root / backupName;
  EnsureDirectories(root, backupName);

  // 将上次已成功移走的图片计为已匹配，重试时不会产生假的缺图错误。
  for (const auto &item : fs::directory_iterator(backup))
  {
    const auto &path = item.path();
    if (!Equals(path.extension().native(), L".png") || !IsSlotFile(Attributes(path)))
      continue;
    auto record = owners.find(path.stem().native());
    if (record == owners.end())
      record = owners.find(SlotBase(path.stem().native()));
    if (record != owners.end())
      record->second.matched = true;
  }

  std::vector<fs::path> images;
  for (const auto &item : fs::directory_iterator(pictures))
    if (Equals(item.path().extension().native(), L".png"))
      images.push_back(item.path());
  for (const auto &image : images)
  {
    auto record = owners.find(image.stem().native());
    if (record == owners.end())
      record = owners.find(SlotBase(image.stem().native()));
    if (record == owners.end())
      continue;
    record->second.matched = true;
    if (!record->second.valid || record->second.labels.count(0))
      continue;
    try
    {
      if (!IsSlotFile(Attributes(image)))
        Fail(L"公共图片不是普通文件");
      CopySlotToLabels(root, image, backup, staging / L"slot.pending", folders, record->second);
      ++result.moved;
    }
    catch (const Error &error)
    {
      result.issues.push_back(image.filename().native() + L"：" + error.text);
    }
  }
  for (const auto &[name, owner] : owners)
    if (owner.valid && !owner.labels.count(0) && !owner.matched)
      result.issues.push_back(name + L"：未找到对应的公共截图，保留归属记录");
  if (result.issues.empty())
  {
    const fs::path oldOwnership = backup / ownership.filename();
    if (!MoveFileExW(ownership.c_str(), oldOwnership.c_str(), MOVEFILE_WRITE_THROUGH))
      result.issues.push_back(L"无法归档旧归属记录，保留原文件");
  }
}

std::wstring MigrateLegacySlots(const fs::path &root, const fs::path &staging)
{
  SlotMigration result;
  try
  {
    MigrateSlots(root, staging, result);
  }
  catch (const Error &error)
  {
    result.issues.push_back(error.text);
  }
  catch (const fs::filesystem_error &)
  {
    result.issues.push_back(L"无法读取旧卡槽记录，未完成的迁移资料已保留");
  }
  if (result.issues.empty())
    return result.moved ? L"\n已迁移旧版专用卡槽图片 " + std::to_wstring(result.moved) + L" 张。" : L"";

  const fs::path log = root / L"自定卡槽迁移.log";
  const HANDLE output = CreateFileW(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
    OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  const Handle file(output);
  BY_HANDLE_FILE_INFORMATION info = {};
  bool written = file && GetFileInformationByHandle(file.get(), &info) && IsSlotFile(info.dwFileAttributes);
  for (const auto &issue : result.issues)
  {
    if (!written)
      break;
    const std::wstring line = issue + L"\r\n";
    const int length = static_cast<int>(line.size());
    const int count = WideCharToMultiByte(CP_UTF8, 0, line.data(), length, nullptr, 0, nullptr, nullptr);
    std::string utf8(count, '\0');
    DWORD bytesWritten = 0;
    written = count > 0
      && WideCharToMultiByte(CP_UTF8, 0, line.data(), length, utf8.data(), count, nullptr, nullptr) == count
      && WriteFile(file.get(), utf8.data(), static_cast<DWORD>(utf8.size()), &bytesWritten, nullptr)
      && bytesWritten == utf8.size();
  }
  return L"\n已迁移旧版专用卡槽图片 " + std::to_wstring(result.moved)
    + (written ? L" 张。未处理的记录已保留，详见自定卡槽迁移.log。" : L" 张。未处理的记录已保留，迁移日志无法写入。");
}
