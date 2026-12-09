/*【P139r】骏卡日氪 · 卡池与台账 配置窗（原样搬自 轨道执行器.cpp 的 P139 实现）*/
#include "junka_config.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

/*【P139】骏卡日氪：右键任务行弹出的配置窗（卡池 + 台账）*/
HWND g_junkaCfgWnd = nullptr;
bool g_junkaCfgStatusError = false; // 5070 那行提示：红=错误，绿=成功
int g_junkaCfgAccountSel = 0;                 // 左列选中的账号
int g_junkaCfgAccountRows[maxJunkaAccounts] = {}; // 每个账号的代表行（同名只留第一行）
int g_junkaCfgAccountCount = 0;
struct JunkaCfgEntryView { int row; char date[16]; };
JunkaCfgEntryView g_junkaCfgEntries[1024] = {};
int g_junkaCfgEntryCount = 0;
bool g_junkaCfgDateBusy = false; // 防止填下拉时回调递归
bool g_junkaCfgAutoClose = false; // 仅自测：开完立刻关
char g_junkaCfgDate[16] = {};      // 台账编辑的目标日期（默认今天，可手改）
void JunkaCfgFillDateCombos();
void JunkaCfgReadDate();
void JunkaCfgFillEntries(int accountSel);

void JunkaCfgFillPools()
{
  HWND list = GetDlgItem(g_junkaCfgWnd, 5001);
  SendMessageA(list, LB_RESETCONTENT, 0, 0);
  HWND combo = GetDlgItem(g_junkaCfgWnd, 5023);
  HWND rowCombo = GetDlgItem(g_junkaCfgWnd, 5041);
  SendMessageA(combo, CB_RESETCONTENT, 0, 0);
  if (rowCombo != nullptr)
    SendMessageA(rowCombo, CB_RESETCONTENT, 0, 0);
  for (int i = 0; i < junkaPoolNum; i++)
  {
    SendMessageA(list, LB_ADDSTRING, 0, (LPARAM)junkaPools[i].code);
    SendMessageA(combo, CB_ADDSTRING, 0, (LPARAM)junkaPools[i].code);
    if (rowCombo != nullptr)
      SendMessageA(rowCombo, CB_ADDSTRING, 0, (LPARAM)junkaPools[i].code);
  }
  if (junkaPoolNum > 0)
    SendMessageA(combo, CB_SETCURSEL, 0, 0);
}

void JunkaCfgFillCards(int poolIndex)
{
  HWND list = GetDlgItem(g_junkaCfgWnd, 5002);
  SendMessageA(list, LB_RESETCONTENT, 0, 0);
  if (poolIndex < 0 || poolIndex >= junkaPoolNum)
    return;
  JunkaPool &pool = junkaPools[poolIndex];
  for (int i = 0; i < pool.cardNum; i++)
  {
    char text[256] = {};
    sprintf_s(text, "%s  余额 %d", pool.cards[i].number, pool.cards[i].balance);
    SendMessageA(list, LB_ADDSTRING, 0, (LPARAM)text);
  }
}

// 把 history 里的日期段全部列出来（升序由调用方保证写入顺序）
int JunkaCountDates(const char *history, char dates[][16], int max)
{
  int count = 0, pos = 0, length = (int)strlen(history);
  while (pos < length && count < max)
  {
    int segEnd = pos;
    while (segEnd < length && history[segEnd] != ';')
      segEnd++;
    if (segEnd - pos >= 8)
    {
      char date[16] = {};
      memcpy(date, history + pos, 8);
      date[8] = 0;
      bool ok = true;
      for (int i = 0; i < 8; i++)
      {
        if (date[i] < '0' || date[i] > '9')
        {
          ok = false;
          break;
        }
      }
      if (ok)
        strcpy_s(dates[count++], 16, date);
    }
    pos = segEnd + 1;
  }
  return count;
}

// 删掉 history 里某一天那一段
void JunkaRemoveDate(JunkaAccountRow &row, const char *date)
{
  int start = 0, end = 0;
  if (!JunkaTodaySegment(row.history, date, &start, &end))
    return;
  char head[maxJunkaHistory] = {};
  char tail[maxJunkaHistory] = {};
  memcpy(head, row.history, start);
  head[start] = 0;
  strcpy_s(tail, row.history + end);
  char merged[maxJunkaHistory] = {};
  sprintf_s(merged, "%s%s", head, tail);
  strcpy_s(row.history, merged);
  if (merged[0] != 0 && merged[strlen(merged) - 1] == ';')
    merged[strlen(merged) - 1] = 0;
  strcpy_s(row.history, merged);
}

// 卡池下拉（只读组合框）按文字选中
void JunkaCfgSetPoolCombo(const char *code)
{
  HWND combo = GetDlgItem(g_junkaCfgWnd, 5041);
  if (combo == nullptr || code == nullptr)
    return;
  int index = (int)SendMessageA(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)code);
  if (index >= 0)
    SendMessageA(combo, CB_SETCURSEL, index, 0);
}

// 把年/月/日三个下拉拨到指定日期（不触发 CBN_SELCHANGE）
void JunkaCfgSetDateCombos(const char *date)
{
  if (date == nullptr || strlen(date) != 8)
    return;
  char part[3][8] = {};
  memcpy(part[0], date, 4);
  memcpy(part[1], date + 4, 2);
  memcpy(part[2], date + 6, 2);
  int ids[3] = { 5056, 5057, 5058 };
  g_junkaCfgDateBusy = true;
  for (int i = 0; i < 3; i++)
  {
    HWND combo = GetDlgItem(g_junkaCfgWnd, ids[i]);
    if (combo == nullptr)
      continue;
    int index = (int)SendMessageA(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)part[i]);
    if (index >= 0)
      SendMessageA(combo, CB_SETCURSEL, index, 0);
  }
  g_junkaCfgDateBusy = false;
  strcpy_s(g_junkaCfgDate, date);
}

void JunkaCfgFillEntries(int accountSel)
{
  HWND detail = GetDlgItem(g_junkaCfgWnd, 5004);
  SendMessageA(detail, LB_RESETCONTENT, 0, 0);
  g_junkaCfgEntryCount = 0;
  if (accountSel < 0 || accountSel >= g_junkaCfgAccountCount)
    return;
  const char *name = junkaAccounts[g_junkaCfgAccountRows[accountSel]].account;
  const char *poolCode = junkaAccounts[g_junkaCfgAccountRows[accountSel]].pool;
  char all[64][16] = {};
  int allNum = 0;
  for (int i = 0; i < junkaAccountNum && allNum < 64; i++)
  {
    if (strcmp(junkaAccounts[i].account, name) != 0)
      continue;
    char dates[64][16] = {};
    int n = JunkaCountDates(junkaAccounts[i].history, dates, 64);
    for (int k = 0; k < n && allNum < 64; k++)
      strcpy_s(all[allNum++], 16, dates[k]);
  }
  // 日期升序
  for (int i = 1; i < allNum; i++)
  {
    char cur[16] = {};
    strcpy_s(cur, all[i]);
    int j = i - 1;
    while (j >= 0 && strcmp(all[j], cur) > 0)
    {
      strcpy_s(all[j + 1], 16, all[j]);
      j--;
    }
    strcpy_s(all[j + 1], 16, cur);
  }
  for (int k = 0; k < allNum; k++)
  {
    int rowIndex = g_junkaCfgAccountRows[accountSel];
    int holder = -1, s0 = 0, e0 = 0;
    for (int i = 0; i < junkaAccountNum; i++)
    {
      if (strcmp(junkaAccounts[i].account, name) != 0)
        continue;
      if (JunkaTodaySegment(junkaAccounts[i].history, all[k], &s0, &e0))
      {
        holder = i;
        break;
      }
    }
    JunkaAccountRow tmp = {};
    if (holder >= 0)
      tmp = junkaAccounts[holder];
    JunkaParseDate(tmp, all[k]);
    char text[256] = {};
    if (tmp.hasToday)
      sprintf_s(text, "%s  %s  %d*%d  进度 %d/%d", all[k], poolCode, tmp.amount, tmp.times, tmp.progress, tmp.times);
    else
      sprintf_s(text, "%s  %s", all[k], poolCode);
    SendMessageA(detail, LB_ADDSTRING, 0, (LPARAM)text);
    g_junkaCfgEntries[g_junkaCfgEntryCount].row = rowIndex;
    strcpy_s(g_junkaCfgEntries[g_junkaCfgEntryCount].date, all[k]);
    g_junkaCfgEntryCount++;
  }
}

