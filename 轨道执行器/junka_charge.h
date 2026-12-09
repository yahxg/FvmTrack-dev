#pragma once
/*【P139r】骏卡日氪的「充值调度」公共模块
  台账/卡池读写 + 逐笔挑卡 + 调 junka_pay.exe + 全局日开关。
  轨道执行器和独立的「骏卡充值.exe」共用这一份，谁都不依赖游戏窗口。

  文件约定（都在 <exe> 目录下）：
    附加程序\文本\骏卡池.txt     A = 卡号,卡密,余额 ; 卡号,卡密,余额
    附加程序\文本\骏卡日氪.txt   账号|池代码|20261105,100*50,3;20261106,10*5,0
    附加程序\文本\全局状态.txt   JUNKA_DAILY_RECHARGED=20261105|1
    附加程序\工具\junka_pay.exe  单笔支付 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const int junkaMaxPath = 260;
const int maxJunkaPools = 20;
const int maxJunkaCards = 100;
const int maxJunkaAccounts = 200;
const int maxJunkaHistory = 4096;

struct JunkaCard
{
  char number[64];
  char password[64];
  int balance;
};

struct JunkaPool
{
  char code[16];
  JunkaCard cards[maxJunkaCards];
  int cardNum;
};

struct JunkaAccountRow
{
  char account[64];
  char pool[16];
  char date[16];
  char history[maxJunkaHistory];
  bool hasToday;
  int amount;
  int times;
  int progress;
};

extern JunkaPool junkaPools[maxJunkaPools];
extern int junkaPoolNum;
extern JunkaAccountRow junkaAccounts[maxJunkaAccounts];
extern int junkaAccountNum;

// ---- 目录 ----
void JunkaSetRoot(const char *dirWithSlash); // 留空则用 exe 所在目录
const char *JunkaRoot();
const char *JunkaPoolRel();
const char *JunkaLedgerRel();
const char *JunkaStateRel();
const char *JunkaExeRel();

// ---- 台账 / 卡池 ----
void JunkaLoadPools();
void JunkaSavePools();
void JunkaLoadAccounts();
void JunkaSaveAccounts();
JunkaPool *JunkaFindPool(const char *code);

// ---- 充值 ----
int JunkaRunOnce(const char *account, const char *cardNo, const char *cardPwd, int amount, char *reason, int reasonSize);
int JunkaChargeOne(JunkaAccountRow &row, char *reason, int reasonSize);
void JunkaChargeLedgerNow(char *message, int messageSize);
bool JunkaClaimDailyOnce();

// ---- 工具 ----
void JunkaToday(char *out);
void JunkaTrim(char *text);
void JunkaBackup(const char *path);
bool JunkaReadState(const char *key, char *value, int size);
void JunkaWriteState(const char *key, const char *value);

// ---- 内部工具（执行器配置窗也要用）----
void JunkaPublicPath(const char *rel, char(&out)[junkaMaxPath]);
void JunkaMigrateToPublic(const char *rel);
void JunkaAppend(char *dst, int size, const char *src);
bool JunkaTodaySegment(const char *history, const char *today, int *start, int *end);
void JunkaParseDate(JunkaAccountRow &row, const char *date);
void JunkaStoreDate(JunkaAccountRow &row, const char *date);
void JunkaMergeHistory(JunkaAccountRow &dst, const JunkaAccountRow &src, const char *preferDate);
void JunkaParseToday(JunkaAccountRow &row);
void JunkaStoreToday(JunkaAccountRow &row);
void JunkaSaveAccountLine(FILE *file, const JunkaAccountRow &row);
void JunkaUtf8ToAnsi(const char *src, char *dst, int size);
void JunkaReadReason(const char *path, char *reason, int size);
