/*【P139r】骏卡日氪充值调度：由 轨道执行器.cpp 抽出，执行器与独立程序共用。*/
#include <direct.h>
#include "junka_charge.h"

/*【P139r】平台层：只依赖 Win32，不引 track.h/EasyX，好让独立程序也能编。*/
static char g_junkaRoot[junkaMaxPath]; // exe 目录，带尾部反斜杠

void JunkaSetRoot(const char *dirWithSlash)
{
  if (dirWithSlash == nullptr || dirWithSlash[0] == 0)
  {
    g_junkaRoot[0] = 0;
    return;
  }
  strcpy_s(g_junkaRoot, dirWithSlash);
}

void JunkaEnsureRoot()
{
  if (g_junkaRoot[0] != 0)
    return;
  char modulePath[junkaMaxPath] = {};
  GetModuleFileNameA(nullptr, modulePath, junkaMaxPath);
  for (int i = (int)strlen(modulePath) - 1; i >= 0; i--)
    if (modulePath[i] == '\\' || modulePath[i] == '/')
    {
      modulePath[i + 1] = 0;
      break;
    }
  strcpy_s(g_junkaRoot, modulePath);
}

const char *JunkaRoot()
{
  JunkaEnsureRoot();
  return g_junkaRoot;
}

bool JunkaExists(const char *path)
{
  return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

bool JunkaIsAbsolutePath(const char *path)
{
  if (path == nullptr || path[0] == 0)
    return false;
  if (path[0] == '\\' && path[1] == '\\')
    return true;
  bool isLetter = (path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z');
  return isLetter && path[1] == ':';
}

void JunkaReadPath(const char *rel, char(&out)[junkaMaxPath])
{
  JunkaPublicPath(rel, out); // 独立程序没有「标签目录」，读路径就是公共路径
}

static void JunkaEnsureDirForFile(const char *filePath)
{
  char dir[junkaMaxPath] = {};
  strcpy_s(dir, filePath);
  for (int i = (int)strlen(dir) - 1; i >= 0; i--)
    if (dir[i] == '\\' || dir[i] == '/')
    {
      dir[i] = 0;
      break;
    }
  if (dir[0] == 0)
    return;
  for (int i = 1; dir[i] != 0; i++)
    if (dir[i] == '\\' || dir[i] == '/')
    {
      dir[i] = 0;
      _mkdir(dir);
      dir[i] = '\\';
    }
  _mkdir(dir);
}

static int JunkaExecute(const char *exePath, bool hide = false, bool wait = false)
{
  STARTUPINFOA si = {};
  PROCESS_INFORMATION pi = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = hide ? SW_HIDE : SW_SHOWNORMAL;
  char command[2048] = {};
  strcpy_s(command, exePath);
  if (!CreateProcessA(NULL, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    return -1;
  DWORD exitCode = 0;
  if (wait)
  {
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (!GetExitCodeProcess(pi.hProcess, &exitCode))
      exitCode = 0;
  }
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return (int)exitCode;
}


// 全局状态键（名字够长，避免和别的开关混）
const char *junkaStateKey = "JUNKA_DAILY_RECHARGED";

/*【P139】骏卡日氪：卡池 → 台账 → 全局日开关 → junka_pay.exe 扣卡
  卡池：附加程序\文本\骏卡池.txt      A = 卡号,卡密,余额 ; 卡号,卡密,余额
  台账：附加程序\文本\骏卡日氪.txt    账号|池代码|20261105,100*50,3;20261106,10*5,0
  状态：附加程序\文本\全局状态.txt    JUNKA_DAILY_RECHARGED=20261105|0
  金额单位：元；余额：元。同一张卡可能被连续扣多次，所以「今天只充一轮」由全局开关保证。*/
JunkaPool junkaPools[maxJunkaPools];
int junkaPoolNum = 0;
JunkaAccountRow junkaAccounts[maxJunkaAccounts];
int junkaAccountNum = 0;
// 今日日期，8 位：20261105
void JunkaToday(char *out)
{
  SYSTEMTIME st = {};
  GetLocalTime(&st);
  sprintf_s(out, 16, "%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
}

const char *JunkaPoolRel() { return "附加程序\\文本\\骏卡池.txt"; }
const char *JunkaLedgerRel() { return "附加程序\\文本\\骏卡日氪.txt"; }
const char *JunkaStateRel() { return "附加程序\\文本\\全局状态.txt"; }
/*【P139h】骏卡三类文件固定放公共目录（<exe>\附加程序\文本\），不跟个人配置标签走。
   UI 线程写、任务线程读，一旦按标签目录解析就会一半有一半读不到。*/
void JunkaPublicPath(const char *rel, char(&out)[junkaMaxPath])
{
  JunkaEnsureRoot();
  if (JunkaIsAbsolutePath(rel))
  {
    sprintf_s(out, "%s", rel);
    return;
  }
  sprintf_s(out, "%s%s", g_junkaRoot, rel);
}

// 老数据在标签目录里：公共目录还没有时，把它复制过来一次
void JunkaMigrateToPublic(const char *rel)
{
  char pub[junkaMaxPath] = {};
  JunkaPublicPath(rel, pub);
  if (JunkaExists(pub))
    return;
  // 1) 当前线程的标签目录（任务线程里通常就是这个）
  char old[junkaMaxPath] = {};
  JunkaReadPath(rel, old);
  if (strcmp(old, pub) != 0 && JunkaExists(old))
  {
    JunkaEnsureDirForFile(pub);
    CopyFileA(old, pub, FALSE);
    return;
  }
  // 2) 兜底：扫 <exe>\*\ 下的同相对路径，取最近修改的一份
  char pattern[junkaMaxPath] = {};
  sprintf_s(pattern, "%s*", g_junkaRoot);
  WIN32_FIND_DATAA fd = {};
  HANDLE find = FindFirstFileA(pattern, &fd);
  if (find == INVALID_HANDLE_VALUE)
    return;
  char best[junkaMaxPath] = {};
  FILETIME bestTime = {};
  do
  {
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
      continue;
    if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
      continue;
    char candidate[junkaMaxPath] = {};
    sprintf_s(candidate, "%s%s\\%s", g_junkaRoot, fd.cFileName, rel);
    if (!JunkaExists(candidate))
      continue;
    if (best[0] == 0 || CompareFileTime(&fd.ftLastWriteTime, &bestTime) > 0)
    {
      strcpy_s(best, candidate);
      bestTime = fd.ftLastWriteTime;
    }
  } while (FindNextFileA(find, &fd));
  FindClose(find);
  if (best[0] != 0)
  {
    JunkaEnsureDirForFile(pub);
    CopyFileA(best, pub, FALSE);
  }
}

const char *JunkaExeRel() { return "附加程序\\工具\\junka_pay.exe"; }


// 追加字符串（带余量检查）
void JunkaAppend(char *dst, int size, const char *src)
{
  size_t used = strlen(dst);
  if (used + 1 >= (size_t)size)
    return;
  strncat_s(dst, size, src, size - used - 1);
}

// 去掉首尾空白
void JunkaTrim(char *text)
{
  char *start = text;
  while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
    start++;
  if (start != text)
    memmove(text, start, strlen(start) + 1);
  char *end = text + strlen(text);
  while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
    *--end = 0;
}

// 读全局状态：key=value
bool JunkaReadState(const char *key, char *value, int size)
{
  char path[junkaMaxPath] = {};
  JunkaMigrateToPublic(JunkaStateRel());
  JunkaPublicPath(JunkaStateRel(), path);
  FILE *file = nullptr;
  if (fopen_s(&file, path, "r") != 0 || file == nullptr)
    return false;
  char line[512] = {};
  bool found = false;
  while (fgets(line, sizeof(line), file))
  {
    char probe[512] = {};
    strcpy_s(probe, line);
    char *eq = strchr(probe, '=');
    if (eq == nullptr)
      continue;
    *eq = 0;
    JunkaTrim(probe);
    if (strcmp(probe, key) != 0)
      continue;
    char *v = eq + 1;
    JunkaTrim(v);
    strcpy_s(value, size, v);
    found = true;
    break;
  }
  fclose(file);
  return found;
}

// 写全局状态：保留其它键，只改这一个
void JunkaWriteState(const char *key, const char *value)
{
  char path[junkaMaxPath] = {};
  JunkaPublicPath(JunkaStateRel(), path);
  char all[8192] = {};
  FILE *file = nullptr;
  if (fopen_s(&file, path, "r") == 0 && file != nullptr)
  {
    size_t n = fread(all, 1, sizeof(all) - 1, file);
    all[n] = 0;
    fclose(file);
  }
  char out[8192] = {};
  char *p = all;
  bool replaced = false;
  while (*p != 0)
  {
    char *nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p + 1) : strlen(p);
    char line[512] = {};
    size_t copy = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
    memcpy(line, p, copy);
    line[copy] = 0;
    char probe[512] = {};
    strcpy_s(probe, line);
    char *eq = strchr(probe, '=');
    bool isKey = false;
    if (eq != nullptr)
    {
      *eq = 0;
      JunkaTrim(probe);
      isKey = strcmp(probe, key) == 0;
    }
    if (isKey)
    {
      sprintf_s(line, sizeof(line), "%s=%s\r\n", key, value);
      replaced = true;
    }
    JunkaAppend(out, sizeof(out), line);
    p += len;
  }
  if (!replaced)
  {
    char line[512] = {};
    sprintf_s(line, sizeof(line), "%s=%s\r\n", key, value);
    JunkaAppend(out, sizeof(out), line);
  }
  if (fopen_s(&file, path, "wb") != 0 || file == nullptr)
    return;
  fwrite(out, 1, strlen(out), file);
  fclose(file);
}

// 备份文件（xxx.txt → xxx.txt.bak）
void JunkaBackup(const char *path)
{
  if (!JunkaExists(path))
    return;
  char bak[junkaMaxPath] = {};
  sprintf_s(bak, "%s.bak", path);
  CopyFileA(path, bak, FALSE);
}

// 判定今天这一轮是否已经被别的窗口抢走
bool JunkaClaimDailyOnce()
{
  char today[16] = {};
  JunkaToday(today);
  char value[128] = {};
  bool has = JunkaReadState(junkaStateKey, value, sizeof(value));
  char expect[64] = {};
  sprintf_s(expect, "%s|1", today);
  if (has && strcmp(value, expect) == 0)
    return false; // 已经充过
  JunkaWriteState(junkaStateKey, expect); // 抢写，后面的窗口读到 1 就不再碰卡
  return true;
}

// 找今天这条记录在 history 里的区间：[start, end)
bool JunkaTodaySegment(const char *history, const char *today, int *start, int *end)
{
  /*【P140】today 为空串时 strlen 是 0，strncmp 恒相等，
    会把第 0 段误判成「今天这一段」。*/
  if (today == nullptr || today[0] == 0)
    return false;
  int pos = 0;
  int length = (int)strlen(history);
  while (pos < length)
  {
    int segEnd = pos;
    while (segEnd < length && history[segEnd] != ';')
      segEnd++;
    if (strncmp(history + pos, today, strlen(today)) == 0)
    {
      *start = pos;
      *end = segEnd;
      return true;
    }
    pos = segEnd + 1;
  }
  return false;
}

// 解析指定日期那一段：20261105,100*50,3
void JunkaParseDate(JunkaAccountRow &row, const char *date)
{
  row.hasToday = false;
  row.amount = 0;
  row.times = 0;
  row.progress = 0;
  int start = 0, end = 0;
  if (!JunkaTodaySegment(row.history, date, &start, &end))
    return;
  char seg[512] = {};
  int length = end - start;
  if (length <= 0 || length >= (int)sizeof(seg))
    return;
  memcpy(seg, row.history + start, length);
  seg[length] = 0;
  char *comma = strchr(seg, ',');
  if (comma == nullptr)
    return;
  char *plan = comma + 1;
  int amount = 0, times = 0, progress = 0;
  if (sscanf_s(plan, "%d*%d,%d", &amount, &times, &progress) < 2)
    return;
  row.hasToday = true;
  row.amount = amount;
  row.times = times;
  row.progress = progress;
}

// 把指定日期那一段写回 history（没有就追加）
void JunkaStoreDate(JunkaAccountRow &row, const char *date)
{
  char seg[256] = {};
  sprintf_s(seg, "%s,%d*%d,%d", date, row.amount, row.times, row.progress);
  int start = 0, end = 0;
  if (!JunkaTodaySegment(row.history, date, &start, &end))
  {
    /*【P140】旧版本重复追加留下过连续分号，历史里会出现空段（;;;）。
      追加前先把末尾的 ';' 全清掉，再补一个，保证段与段之间只有一个分号。*/
    int tailLen = (int)strlen(row.history);
    while (tailLen > 0 && row.history[tailLen - 1] == ';')
      row.history[--tailLen] = 0;
    if (row.history[0] != 0)
      JunkaAppend(row.history, sizeof(row.history), ";");
    JunkaAppend(row.history, sizeof(row.history), seg);
    return;
  }
  char head[maxJunkaHistory] = {};
  char tail[maxJunkaHistory] = {};
  memcpy(head, row.history, start);
  head[start] = 0;
  strcpy_s(tail, row.history + end);
  char merged[maxJunkaHistory] = {};
  sprintf_s(merged, "%s%s%s", head, seg, tail);
  strcpy_s(row.history, merged);
}

// 把 src 的整段历史并进 dst：同一天以 preferDate 这条为准，其它日期只补缺
void JunkaMergeHistory(JunkaAccountRow &dst, const JunkaAccountRow &src, const char *preferDate)
{
  int pos = 0;
  int length = (int)strlen(src.history);
  while (pos < length)
  {
    int segEnd = pos;
    while (segEnd < length && src.history[segEnd] != ';')
      segEnd++;
    char seg[512] = {};
    int count = segEnd - pos;
    if (count > 0 && count < (int)sizeof(seg))
    {
      memcpy(seg, src.history + pos, count);
      seg[count] = 0;
      const char *comma = strchr(seg, ',');
      if (comma != nullptr)
      {
        char date[16] = {};
        int dateLen = (int)(comma - seg);
        if (dateLen > 0 && dateLen < (int)sizeof(date))
        {
          memcpy(date, seg, dateLen);
          date[dateLen] = 0;
          int start = 0, end = 0;
          bool exists = JunkaTodaySegment(dst.history, date, &start, &end);
          if (!exists || (preferDate != nullptr && strcmp(date, preferDate) == 0))
          {
            JunkaAccountRow temp = {};
            strcpy_s(temp.history, seg);
            JunkaParseDate(temp, date);
            if (temp.hasToday)
            {
              dst.amount = temp.amount;
              dst.times = temp.times;
              dst.progress = temp.progress;
              JunkaStoreDate(dst, date);
            }
          }
        }
      }
    }
    pos = segEnd + 1;
  }
}

// 今天这一段的读写（执行期用）
void JunkaParseToday(JunkaAccountRow &row)
{
  char today[16] = {};
  JunkaToday(today);
  JunkaParseDate(row, today);
}

void JunkaStoreToday(JunkaAccountRow &row)
{
  char today[16] = {};
  JunkaToday(today);
  JunkaStoreDate(row, today);
}

// 从卡池文件读全部池子
void JunkaLoadPools()
{
  junkaPoolNum = 0;
  char path[junkaMaxPath] = {};
  JunkaMigrateToPublic(JunkaPoolRel());
  JunkaPublicPath(JunkaPoolRel(), path);
  FILE *file = nullptr;
  if (fopen_s(&file, path, "r") != 0 || file == nullptr)
    return;
  char line[maxJunkaHistory] = {};
  while (fgets(line, sizeof(line), file) && junkaPoolNum < maxJunkaPools)
  {
    char raw[maxJunkaHistory] = {};
    strcpy_s(raw, line);
    JunkaTrim(raw);
    if (raw[0] == 0 || raw[0] == '#' || raw[0] == ';')
      continue;
    char *eq = strchr(raw, '=');
    if (eq == nullptr)
      continue;
    *eq = 0;
    char code[16] = {};
    strcpy_s(code, raw);
    JunkaTrim(code);
    if (code[0] == 0)
      continue;
    JunkaPool &pool = junkaPools[junkaPoolNum];
    memset(&pool, 0, sizeof(pool));
    strcpy_s(pool.code, code);
    char *item = eq + 1;
    while (*item != 0 && pool.cardNum < maxJunkaCards)
    {
      char *semi = strchr(item, ';');
      char piece[512] = {};
      size_t len = semi ? (size_t)(semi - item) : strlen(item);
      if (len < sizeof(piece))
      {
        memcpy(piece, item, len);
        piece[len] = 0;
        JunkaTrim(piece);
      }
      if (piece[0] != 0)
      {
        char *p1 = strchr(piece, ',');
        if (p1 != nullptr)
        {
          *p1 = 0;
          char *p2 = strchr(p1 + 1, ',');
          JunkaCard &card = pool.cards[pool.cardNum];
          memset(&card, 0, sizeof(card));
          strcpy_s(card.number, piece);
          JunkaTrim(card.number);
          if (p2 != nullptr)
          {
            *p2 = 0;
            strcpy_s(card.password, p1 + 1);
            JunkaTrim(card.password);
            card.balance = atoi(p2 + 1);
          }
          else
          {
            strcpy_s(card.password, p1 + 1);
            JunkaTrim(card.password);
            card.balance = 100;
          }
          if (card.number[0] != 0)
            pool.cardNum++;
        }
      }
      if (semi == nullptr)
        break;
      item = semi + 1;
    }
    junkaPoolNum++;
  }
  fclose(file);
}

// 写回卡池文件
void JunkaSavePools()
{
  char path[junkaMaxPath] = {};
  JunkaPublicPath(JunkaPoolRel(), path);
  JunkaBackup(path);
  FILE *file = nullptr;
  if (fopen_s(&file, path, "wb") != 0 || file == nullptr)
    return;
  for (int i = 0; i < junkaPoolNum; i++)
  {
    fprintf(file, "%s =", junkaPools[i].code);
    for (int c = 0; c < junkaPools[i].cardNum; c++)
      fprintf(file, "%s%s,%s,%d", c == 0 ? " " : " ; ", junkaPools[i].cards[c].number,
        junkaPools[i].cards[c].password, junkaPools[i].cards[c].balance);
    fprintf(file, "\r\n");
  }
  fclose(file);
}

// 从台账文件读全部账号
void JunkaLoadAccounts()
{
  junkaAccountNum = 0;
  char path[junkaMaxPath] = {};
  JunkaMigrateToPublic(JunkaLedgerRel());
  JunkaPublicPath(JunkaLedgerRel(), path);
  FILE *file = nullptr;
  if (fopen_s(&file, path, "r") != 0 || file == nullptr)
    return;
  char line[maxJunkaHistory + 256] = {};
  while (fgets(line, sizeof(line), file) && junkaAccountNum < maxJunkaAccounts)
  {
    JunkaTrim(line);
    if (line[0] == 0 || line[0] == '#' || line[0] == ';')
      continue;
    char *p1 = strchr(line, '|');
    if (p1 == nullptr)
      continue;
    *p1 = 0;
    char *p2 = strchr(p1 + 1, '|');
    JunkaAccountRow &row = junkaAccounts[junkaAccountNum];
    memset(&row, 0, sizeof(row));
    strcpy_s(row.account, line);
    JunkaTrim(row.account);
    if (p2 == nullptr)
    {
      strcpy_s(row.pool, p1 + 1);
      JunkaTrim(row.pool);
    }
    else
    {
      *p2 = 0;
      strcpy_s(row.pool, p1 + 1);
      JunkaTrim(row.pool);
      strcpy_s(row.history, p2 + 1);
      JunkaTrim(row.history);
    }
    if (row.account[0] == 0)
      continue;
    // 记下最后一段的日期，列表按它显示（不要用今天的日期去套历史）
    JunkaToday(row.date);
    char *lastSeg = strrchr(row.history, ';');
    lastSeg = (lastSeg == nullptr) ? row.history : lastSeg + 1;
    if (strlen(lastSeg) >= 9 && lastSeg[8] == ',')
    {
      char dateBuf[16] = {};
      memcpy(dateBuf, lastSeg, 8);
      dateBuf[8] = 0;
      bool digits = true;
      for (int d = 0; d < 8; d++)
        if (dateBuf[d] < '0' || dateBuf[d] > '9')
          digits = false;
      if (digits)
        strcpy_s(row.date, dateBuf);
    }
    JunkaParseDate(row, row.date);
    /*【P140】上面按「最后一段」解析只用来给列表显示日期（row.date）。
      充值和进度必须看今天那一段：用户习惯提前录未来日期，
      最后一段往往是未来那天的额度，照它去充会把今天的额度顶掉。
      2026-11-09 设的 30 元被充成 10 元，就是这里读错了段。*/
    JunkaParseToday(row);
    junkaAccountNum++;
  }
  fclose(file);
}

// 写回台账文件
// 落盘前 trim：历史段是拼出来的，末尾带 \r 会写出 \r\r\n
void JunkaSaveAccountLine(FILE *file, const JunkaAccountRow &row)
{
  char account[64] = {}, pool[16] = {}, history[maxJunkaHistory] = {};
  strcpy_s(account, row.account);
  strcpy_s(pool, row.pool);
  strcpy_s(history, row.history);
  JunkaTrim(account);
  JunkaTrim(pool);
  JunkaTrim(history);
  fprintf(file, "%s|%s|%s\r\n", account, pool, history);

}

void JunkaSaveAccounts()
{
  char path[junkaMaxPath] = {};
  JunkaPublicPath(JunkaLedgerRel(), path);
  JunkaBackup(path);
  FILE *file = nullptr;
  if (fopen_s(&file, path, "wb") != 0 || file == nullptr)
    return;
  for (int i = 0; i < junkaAccountNum; i++)
    JunkaSaveAccountLine(file, junkaAccounts[i]);
  fclose(file);
}

// 按代码找池子，找不到返回 nullptr
JunkaPool *JunkaFindPool(const char *code)
{
  for (int i = 0; i < junkaPoolNum; i++)
    if (strcmp(junkaPools[i].code, code) == 0)
      return &junkaPools[i];
  return nullptr;
}

// UTF-8 → 本程序使用的 ANSI（GBK），junka 的输出是 UTF-8
void JunkaUtf8ToAnsi(const char *src, char *dst, int size)
{
  wchar_t wide[1024] = {};
  int n = MultiByteToWideChar(CP_UTF8, 0, src, -1, wide, 1024);
  if (n <= 0)
  {
    strcpy_s(dst, size, src);
    return;
  }
  WideCharToMultiByte(CP_ACP, 0, wide, -1, dst, size, nullptr, nullptr);
}

// 从 junka_pay.exe 的 --out JSON 里抠 reason 字段
void JunkaReadReason(const char *path, char *reason, int size)
{
  reason[0] = 0;
  FILE *file = nullptr;
  if (fopen_s(&file, path, "r") != 0 || file == nullptr)
    return;
  char text[4096] = {};
  size_t n = fread(text, 1, sizeof(text) - 1, file);
  text[n] = 0;
  fclose(file);
  char *p = strstr(text, "\"reason\"");
  if (p == nullptr)
    return;
  p = strchr(p, ':');
  if (p == nullptr)
    return;
  p = strchr(p, '"');
  if (p == nullptr)
    return;
  p++;
  char *end = strchr(p, '"');
  if (end == nullptr)
    return;
  size_t len = (size_t)(end - p);
  if (len >= (size_t)size)
    len = size - 1;
  char utf8[512] = {};
  size_t copy = len < sizeof(utf8) - 1 ? len : sizeof(utf8) - 1;
  memcpy(utf8, p, copy);
  utf8[copy] = 0;
  JunkaUtf8ToAnsi(utf8, reason, size);
}

// 调一次 junka_pay.exe：返回原始退出码（0 成功 1 被拒 2 参数 3 网络 4 未确认 -1 启动失败）
int JunkaRunOnce(const char *account, const char *cardNo, const char *cardPwd, int amount, char *reason, int reasonSize)
{
  char exePath[junkaMaxPath] = {};
  JunkaReadPath(JunkaExeRel(), exePath);
  if (!JunkaExists(exePath))
  {
    sprintf_s(reason, reasonSize, "找不到 %s", JunkaExeRel());
    return -2;
  }
  char outPath[junkaMaxPath] = {};
  JunkaEnsureRoot(); // junka 的 --out 用 exe 目录的绝对路径
  sprintf_s(outPath, "%sjunka_last.json", g_junkaRoot);
  char command[junkaMaxPath * 3] = {};
  sprintf_s(command, "\"%s\" \"%s|%s|%s|%d|1\" --out \"%s\"", exePath, account, cardNo, cardPwd, amount, outPath);
  int code = JunkaExecute(command, true, true);
  JunkaReadReason(outPath, reason, reasonSize);
  if (reason[0] == 0)
    sprintf_s(reason, reasonSize, "退出码 %d", code);
  return code;
}

// 挑卡充值：成功扣余额并推进进度；返回 0 成功 1 没有可用卡 3 网络 4 未确认
int JunkaChargeOne(JunkaAccountRow &row, char *reason, int reasonSize)
{
  JunkaPool *pool = JunkaFindPool(row.pool);
  if (pool == nullptr)
  {
    sprintf_s(reason, reasonSize, "台账里的池代码「%s」在卡池文件里不存在", row.pool);
    return 1;
  }
  int need = row.amount;
  int tried = 0;
  for (int i = 0; i < pool->cardNum && tried < 3; i++)
  {
    JunkaCard &card = pool->cards[i];
    if (card.balance <= 0) // 面值为 0 的卡直接跳过
      continue;
    if (card.balance < need) // 余额不够这一笔也跳过
      continue;
    tried++;
    int code = JunkaRunOnce(row.account, card.number, card.password, need, reason, reasonSize);
    if (code == 0)
    {
      card.balance -= need;
      row.progress++;
      JunkaStoreToday(row);
      JunkaSavePools();
      JunkaSaveAccounts();
      return 0;
    }
    if (code == 3 || code == 4)
      return code; // 网络/结果不明：立刻停，不写文件
    // 0/1/2 之外（含 -1、-2）继续换卡
  }
  if (tried == 0)
    sprintf_s(reason, reasonSize, "池「%s」里没有可用骏卡（余额不足或为 0）", row.pool);
  return 1;
}

// 【P139d】手动充值：把台账里今天还没充完的账号全部充掉，不领取
void JunkaChargeLedgerNow(char *message, int messageSize)
{
  JunkaLoadPools();
  JunkaLoadAccounts();
  if (junkaAccountNum == 0)
  {
    sprintf_s(message, messageSize, "台账是空的，先在左边加账号。");
    return;
  }
  if (junkaPoolNum == 0)
  {
    sprintf_s(message, messageSize, "卡池是空的，先加卡池和骏卡。");
    return;
  }
  int done = 0;
  int failed = 0;
  int stopCode = 0;
  char lastReason[256] = {};
  for (int i = 0; i < junkaAccountNum; i++)
  {
    JunkaAccountRow &row = junkaAccounts[i];
    if (!row.hasToday || row.times <= 0 || row.amount <= 0)
      continue;
    int attempts = 0;
    while (row.progress < row.times && attempts < 200)
    {
      attempts++;
      char reason[256] = {};
      int code = JunkaChargeOne(row, reason, sizeof(reason));
      if (code == 0)
      {
        done++;
        continue;
      }
      failed++;
      strcpy_s(lastReason, reason);
      if (code == 3 || code == 4)
        stopCode = code;
      break;
    }
    if (stopCode != 0)
      break;
  }
  // 人工已经充过，把今天标记成「已充值」，让轨道任务只走领取
  char today[16] = {};
  JunkaToday(today);
  char value[64] = {};
  sprintf_s(value, "%s|1", today);
  JunkaWriteState(junkaStateKey, value);
  if (stopCode != 0)
    sprintf_s(message, messageSize, "手动充值中断（%s）：成功 %d 笔，失败 %d 笔。今天已标记为已充值。", lastReason, done, failed);
  else if (failed > 0)
    sprintf_s(message, messageSize, "手动充值：成功 %d 笔，失败 %d 笔（%s）。今天已标记为已充值。", done, failed, lastReason);
  else
    sprintf_s(message, messageSize, "手动充值完成：成功 %d 笔。今天已标记为已充值，轨道任务只领取。", done);
}