void JunkaCfgFillAccounts()
{
  HWND list = GetDlgItem(g_junkaCfgWnd, 5003);
  SendMessageA(list, LB_RESETCONTENT, 0, 0);
  g_junkaCfgAccountCount = 0;
  for (int i = 0; i < junkaAccountNum && g_junkaCfgAccountCount < maxJunkaAccounts; i++)
  {
    bool dup = false;
    for (int k = 0; k < g_junkaCfgAccountCount; k++)
    {
      if (strcmp(junkaAccounts[g_junkaCfgAccountRows[k]].account, junkaAccounts[i].account) == 0)
      {
        dup = true;
        break;
      }
    }
    if (!dup)
      g_junkaCfgAccountRows[g_junkaCfgAccountCount++] = i;
  }
  for (int k = 0; k < g_junkaCfgAccountCount; k++)
  {
    char text[128] = {};
    char dates[64][16] = {};
    int n = 0;
    for (int i = 0; i < junkaAccountNum; i++)
    {
      if (strcmp(junkaAccounts[i].account, junkaAccounts[g_junkaCfgAccountRows[k]].account) == 0)
        n += JunkaCountDates(junkaAccounts[i].history, dates, 64);
    }
    sprintf_s(text, "%s  (%d 条)", junkaAccounts[g_junkaCfgAccountRows[k]].account, n);
    SendMessageA(list, LB_ADDSTRING, 0, (LPARAM)text);
  }
  if (g_junkaCfgAccountSel >= g_junkaCfgAccountCount)
    g_junkaCfgAccountSel = g_junkaCfgAccountCount - 1;
  if (g_junkaCfgAccountSel < 0)
    g_junkaCfgAccountSel = 0;
  if (g_junkaCfgAccountCount > 0)
  {
    SendMessageA(list, LB_SETCURSEL, g_junkaCfgAccountSel, 0);
    SetDlgItemTextA(g_junkaCfgWnd, 5040, junkaAccounts[g_junkaCfgAccountRows[g_junkaCfgAccountSel]].account);
    JunkaCfgSetPoolCombo(junkaAccounts[g_junkaCfgAccountRows[g_junkaCfgAccountSel]].pool);
  }
  JunkaCfgFillEntries(g_junkaCfgAccountSel);
}

int JunkaCfgSelectedPool()
{
  return (int)SendMessageA(GetDlgItem(g_junkaCfgWnd, 5001), LB_GETCURSEL, 0, 0);
}

int JunkaCfgSelectedCard()
{
  return (int)SendMessageA(GetDlgItem(g_junkaCfgWnd, 5002), LB_GETCURSEL, 0, 0);
}

int JunkaCfgSelectedAccount()
{
  int sel = (int)SendMessageA(GetDlgItem(g_junkaCfgWnd, 5003), LB_GETCURSEL, 0, 0);
  if (sel < 0)
    sel = g_junkaCfgAccountSel;
  if (sel < 0 || sel >= g_junkaCfgAccountCount)
    return -1;
  return g_junkaCfgAccountRows[sel];
}

int JunkaCfgSelectedEntry()
{
  int sel = (int)SendMessageA(GetDlgItem(g_junkaCfgWnd, 5004), LB_GETCURSEL, 0, 0);
  if (sel < 0 || sel >= g_junkaCfgEntryCount)
    return -1;
  return sel;
}

void JunkaCfgText(int id, char *out, int size, const char *fallback)
{
  out[0] = 0;
  GetDlgItemTextA(g_junkaCfgWnd, id, out, size);
  JunkaTrim(out);
  if (out[0] == 0 && fallback != nullptr)
  {
    strcpy_s(out, size, fallback);
    JunkaTrim(out);
  }
}

void JunkaCfgCopyText(const char *text)
{
  if (text == nullptr || text[0] == 0)
    return;
  if (!OpenClipboard(g_junkaCfgWnd))
    return;
  EmptyClipboard();
  size_t bytes = strlen(text) + 1;
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (mem != nullptr)
  {
    void *dst = GlobalLock(mem);
    if (dst != nullptr)
    {
      memcpy(dst, text, bytes);
      GlobalUnlock(mem);
      SetClipboardData(CF_TEXT, mem);
    }
  }
  CloseClipboard();
}

void JunkaCfgStatus(const char *text, bool isError)
{
  if (g_junkaCfgWnd == nullptr)
    return;
  g_junkaCfgStatusError = isError;
  HWND label = GetDlgItem(g_junkaCfgWnd, 5070);
  if (label != nullptr)
  {
    SetWindowTextA(label, text);
    InvalidateRect(label, nullptr, TRUE);
  }
}


int JunkaCfgDaysInMonth(int year, int month);

// ---------- 撤销 / 自动保存 ----------
struct JunkaCfgSnapshot
{
  JunkaPool *pools;
  JunkaAccountRow *accounts;
  int poolNum;
  int accountNum;
};

const int junkaUndoMax = 10;
JunkaCfgSnapshot g_junkaUndo[junkaUndoMax] = {};
int g_junkaUndoCount = 0;

void JunkaCfgFreeSnapshot(JunkaCfgSnapshot &snap)
{
  delete[] snap.pools;
  delete[] snap.accounts;
  snap.pools = nullptr;
  snap.accounts = nullptr;
  snap.poolNum = 0;
  snap.accountNum = 0;
}

void JunkaCfgPushUndo()
{
  if (g_junkaUndoCount >= junkaUndoMax)
  {
    JunkaCfgFreeSnapshot(g_junkaUndo[0]);
    for (int i = 0; i < junkaUndoMax - 1; i++)
      g_junkaUndo[i] = g_junkaUndo[i + 1];
    g_junkaUndo[junkaUndoMax - 1].pools = nullptr;
    g_junkaUndo[junkaUndoMax - 1].accounts = nullptr;
    g_junkaUndoCount = junkaUndoMax - 1;
  }
  JunkaCfgSnapshot &snap = g_junkaUndo[g_junkaUndoCount++];
  snap.poolNum = junkaPoolNum;
  snap.accountNum = junkaAccountNum;
  snap.pools = new JunkaPool[maxJunkaPools];
  snap.accounts = new JunkaAccountRow[maxJunkaAccounts];
  if (snap.poolNum > 0)
    memcpy(snap.pools, junkaPools, sizeof(JunkaPool) * snap.poolNum);
  if (snap.accountNum > 0)
    memcpy(snap.accounts, junkaAccounts, sizeof(JunkaAccountRow) * snap.accountNum);
}

