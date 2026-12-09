/*【P139r】骏卡日氪 · 卡池与台账 配置窗（原样搬自 轨道执行器.cpp 的 P139 实现）
  执行器和独立的「骏卡充值.exe」共用这一份，界面与行为完全一致。*/
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "junka_charge.h"

// 打开配置窗（owner 为空就是独立窗口），函数返回时窗口已关闭
void EditJunkaConfig(HWND owner);

extern HWND g_junkaCfgWnd;
extern bool g_junkaCfgAutoClose;