// 同名账号行合并成一行（老文件里同账号被拆成多行）
void JunkaMergeDuplicateAccounts()
{
  for (int i = 0; i < junkaAccountNum; i++)
  {
    int j = i + 1;
    while (j < junkaAccountNum)
    {
      if (strcmp(junkaAccounts[i].account, junkaAccounts[j].account) == 0)
      {
        JunkaMergeHistory(junkaAccounts[i], junkaAccounts[j], "");
        for (int k = j; k < junkaAccountNum - 1; k++)
          junkaAccounts[k] = junkaAccounts[k + 1];
        junkaAccountNum--;
      }
      else
      {
        j++;
      }
    }
  }
}

void JunkaCfgAutoSave()
{
  JunkaMergeDuplicateAccounts();
  JunkaSavePools();
  JunkaSaveAccounts();
}

bool JunkaCfgUndoOnce()
{
  if (g_junkaUndoCount <= 0)
    return false;
  JunkaCfgSnapshot &snap = g_junkaUndo[--g_junkaUndoCount];
  junkaPoolNum = snap.poolNum;
  junkaAccountNum = snap.accountNum;
  memset(junkaPools, 0, sizeof(junkaPools));
  memset(junkaAccounts, 0, sizeof(junkaAccounts));
  if (snap.poolNum > 0)
    memcpy(junkaPools, snap.pools, sizeof(JunkaPool) * snap.poolNum);
  if (snap.accountNum > 0)
    memcpy(junkaAccounts, snap.accounts, sizeof(JunkaAccountRow) * snap.accountNum);
  JunkaCfgFreeSnapshot(snap);
  JunkaCfgFillPools();
  JunkaCfgFillCards(-1);
  JunkaCfgFillAccounts();
  JunkaCfgAutoSave();
  return true;
}

void JunkaCfgNextDate(const char *in, char *out, int size)
{
  int year = 2026, month = 1, day = 1;
  if (in == nullptr || strlen(in) != 8 || sscanf_s(in, "%4d%2d%2d", &year, &month, &day) != 3)
  {
    strcpy_s(out, size, in == nullptr ? "" : in);
    return;
  }
  day++;
  if (day > JunkaCfgDaysInMonth(year, month))
  {
    day = 1;
    month++;
    if (month > 12)
    {
      month = 1;
      year++;
    }
  }
  sprintf_s(out, size, "%04d%02d%02d", year, month, day);
}

void JunkaCfgCopyPoolAt(int index)
{
  if (index < 0 || index >= junkaPoolNum || junkaPoolNum >= maxJunkaPools)
  {
    JunkaCfgStatus("卡池数量已达上限，复制不了。", true);
    return;
  }
  JunkaCfgPushUndo();
  JunkaPool copy = junkaPools[index];
  char code[64] = {};
  sprintf_s(code, "%s-副本", copy.code);
  strcpy_s(copy.code, code);
  junkaPools[junkaPoolNum++] = copy;
  JunkaCfgFillPools();
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5001), LB_SETCURSEL, junkaPoolNum - 1, 0);
  JunkaCfgFillCards(junkaPoolNum - 1);
  JunkaCfgAutoSave();
  JunkaCfgStatus("已复制卡池（代码加了「-副本」）。", false);
}

void JunkaCfgCopyCardAt(int poolIndex, int cardIndex)
{
  if (poolIndex < 0 || poolIndex >= junkaPoolNum)
    return;
  JunkaPool &pool = junkaPools[poolIndex];
  if (cardIndex < 0 || cardIndex >= pool.cardNum)
  {
    JunkaCfgStatus("先选中一张卡。", true);
    return;
  }
  if (pool.cardNum >= maxJunkaCards)
  {
    JunkaCfgStatus("这个池的卡数量已达上限，复制不了。", true);
    return;
  }
  JunkaCfgPushUndo();
  JunkaCard copy = pool.cards[cardIndex];
  char number[96] = {};
  sprintf_s(number, "%s-副本", copy.number);
  strcpy_s(copy.number, number);
  pool.cards[pool.cardNum++] = copy;
  JunkaCfgFillCards(poolIndex);
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5002), LB_SETCURSEL, pool.cardNum - 1, 0);
  JunkaCfgAutoSave();
  JunkaCfgStatus("已复制这张卡（卡号加了「-副本」）。", false);
}

void JunkaCfgCopyAccountAt(int index, bool shiftDate)
{
  if (index < 0 || index >= junkaAccountNum)
  {
    JunkaCfgStatus("先选中一个账号。", true);
    return;
  }
  if (junkaAccountNum >= maxJunkaAccounts)
  {
    JunkaCfgStatus("台账已达上限，复制不了。", true);
    return;
  }
  JunkaAccountRow &src = junkaAccounts[index];
  if (!shiftDate)
  {
    // 复制账号：账号名加「-副本」，把同名账号所有条目都并过去
    JunkaCfgPushUndo();
    JunkaAccountRow copy = {};
    sprintf_s(copy.account, "%s-副本", src.account);
    strcpy_s(copy.pool, src.pool);
    strcpy_s(copy.date, src.date);
    for (int i = 0; i < junkaAccountNum; i++)
    {
      if (strcmp(junkaAccounts[i].account, src.account) == 0)
        JunkaMergeHistory(copy, junkaAccounts[i], "");
    }
    junkaAccounts[junkaAccountNum++] = copy;
    g_junkaCfgAccountSel = 0;
    for (int i = 0; i < junkaAccountNum; i++)
    {
      if (strcmp(junkaAccounts[i].account, copy.account) == 0)
        break;
      g_junkaCfgAccountSel++;
    }
    JunkaCfgFillAccounts();
    JunkaCfgAutoSave();
    JunkaCfgStatus("已复制账号（账号加了「-副本」，条目一起带过去）。", false);
    return;
  }
  // 复制条目：给同一个账号再加一天，日期顺延
  int entry = JunkaCfgSelectedEntry();
  if (entry < 0)
  {
    JunkaCfgStatus("先在右边选中一条条目，再复制。", true);
    return;
  }
  char date[16] = {}, next[16] = {};
  strcpy_s(date, g_junkaCfgEntries[entry].date);
  JunkaCfgNextDate(date, next, sizeof(next));
  int rowIndex = g_junkaCfgEntries[entry].row;
  if (rowIndex < 0 || rowIndex >= junkaAccountNum)
    return;
  JunkaAccountRow probe = junkaAccounts[rowIndex];
  JunkaParseDate(probe, next);
  if (probe.hasToday)
  {
    JunkaCfgStatus("顺延的那天已经有条目了，先删掉再复制。", true);
    return;
  }
  JunkaCfgPushUndo();
  JunkaAccountRow &row = junkaAccounts[rowIndex];
  JunkaParseDate(row, date);
  row.hasToday = true;
  row.progress = 0;
  JunkaStoreDate(row, next);
  strcpy_s(row.date, next);
  JunkaCfgFillAccounts();
  JunkaCfgAutoSave();
  JunkaCfgStatus("已复制这一条（日期顺延一天）。", false);
}

void JunkaCfgDeletePoolAt(int index)
{
  if (index < 0 || index >= junkaPoolNum)
  {
    JunkaCfgStatus("先选中一个卡池。", true);
    return;
  }
  JunkaCfgPushUndo();
  for (int i = index; i < junkaPoolNum - 1; i++)
    junkaPools[i] = junkaPools[i + 1];
  junkaPoolNum--;
  JunkaCfgFillPools();
  JunkaCfgFillCards(junkaPoolNum > 0 ? 0 : -1);
  JunkaCfgAutoSave();
  JunkaCfgStatus("已删除这个卡池（可以点撤销）。", false);
}

void JunkaCfgDeleteCardAt(int poolIndex, int cardIndex)
{
  if (poolIndex < 0 || poolIndex >= junkaPoolNum)
    return;
  JunkaPool &pool = junkaPools[poolIndex];
  if (cardIndex < 0 || cardIndex >= pool.cardNum)
  {
    JunkaCfgStatus("先选中一张卡。", true);
    return;
  }
  JunkaCfgPushUndo();
  for (int i = cardIndex; i < pool.cardNum - 1; i++)
    pool.cards[i] = pool.cards[i + 1];
  pool.cardNum--;
  JunkaCfgFillCards(poolIndex);
  JunkaCfgAutoSave();
  JunkaCfgStatus("已删除这张卡（可以点撤销）。", false);
}

void JunkaCfgDeleteAccountAt(int index)
{
  if (index < 0 || index >= junkaAccountNum)
  {
    JunkaCfgStatus("先选中一个账号。", true);
    return;
  }
  JunkaCfgPushUndo();
  char name[64] = {};
  strcpy_s(name, junkaAccounts[index].account);
  int write = 0;
  for (int i = 0; i < junkaAccountNum; i++)
  {
    if (strcmp(junkaAccounts[i].account, name) == 0)
      continue;
    if (write != i)
      junkaAccounts[write] = junkaAccounts[i];
    write++;
  }
  junkaAccountNum = write;
  JunkaCfgFillAccounts();
  JunkaCfgAutoSave();
  JunkaCfgStatus("已删除这个账号（可以点撤销）。", false);
}

void JunkaCfgDeleteEntryAt(int entryIndex)
{
  if (entryIndex < 0 || entryIndex >= g_junkaCfgEntryCount)
  {
    JunkaCfgStatus("先在右边选中一条条目。", true);
    return;
  }
  JunkaCfgPushUndo();
  int row = g_junkaCfgEntries[entryIndex].row;
  JunkaRemoveDate(junkaAccounts[row], g_junkaCfgEntries[entryIndex].date);
  if (junkaAccounts[row].history[0] == 0)
  {
    for (int i = row; i < junkaAccountNum - 1; i++)
      junkaAccounts[i] = junkaAccounts[i + 1];
    junkaAccountNum--;
  }
  JunkaCfgFillAccounts();
  JunkaCfgAutoSave();
  JunkaCfgStatus("已删除这一条（可以点撤销）。", false);
}

// ---------- 双击改名（表内就地编辑） ----------
HWND g_junkaRenameEdit = nullptr;
bool g_junkaRenameReady = false;
int g_junkaRenameKind = 0;
int g_junkaRenamePool = -1;
int g_junkaRenameItem = -1;
WNDPROC g_junkaRenameOldProc = nullptr;

void JunkaCfgFinishRename(bool commit);

LRESULT CALLBACK JunkaCfgRenameProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
  switch (msg)
  {
  case WM_KEYDOWN:
    if (wParam == VK_RETURN)
    {
      JunkaCfgFinishRename(true);
      return 0;
    }
    if (wParam == VK_ESCAPE)
    {
      JunkaCfgFinishRename(false);
      return 0;
    }
    break;
  case WM_CHAR:
    if (wParam == VK_RETURN || wParam == VK_ESCAPE)
      return 0;
    break;
  case WM_KILLFOCUS:
    // 创建后第一次失焦是假事件，等 ready 了再提交
    if (g_junkaRenameReady)
      JunkaCfgFinishRename(true);
    return 0;
  }
  return CallWindowProcA(g_junkaRenameOldProc != nullptr ? g_junkaRenameOldProc : DefWindowProcA,
    hwnd, msg, wParam, lParam);
}

void JunkaCfgFinishRename(bool commit)
{
  if (g_junkaRenameEdit == nullptr)
    return;
  char text[128] = {};
  GetWindowTextA(g_junkaRenameEdit, text, sizeof(text));
  HWND edit = g_junkaRenameEdit;
  g_junkaRenameEdit = nullptr;
  g_junkaRenameReady = false;
  DestroyWindow(edit);
  JunkaTrim(text);
  if (!commit || text[0] == 0)
    return;
  if (g_junkaRenameKind == 1 && g_junkaRenameItem >= 0 && g_junkaRenameItem < junkaPoolNum)
  {
    JunkaCfgPushUndo();
    strcpy_s(junkaPools[g_junkaRenameItem].code, text);
    JunkaCfgFillPools();
    JunkaCfgAutoSave();
    JunkaCfgStatus("已改名，并自动保存。", false);
  }
  else if (g_junkaRenameKind == 2 && g_junkaRenamePool >= 0 && g_junkaRenamePool < junkaPoolNum)
  {
    JunkaPool &pool = junkaPools[g_junkaRenamePool];
    if (g_junkaRenameItem >= 0 && g_junkaRenameItem < pool.cardNum)
    {
      JunkaCfgPushUndo();
      strcpy_s(pool.cards[g_junkaRenameItem].number, text);
      JunkaCfgFillCards(g_junkaRenamePool);
      JunkaCfgAutoSave();
      JunkaCfgStatus("已改名，并自动保存。", false);
    }
  }
  else if (g_junkaRenameKind == 3 && g_junkaRenameItem >= 0 && g_junkaRenameItem < junkaAccountNum)
  {
    JunkaCfgPushUndo();
    strcpy_s(junkaAccounts[g_junkaRenameItem].account, text);
    JunkaCfgFillAccounts();
    SetDlgItemTextA(g_junkaCfgWnd, 5040, junkaAccounts[g_junkaRenameItem].account);
    JunkaCfgAutoSave();
    JunkaCfgStatus("已改名，并自动保存。", false);
  }
}

// 双击行 → 在这一行上面盖一个输入框，回车/点别处提交，ESC 取消
void JunkaCfgBeginRename(HWND list, int kind, int poolIndex, int itemIndex, const char *text)
{
  if (itemIndex < 0)
    return;
  if (g_junkaRenameEdit != nullptr)
    JunkaCfgFinishRename(true);
  RECT rc = {};
  if (!SendMessageA(list, LB_GETITEMRECT, itemIndex, (LPARAM)&rc))
  {
    JunkaCfgStatus("这一行不在可见范围里，先把列表滚到它再双击。", true);
    return;
  }
  POINT pts[2] = { { rc.left, rc.top }, { rc.right, rc.bottom } };
  MapWindowPoints(list, g_junkaCfgWnd, pts, 2);
  int width = pts[1].x - pts[0].x;
  if (width < 90)
    width = 90;
  g_junkaRenameKind = kind;
  g_junkaRenamePool = poolIndex;
  g_junkaRenameItem = itemIndex;
  g_junkaRenameEdit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", text,
    WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, pts[0].x, pts[0].y, width, 22,
    g_junkaCfgWnd, nullptr, GetModuleHandleA(nullptr), nullptr);
  if (g_junkaRenameEdit == nullptr)
  {
    JunkaCfgStatus("改名输入框创建失败。", true);
    return;
  }
  SendMessageA(g_junkaRenameEdit, WM_SETTEXT, 0, (LPARAM)text);
  g_junkaRenameOldProc = (WNDPROC)SetWindowLongPtrA(g_junkaRenameEdit, GWLP_WNDPROC,
    (LONG_PTR)JunkaCfgRenameProc);
  SetFocus(g_junkaRenameEdit);
  SendMessageA(g_junkaRenameEdit, EM_SETSEL, 0, -1);
  g_junkaRenameReady = false;
  PostMessageA(g_junkaCfgWnd, WM_APP + 9, 0, 0); // 下一轮消息后再允许失焦提交
  JunkaCfgStatus("直接改，回车确认，ESC 取消。", false);
}

void JunkaCfgCommand(int id)
{
  JunkaCfgStatus("", true); // 每次操作先清掉上一次的提示
  switch (id)
  {
  case 5010: // 新建池
  {
    if (junkaPoolNum >= maxJunkaPools)
    {
      JunkaCfgStatus("卡池数量已达上限。", true);
      return;
    }
    char code[128] = {};
    JunkaCfgText(5023, code, sizeof(code), nullptr);
    if (code[0] == 0)
    {
      JunkaCfgStatus("先在「卡池」框里填一个名字，再点新建池。", true);
      return;
    }
    if (JunkaFindPool(code) != nullptr)
    {
      JunkaCfgStatus("这个卡池已经存在。", true);
      return;
    }
    JunkaCfgPushUndo();
    JunkaPool &pool = junkaPools[junkaPoolNum];
    memset(&pool, 0, sizeof(pool));
    strcpy_s(pool.code, code);
    junkaPoolNum++;
    JunkaCfgFillPools();
    SendMessageA(GetDlgItem(g_junkaCfgWnd, 5001), LB_SETCURSEL, junkaPoolNum - 1, 0);
    SendMessageA(GetDlgItem(g_junkaCfgWnd, 5023), CB_SETCURSEL, junkaPoolNum - 1, 0);
    JunkaCfgFillCards(junkaPoolNum - 1);
    JunkaCfgAutoSave();
    JunkaCfgStatus("已新建卡池，并自动保存。", false);
    break;
  }
  case 5011: // 删除池（按钮已拆，右键删除为主）
    JunkaCfgDeletePoolAt(JunkaCfgSelectedPool());
    break;
  case 5030: // 添加卡
  {
    int index = JunkaCfgSelectedPool();
    if (index < 0)
    {
      JunkaCfgStatus("先选中一个卡池。", true);
      return;
    }
    JunkaPool &pool = junkaPools[index];
    if (pool.cardNum >= maxJunkaCards)
    {
      JunkaCfgStatus("这个池的卡数量已达上限。", true);
      return;
    }
    char number[128] = {}, password[128] = {}, balance[64] = {};
    JunkaCfgText(5020, number, sizeof(number), nullptr);
    JunkaCfgText(5021, password, sizeof(password), nullptr);
    JunkaCfgText(5022, balance, sizeof(balance), "100");
    if (number[0] == 0 || password[0] == 0)
    {
      JunkaCfgStatus("卡号和卡密都要填。", true);
      return;
    }
    JunkaCfgPushUndo();
    JunkaCard &card = pool.cards[pool.cardNum];
    memset(&card, 0, sizeof(card));
    strcpy_s(card.number, number);
    strcpy_s(card.password, password);
    card.balance = atoi(balance);
    pool.cardNum++;
    JunkaCfgFillCards(index);
    SendMessageA(GetDlgItem(g_junkaCfgWnd, 5002), LB_SETCURSEL, pool.cardNum - 1, 0);
    JunkaCfgAutoSave();
    JunkaCfgStatus("已添加卡，并自动保存。", false);
    break;
  }
  case 5031: // 更新卡
  {
    int index = JunkaCfgSelectedPool();
    int cardIndex = JunkaCfgSelectedCard();
    if (index < 0 || cardIndex < 0)
      return;
    char number[128] = {}, password[128] = {}, balance[64] = {};
    JunkaCfgText(5020, number, sizeof(number), junkaPools[index].cards[cardIndex].number);
    JunkaCfgText(5021, password, sizeof(password), junkaPools[index].cards[cardIndex].password);
    JunkaCfgText(5022, balance, sizeof(balance), "0");
    JunkaCfgPushUndo();
    JunkaCard &card = junkaPools[index].cards[cardIndex];
    strcpy_s(card.number, number);
    strcpy_s(card.password, password);
    card.balance = atoi(balance);
    JunkaCfgFillCards(index);
    SendMessageA(GetDlgItem(g_junkaCfgWnd, 5002), LB_SETCURSEL, cardIndex, 0);
    JunkaCfgAutoSave();
    JunkaCfgStatus("已更新这张卡，并自动保存。", false);
    break;
  }
  case 5032: // 删除卡（按钮已拆，右键删除为主）
    JunkaCfgDeleteCardAt(JunkaCfgSelectedPool(), JunkaCfgSelectedCard());
    break;
  case 5050: // 添加账号
  {
    if (junkaAccountNum >= maxJunkaAccounts)
    {
      JunkaCfgStatus("台账已达上限。", true);
      return;
    }
    char account[128] = {}, poolCode[64] = {};
    JunkaCfgText(5040, account, sizeof(account), nullptr);
    JunkaCfgText(5041, poolCode, sizeof(poolCode), nullptr);
    if (account[0] == 0)
    {
      JunkaCfgStatus("账号不能为空。", true);
      return;
    }
    JunkaCfgPushUndo();
    JunkaAccountRow &row = junkaAccounts[junkaAccountNum];
    memset(&row, 0, sizeof(row));
    strcpy_s(row.account, account);
    strcpy_s(row.pool, poolCode);
    strcpy_s(row.date, g_junkaCfgDate);
    junkaAccountNum++;
    JunkaCfgFillAccounts();
    JunkaCfgAutoSave();
    JunkaCfgStatus("已添加账号，并自动保存（要加指标请用「添加条目」）。", false);
    break;
  }
  case 5090: // 添加条目：只给选中的账号行加一条这个日期的指标，不新建账号
  {
    int index = JunkaCfgSelectedAccount();
    if (index < 0)
    {
      JunkaCfgStatus("先在左边选中一个账号，再点「添加条目」。", true);
      return;
    }
    char amount[32] = {}, times[32] = {};
    JunkaCfgText(5042, amount, sizeof(amount), "0");
    JunkaCfgText(5043, times, sizeof(times), "0");
    int amt = atoi(amount), cnt = atoi(times);
    if (amt <= 0 || cnt <= 0)
    {
      JunkaCfgStatus("条目要填金额和次数（比如 10 和 1）。", true);
      return;
    }
    JunkaCfgPushUndo();
    JunkaAccountRow &row = junkaAccounts[index];
    row.hasToday = true;
    row.amount = amt;
    row.times = cnt;
    row.progress = 0;
    strcpy_s(row.date, g_junkaCfgDate);
    JunkaStoreDate(row, row.date);
    JunkaCfgFillAccounts();
    JunkaCfgAutoSave();
    JunkaCfgStatus("已给这个账号添加条目，并自动保存。", false);
    break;
  }
  case 5051: // 更新账号（含今日指标）
  {
    int index = JunkaCfgSelectedAccount();
    if (index < 0)
      return;
    char account[128] = {}, poolCode[64] = {}, amount[32] = {}, times[32] = {};
    JunkaCfgText(5040, account, sizeof(account), junkaAccounts[index].account);
    JunkaCfgText(5041, poolCode, sizeof(poolCode), junkaAccounts[index].pool);
    JunkaCfgText(5042, amount, sizeof(amount), "10");
    JunkaCfgText(5043, times, sizeof(times), "0");
    JunkaCfgPushUndo();
    JunkaAccountRow &row = junkaAccounts[index];
    strcpy_s(row.account, account);
    strcpy_s(row.pool, poolCode);
    int amt = atoi(amount), cnt = atoi(times);
    if (amt > 0 && cnt > 0)
    {
      strcpy_s(row.date, g_junkaCfgDate);
      JunkaParseDate(row, row.date);
      int keep = row.hasToday ? row.progress : 0;
      row.hasToday = true;
      row.amount = amt;
      row.times = cnt;
      row.progress = keep > cnt ? cnt : keep;
      JunkaStoreDate(row, row.date);
    }
    JunkaCfgFillAccounts();
    JunkaCfgAutoSave();
    JunkaCfgStatus("已更新这一行，并自动保存。", false);
    break;
  }
  case 5052: // 删除账号（按钮已拆，右键删除为主）
    JunkaCfgDeleteAccountAt(JunkaCfgSelectedAccount());
    break;
  case 5060: // 保存（按钮已拆，保留兼容）
    JunkaCfgAutoSave();
    JunkaCfgStatus("已保存。", false);
    break;
  case 5071: // 复制账号（按钮已拆）
    JunkaCfgCopyAccountAt(JunkaCfgSelectedAccount(), false);
    break;
  case 5072: // 复制条目（日期顺延）
    JunkaCfgCopyAccountAt(JunkaCfgSelectedAccount(), true);
    break;
    case 5091: // 立即充值（只充不领）
    {
      char message[512] = {};
      JunkaChargeLedgerNow(message, sizeof(message));
      JunkaCfgFillAccounts();
      JunkaCfgStatus(message, true);
      return;
    }
    case 5080: // 撤销
    if (JunkaCfgUndoOnce())
      JunkaCfgStatus("已撤销上一步。", false);
    else
      JunkaCfgStatus("没有可撤销的步骤了。", true);
    break;
  case 5061: // 取消
    DestroyWindow(g_junkaCfgWnd);
    break;
  }
}

LRESULT CALLBACK JunkaCfgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
  switch (msg)
  {
  case WM_CLOSE:
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    g_junkaCfgWnd = nullptr;
    return 0;
  case WM_CTLCOLORSTATIC:
  {
    HWND ctrl = (HWND)lParam;
    if (ctrl != nullptr && GetDlgCtrlID(ctrl) == 5070)
    {
      HDC dc = (HDC)wParam;
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, g_junkaCfgStatusError ? RGB(200, 0, 0) : RGB(0, 110, 0));
      return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    break;
  }
  case WM_CONTEXTMENU:
  {
    HWND ctrl = (HWND)wParam;
    if (ctrl == nullptr)
      break;
    int id = GetDlgCtrlID(ctrl);
    if (id != 5001 && id != 5002 && id != 5003 && id != 5004)
      break;
    POINT pt = { (LONG)(short)LOWORD(lParam), (LONG)(short)HIWORD(lParam) };
    ScreenToClient(ctrl, &pt);
    LRESULT hit = SendMessageA(ctrl, LB_ITEMFROMPOINT, 0, MAKELPARAM(pt.x, pt.y));
    int item = (int)LOWORD(hit);
    if (HIWORD(hit) != 0)
      item = (int)SendMessageA(ctrl, LB_GETCURSEL, 0, 0);
    if (item < 0 || item == LB_ERR)
      break;
    if (id == 5001)
    {
      JunkaCfgDeletePoolAt(item);
    }
    else if (id == 5002)
    {
      JunkaCfgDeleteCardAt(JunkaCfgSelectedPool(), item);
    }
    else if (id == 5003)
    {
      SendMessageA(GetDlgItem(hwnd, 5003), LB_SETCURSEL, item, 0);
      g_junkaCfgAccountSel = item;
      JunkaCfgDeleteAccountAt(JunkaCfgSelectedAccount());
    }
    else
    {
      SendMessageA(GetDlgItem(hwnd, 5004), LB_SETCURSEL, item, 0);
      JunkaCfgDeleteEntryAt(JunkaCfgSelectedEntry());
    }
    return 0;
  }
  case WM_APP + 9:
    g_junkaRenameReady = true;
    return 0;
  case WM_LBUTTONDOWN:
    if (g_junkaRenameEdit != nullptr)
      JunkaCfgFinishRename(true);
    break;
  case WM_COMMAND:
  {
    int id = LOWORD(wParam);
    int code = HIWORD(wParam);

    // ---- Ctrl+点击复制 / 双击改名 ----
    if (code == LBN_SELCHANGE && GetKeyState(VK_CONTROL) < 0)
    {
      if (id == 5001)
      {
        JunkaCfgCopyPoolAt((int)SendMessageA(GetDlgItem(hwnd, 5001), LB_GETCURSEL, 0, 0));
        return 0;
      }
      if (id == 5002)
      {
        JunkaCfgCopyCardAt(JunkaCfgSelectedPool(),
          (int)SendMessageA(GetDlgItem(hwnd, 5002), LB_GETCURSEL, 0, 0));
        return 0;
      }
      if (id == 5003 || id == 5004)
      {
        int sel = (int)SendMessageA(GetDlgItem(hwnd, id), LB_GETCURSEL, 0, 0);
        SendMessageA(GetDlgItem(hwnd, id == 5003 ? 5004 : 5003), LB_SETCURSEL, sel, 0);
        JunkaCfgCopyAccountAt(JunkaCfgSelectedAccount(), id == 5004);
        return 0;
      }
    }
    if (code == LBN_DBLCLK)
    {
      HWND list = (HWND)lParam;
      int sel = (int)SendMessageA(list, LB_GETCURSEL, 0, 0);
      if (id == 5001 && sel >= 0 && sel < junkaPoolNum)
      {
        JunkaCfgBeginRename(list, 1, -1, sel, junkaPools[sel].code);
        return 0;
      }
      if (id == 5002 && sel >= 0)
      {
        int poolIndex = JunkaCfgSelectedPool();
        if (poolIndex >= 0 && sel < junkaPools[poolIndex].cardNum)
        {
          JunkaCfgBeginRename(list, 2, poolIndex, sel, junkaPools[poolIndex].cards[sel].number);
          return 0;
        }
      }
      if ((id == 5003 || id == 5004) && sel >= 0)
      {
        SendMessageA(GetDlgItem(hwnd, id == 5003 ? 5004 : 5003), LB_SETCURSEL, sel, 0);
        int index = JunkaCfgSelectedAccount();
        if (index >= 0)
          JunkaCfgBeginRename(GetDlgItem(hwnd, 5003), 3, -1, index, junkaAccounts[index].account);
        return 0;
      }
    }

    if (id == 5001 && code == LBN_SELCHANGE)
    {
      int index = JunkaCfgSelectedPool();
      JunkaCfgFillCards(index);
      if (index >= 0)
        SetDlgItemTextA(hwnd, 5023, junkaPools[index].code);
      return 0;
    }
    if (id == 5002 && code == LBN_SELCHANGE)
    {
      int index = JunkaCfgSelectedPool();
      int cardIndex = JunkaCfgSelectedCard();
      if (index >= 0 && cardIndex >= 0)
      {
        JunkaCard &card = junkaPools[index].cards[cardIndex];
        SetDlgItemTextA(hwnd, 5020, card.number);
        SetDlgItemTextA(hwnd, 5021, card.password);
        char balance[32] = {};
        sprintf_s(balance, "%d", card.balance);
        SetDlgItemTextA(hwnd, 5022, balance);
      }
      return 0;
    }
    if ((id == 5056 || id == 5057 || id == 5058) && code == CBN_SELCHANGE)
    {
      JunkaCfgReadDate(); // 换了年/月/日 → 按那天刷新台账
      return 0;
    }
    if (id == 5023 && code == CBN_SELCHANGE) // 卡池下拉切换
    {
      char codeText[64] = {};
      GetDlgItemTextA(hwnd, 5023, codeText, sizeof(codeText));
      for (int i = 0; i < junkaPoolNum; i++)
      {
        if (strcmp(junkaPools[i].code, codeText) == 0)
        {
          SendMessageA(GetDlgItem(hwnd, 5001), LB_SETCURSEL, i, 0);
          JunkaCfgFillCards(i);
          break;
        }
      }
      return 0;
    }
    if (id == 5003 && code == LBN_SELCHANGE)
    {
      g_junkaCfgAccountSel = (int)SendMessageA(GetDlgItem(hwnd, 5003), LB_GETCURSEL, 0, 0);
      JunkaCfgFillEntries(g_junkaCfgAccountSel);
      int index = JunkaCfgSelectedAccount();
      if (index >= 0)
      {
        SetDlgItemTextA(hwnd, 5040, junkaAccounts[index].account);
        JunkaCfgSetPoolCombo(junkaAccounts[index].pool);
      }
      return 0;
    }
    if (id == 5004 && code == LBN_SELCHANGE)
    {
      int entry = JunkaCfgSelectedEntry();
      if (entry >= 0)
      {
        JunkaAccountRow row = junkaAccounts[g_junkaCfgEntries[entry].row];
        JunkaParseDate(row, g_junkaCfgEntries[entry].date);
        char amount[32] = {}, times[32] = {};
        /*【P140】这一天空着就显示 0/0。原来默认填 10/1，
          看着像是用户设过，一点「更新」就把 10 写进台账。*/
        sprintf_s(amount, "%d", row.hasToday ? row.amount : 0);
        sprintf_s(times, "%d", row.hasToday ? row.times : 0);
        SetDlgItemTextA(hwnd, 5040, row.account); // 账号跟着这条走
        JunkaCfgSetPoolCombo(row.pool);           // 卡池也跟着
        SetDlgItemTextA(hwnd, 5042, amount);
        SetDlgItemTextA(hwnd, 5043, times);
        JunkaCfgSetDateCombos(g_junkaCfgEntries[entry].date); // 日期也跳到这一天
      }
      return 0;
    }
    JunkaCfgCommand(id);
    return 0;
  }
  }
  return DefWindowProcA(hwnd, msg, wParam, lParam);
}

void JunkaCfgControl(const char *type, const char *text, int id, int x, int y, int w, int h, DWORD extra = 0)
{
  CreateWindowExA(0, type, text, WS_CHILD | WS_VISIBLE | WS_BORDER | extra,
    x, y, w, h, g_junkaCfgWnd, (HMENU)(INT_PTR)id, GetModuleHandleA(nullptr), nullptr);
}

void JunkaCfgLabel(const char *text, int x, int y, int w, int h)
{
  CreateWindowExA(0, "STATIC", text, WS_CHILD | WS_VISIBLE, x, y, w, h,
    g_junkaCfgWnd, nullptr, GetModuleHandleA(nullptr), nullptr);
}

int JunkaCfgDaysInMonth(int year, int month)
{
  static const int days[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
  if (month < 1 || month > 12)
    return 31;
  if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
    return 29;
  return days[month - 1];
}

// 把 g_junkaCfgDate 拆成三个下拉并选中
void JunkaCfgFillDateCombos()
{
  int year = 2026, month = 1, day = 1;
  if (strlen(g_junkaCfgDate) == 8)
    sscanf_s(g_junkaCfgDate, "%4d%2d%2d", &year, &month, &day);
  HWND yw = GetDlgItem(g_junkaCfgWnd, 5056);
  HWND mw = GetDlgItem(g_junkaCfgWnd, 5057);
  HWND dw = GetDlgItem(g_junkaCfgWnd, 5058);
  SendMessageA(yw, CB_RESETCONTENT, 0, 0);
  char text[16] = {};
  char today[16] = {};
  JunkaToday(today);
  int todayYear = (int)strtol(today, nullptr, 10) / 10000;
  for (int y = todayYear; y <= todayYear + 5; y++)
  {
    sprintf_s(text, "%d", y);
    SendMessageA(yw, CB_ADDSTRING, 0, (LPARAM)text);
  }
  sprintf_s(text, "%d", year);
  SendMessageA(yw, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)text);
  SendMessageA(mw, CB_RESETCONTENT, 0, 0);
  for (int m = 1; m <= 12; m++)
  {
    sprintf_s(text, "%02d", m);
    SendMessageA(mw, CB_ADDSTRING, 0, (LPARAM)text);
  }
  sprintf_s(text, "%02d", month);
  SendMessageA(mw, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)text);
  SendMessageA(dw, CB_RESETCONTENT, 0, 0);
  int maxDay = JunkaCfgDaysInMonth(year, month);
  for (int d = 1; d <= maxDay; d++)
  {
    sprintf_s(text, "%02d", d);
    SendMessageA(dw, CB_ADDSTRING, 0, (LPARAM)text);
  }
  sprintf_s(text, "%02d", day <= maxDay ? day : maxDay);
  SendMessageA(dw, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)text);
}

// 读三个下拉 → g_junkaCfgDate（按月份夹紧天数）
void JunkaCfgReadDate()
{
  if (g_junkaCfgDateBusy)
    return;
  g_junkaCfgDateBusy = true;
  char yb[16] = {}, mb[16] = {}, db[16] = {};
  GetDlgItemTextA(g_junkaCfgWnd, 5056, yb, sizeof(yb));
  GetDlgItemTextA(g_junkaCfgWnd, 5057, mb, sizeof(mb));
  GetDlgItemTextA(g_junkaCfgWnd, 5058, db, sizeof(db));
  int year = atoi(yb), month = atoi(mb), day = atoi(db);
  if (year < 2000 || month < 1 || month > 12 || day < 1)
    return;
  int maxDay = JunkaCfgDaysInMonth(year, month);
  if (day > maxDay)
    day = maxDay;
  sprintf_s(g_junkaCfgDate, "%04d%02d%02d", year, month, day);
  char today[16] = {};
  JunkaToday(today);
  if (strcmp(g_junkaCfgDate, today) < 0) // 不允许早于今天
    strcpy_s(g_junkaCfgDate, today);
  JunkaCfgFillDateCombos();
  g_junkaCfgDateBusy = false;
  // 只改「新增/更新时用哪天」，不重画台账列表（已录入的条目不跟着变）
}

// 【P139】打开骏卡日氪配置窗（模态）
void EditJunkaConfig(HWND owner)
{
  JunkaLoadPools();
  JunkaLoadAccounts();
  WNDCLASSEXA wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = JunkaCfgProc;
  wc.hInstance = GetModuleHandleA(nullptr);
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
  wc.lpszClassName = "FvmTrackJunkaCfg";
  RegisterClassExA(&wc);
  RECT ownerRect = {};
  GetWindowRect(owner != nullptr ? owner : GetDesktopWindow(), &ownerRect);
  int width = 820, height = 410;
  int x = ownerRect.left + (ownerRect.right - ownerRect.left - width) / 2;
  int y = ownerRect.top + (ownerRect.bottom - ownerRect.top - height) / 2;
  g_junkaCfgWnd = CreateWindowExA(WS_EX_DLGMODALFRAME, "FvmTrackJunkaCfg", "骏卡日氪 · 卡池与台账",
    WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, width, height, owner, nullptr, GetModuleHandleA(nullptr), nullptr);
  if (g_junkaCfgWnd == nullptr)
    return;
  JunkaCfgLabel("卡池", 10, 8, 60, 20);
  JunkaCfgControl("LISTBOX", "", 5001, 10, 30, 90, 150, WS_VSCROLL | LBS_NOTIFY);
  JunkaCfgControl("COMBOBOX", "", 5023, 10, 186, 90, 200, CBS_DROPDOWN | WS_VSCROLL); // 可编辑：新建池要能输入
  JunkaCfgControl("BUTTON", "新建池", 5010, 10, 214, 90, 24);
  JunkaCfgLabel("该池的骏卡", 110, 8, 180, 20);
  JunkaCfgControl("LISTBOX", "", 5002, 110, 30, 180, 146, WS_VSCROLL | LBS_NOTIFY);
  JunkaCfgLabel("卡号", 110, 186, 40, 20);
  JunkaCfgControl("EDIT", "", 5020, 150, 184, 140, 22);
  JunkaCfgLabel("卡密", 110, 212, 40, 20);
  JunkaCfgControl("EDIT", "", 5021, 150, 210, 140, 22);
  JunkaCfgLabel("余额", 110, 238, 40, 20);
  JunkaCfgControl("EDIT", "", 5022, 150, 236, 60, 22);
  JunkaCfgControl("BUTTON", "添加", 5030, 110, 266, 90, 24);
  JunkaCfgControl("BUTTON", "更新", 5031, 110, 294, 90, 24);
  JunkaCfgLabel("台账：左列账号 / 右列这个账号的条目", 300, 8, 330, 20);
  JunkaCfgControl("LISTBOX", "", 5003, 300, 30, 120, 170, WS_VSCROLL | LBS_NOTIFY);
  JunkaCfgControl("LISTBOX", "", 5004, 424, 30, 366, 170, WS_VSCROLL | LBS_NOTIFY);
  JunkaCfgLabel("Ctrl+点击=复制，右键=删除，双击=改名（改动立即保存）", 300, 202, 500, 20);

  JunkaCfgControl("BUTTON", "添加账号", 5050, 300, 228, 90, 24);
  JunkaCfgControl("BUTTON", "添加条目", 5090, 396, 228, 90, 24);
  JunkaCfgControl("BUTTON", "更新", 5051, 492, 228, 78, 24);
  JunkaCfgControl("BUTTON", "立即充值", 5091, 578, 228, 100, 24);
  JunkaCfgLabel("日期", 300, 262, 40, 20);
  JunkaCfgControl("COMBOBOX", "", 5056, 340, 260, 76, 240, CBS_DROPDOWNLIST | WS_VSCROLL);
  JunkaCfgControl("COMBOBOX", "", 5057, 420, 260, 54, 240, CBS_DROPDOWNLIST | WS_VSCROLL);
  JunkaCfgControl("COMBOBOX", "", 5058, 478, 260, 54, 240, CBS_DROPDOWNLIST | WS_VSCROLL);
  JunkaCfgLabel("账号", 300, 290, 40, 20);
  JunkaCfgControl("EDIT", "", 5040, 340, 288, 120, 22);
  JunkaCfgLabel("卡池", 470, 290, 40, 20);
  JunkaCfgControl("COMBOBOX", "", 5041, 506, 288, 90, 240, CBS_DROPDOWNLIST | WS_VSCROLL);
  JunkaCfgLabel("金额", 606, 290, 36, 20);
  JunkaCfgControl("COMBOBOX", "", 5042, 644, 288, 60, 300, CBS_DROPDOWN | WS_VSCROLL);
  JunkaCfgLabel("次数", 712, 290, 36, 20);
  JunkaCfgControl("EDIT", "", 5043, 748, 288, 42, 22);
  CreateWindowExA(0, "STATIC", "", WS_CHILD | WS_VISIBLE, 10, 344, 440, 22,
    g_junkaCfgWnd, (HMENU)(INT_PTR)5070, GetModuleHandleA(nullptr), nullptr); // 窗内提示（红=错误，绿=成功）
  JunkaCfgControl("BUTTON", "撤销上一步", 5080, 470, 330, 130, 30);
  JunkaCfgControl("BUTTON", "取消", 5061, 620, 330, 100, 30);
  JunkaToday(g_junkaCfgDate);
  JunkaCfgFillDateCombos();
  char amountText[16] = {};
  sprintf_s(amountText, "10");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"5");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"10");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"15");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"30");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"50");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"100");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"200");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"300");
  SendMessageA(GetDlgItem(g_junkaCfgWnd, 5042), CB_ADDSTRING, 0, (LPARAM)"500");
  SetDlgItemTextA(g_junkaCfgWnd, 5042, amountText);
  JunkaCfgFillPools();
  JunkaCfgFillCards(-1);
  JunkaCfgFillAccounts();
  if (junkaPoolNum > 0) // 默认选中第一个池，右侧立刻显示它的卡
  {
    SendMessageA(GetDlgItem(g_junkaCfgWnd, 5001), LB_SETCURSEL, 0, 0);
    JunkaCfgFillCards(0);
    SetDlgItemTextA(g_junkaCfgWnd, 5023, junkaPools[0].code);
  }
  EnableWindow(owner, FALSE);
  ShowWindow(g_junkaCfgWnd, SW_SHOW);
  MSG msg = {};
  while (g_junkaCfgWnd != nullptr && GetMessageA(&msg, nullptr, 0, 0) > 0)
  {
    if (!IsDialogMessageA(g_junkaCfgWnd, &msg))
    {
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
    }
  }
  if (owner != nullptr)
  {
    EnableWindow(owner, TRUE);
    SetActiveWindow(owner);
  }
}
