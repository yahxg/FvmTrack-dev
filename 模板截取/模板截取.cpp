//模板截取.cpp：从游戏窗口框选并保存执行器识图模板
//1. F9 抓取鼠标下的游戏窗口（复用 track.h 的 GameShot）
//2. 鼠标拖框选区域，默认吸附 20x20，按住 Ctrl 按内容边界
//3. 回车输入名字，保存为 "(x,y)名字.png"，可选追加图片目录.txt
#ifndef _DEBUG
#pragma comment(linker, "/subsystem:windows /entry:mainCRTStartup")
#endif
#include "..\\track.h"

#ifndef OCR_NORMAL
#define OCR_NORMAL 32512//低 WINVER 下 winuser.h 不导出 OCR_* 常量
#endif

//========== 尺寸常量 ==========
const int paneHeight = 78;//底部状态栏高度
const int wndWidth = gameWidth;//950
const int wndHeight = gameHeight + paneHeight;//674
const int paneY = gameHeight;//状态栏起始Y
const int maxTplSize = 20;//Picture::color 的数组上限
const int minTplSize = 4;//过小没有识别意义
const int snapSize = 20;//默认吸附尺寸
const int defaultSimilarity = 200;

//========== 全局变量 ==========
HDC hDCGame;//游戏截图DC
HBITMAP hBmpGame;//游戏截图位图
Map &map = *MallocMap(&hDCGame, &hBmpGame);//游戏截图（950x596）

IMAGE imgMap;//显示用位图
bool hasMap;//是否已抓到游戏画面

HWND hWndSelf;//本程序窗口
HWND hWndGame;//当前游戏窗口
bool snapMode = true;//true=吸附20x20；false=按内容边界
bool dragging;//是否正在拖框
int dragX0, dragY0, dragX1, dragY1;//拖框起止
bool hasSel;//是否有已完成选区
int selX, selY, selW, selH;//选区
int mouseX, mouseY;//鼠标位置

HWND hEdit;//名字输入框
bool enteringName;//是否处于输入状态
char lastName[64] = "";//上次使用的名字
char tip[300] = "按 F9，然后用鼠标点选游戏窗口";//状态栏提示
char iniPath[maxPath];//配置文件
char outDir[maxPath];//模板输出目录
char listPath[maxPath];//图片目录.txt
bool writeList = true;//是否写图片目录.txt

//========== 小工具函数 ==========
int Clamp(int value, int minValue, int maxValue)
{
  if (value < minValue)
    return minValue;
  if (value > maxValue)
    return maxValue;
  return value;
}
//设置状态栏提示
void SetTip(const char *format, ...)
{
  va_list args;
  va_start(args, format);
  vsprintf_s(tip, format, args);
  va_end(args);
}
//名字是否合格：不允许空格（LoadPicture 用 sscanf %s 读取，遇空格就截断）
bool IsNameLegal(const char *name)
{
  int len = (int)strlen(name);
  if (len < 1 || len > 30)
    return false;
  if (strchr(name, ' ') || strchr(name, '\t'))
    return false;
  const char *illegal = "\\/:*?\"<>|";
  for (const char *c = name; *c; c++)
    if (strchr(illegal, *c))
      return false;
  return true;
}

//========== 配置文件 ==========
void SaveConfig()
{
  WritePrivateProfileStringA("设置", "输出目录", outDir, iniPath);
  WritePrivateProfileStringA("设置", "清单文件", listPath, iniPath);
  WritePrivateProfileStringA("设置", "写清单", writeList ? "1" : "0", iniPath);
  WritePrivateProfileStringA("设置", "上次名字", lastName, iniPath);
}
void LoadConfig()
{
  char exeDir[maxPath] = {};
  GetModuleFileNameA(NULL, exeDir, maxPath);
  char *bar = strrchr(exeDir, '\\');
  if (bar)
    *(bar + 1) = 0;
  sprintf_s(iniPath, "%s模板截取.ini", exeDir);

  //默认输出到执行器的图片目录（exe 在 模板截取\x64\Release\ 下）
  char defaultOut[maxPath], defaultList[maxPath];
  sprintf_s(defaultOut, "%s..\\..\\..\\轨道执行器\\附加程序\\图片\\界面", exeDir);
  sprintf_s(defaultList, "%s..\\..\\..\\轨道执行器\\附加程序\\图片目录.txt", exeDir);
  if (!FileExist(defaultOut))
  {
    //找不到执行器目录时输出到 exe 旁的“输出”文件夹，不写清单
    sprintf_s(defaultOut, "%s输出", exeDir);
    _mkdir(defaultOut);
    defaultList[0] = 0;
  }

  bool needSave = !FileExist(iniPath);
  if (needSave)
    SaveConfig();
  GetPrivateProfileStringA("设置", "输出目录", defaultOut, outDir, maxPath, iniPath);
  GetPrivateProfileStringA("设置", "清单文件", defaultList, listPath, maxPath, iniPath);
  writeList = GetPrivateProfileIntA("设置", "写清单", 1, iniPath) != 0;
  GetPrivateProfileStringA("设置", "上次名字", "", lastName, sizeof(lastName), iniPath);
  if (!FileExist(outDir))
    _mkdir(outDir);
}

//========== 抓窗口与截图 ==========
//解析鼠标下窗口为真正的游戏窗口，失败返回NULL
HWND ResolveGameWindow(HWND hPointed)
{
  if (!hPointed)
    return NULL;
  char className[256] = {};
  GetClassNameA(hPointed, className, 256);
  if (strcmp(className, "NativeWindowClass") == 0 || strcmp(className, "WebPluginView") == 0)
    return hPointed;//微端、大厅的游戏窗口
  if (strcmp(className, "ApolloRuntimeContentWindow") == 0 || strcmp(className, "DUIWindow") == 0)
    return GetActiveGameWindow(hPointed);//微端、大厅窗口
  if (strcmp(className, "Chrome_RenderWidgetHostHWND") == 0)
    return GetGameWindowFromServer(hPointed);//选服窗口
  return NULL;
}
//把 map 刷新到 imgMap
void RefreshMapImage()
{
  DWORD *buffer = GetImageBuffer(&imgMap);
  for (int y = 0; y < gameHeight; y++)
    for (int x = 0; x < gameWidth; x++)
      buffer[y * gameWidth + x] = map[y][x];
}
//抓取指定窗口的游戏画面，成功返回true
bool CaptureGame(HWND hPointed)
{
  HWND hGame = ResolveGameWindow(hPointed);
  if (!hGame)
  {
    char className[256] = {};
    GetClassNameA(hPointed, className, 256);
    SetTip("鼠标下的不是游戏窗口（类名：%s），请重新按 F9", className[0] ? className : "空");
    return false;
  }
  if (!GameShot(hGame, map, hDCGame))
  {
    SetTip("截图失败：游戏窗口被最小化或被完全遮挡，请让它可见后重新按 F9");
    return false;
  }
  hWndGame = hGame;
  hasMap = true;
  hasSel = false;
  dragging = false;
  RefreshMapImage();
  SetTip("已抓取游戏画面，按住左键拖动框选区域，松开后按回车保存");
  return true;
}
//隐藏自己，用鼠标点选游戏窗口，再显示自己
void DoGrab()
{
  ShowWindow(hWndSelf, SW_HIDE);
  Sleep(200);
  SetSystemCursor(LoadCursor(NULL, IDC_CROSS), OCR_NORMAL);
  //先等左键松开，再等一次按下，避免按 F9 时正在拖拽游戏
  while (GetAsyncKeyState(VK_LBUTTON) & 0x8000)
    Sleep(10);
  while (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000))
  {
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000)//等待时可按 Esc 放弃，避免卡住
    {
      SetSystemCursor(LoadCursor(NULL, IDC_ARROW), OCR_NORMAL);
      ShowWindow(hWndSelf, SW_SHOW);
      SetForegroundWindow(hWndSelf);
      SetTip("已取消抓取，重新按 F9 再试");
      return;
    }
    Sleep(10);
  }
  Sleep(120);//等游戏画面稳定
  HWND hPointed = MousePoint();
  SetSystemCursor(LoadCursor(NULL, IDC_ARROW), OCR_NORMAL);
  ShowWindow(hWndSelf, SW_SHOW);
  SetForegroundWindow(hWndSelf);
  CaptureGame(hPointed);
}

//========== 选区计算与保存 ==========
//根据拖框计算最终选区（吸附时统一为20x20，越界自动平移回画面内）
void ComputeSelection(bool snap, int &x, int &y, int &w, int &h)
{
  int left = min(dragX0, dragX1);
  int top = min(dragY0, dragY1);
  int right = max(dragX0, dragX1);
  int bottom = max(dragY0, dragY1);
  w = right - left + 1;//框选包含两端像素，20x20 的框就是 20 而不是 19
  h = bottom - top + 1;
  if (snap)
  {
    w = snapSize;
    h = snapSize;
  }
  w = Clamp(w, 1, gameWidth);
  h = Clamp(h, 1, gameHeight);
  x = Clamp(left, 0, gameWidth - w);
  y = Clamp(top, 0, gameHeight - h);
}
//追加一行到图片目录.txt，成功返回true（已存在同名行时也返回true）
bool AppendToList(const char *fileName)
{
  if (!writeList || listPath[0] == 0 || !FileExist(listPath))
    return false;

  //先备份
  char backup[maxPath];
  sprintf_s(backup, "%s.bak", listPath);
  CopyFileA(listPath, backup, FALSE);

  //读入全文，检查是否已有同名行
  FILE *f;
  bool exists = false;
  if (fopen_s(&f, listPath, "rb") == 0)
  {
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size > 0)
    {
      char *content = new char[size + 1];
      fread(content, 1, size, f);
      content[size] = 0;
      exists = strstr(content, fileName) != nullptr;
      delete[] content;
    }
    fclose(f);
  }
  if (exists)
    return true;

  //追加到末尾，确保上一行有换行
  bool needNewline = false;
  if (fopen_s(&f, listPath, "rb") == 0)
  {
    fseek(f, -1, SEEK_END);
    needNewline = fgetc(f) != '\n';
    fclose(f);
  }
  if (fopen_s(&f, listPath, "ab") == 0)
  {
    if (needNewline)
    {
      fputc('\r', f);
      fputc('\n', f);
    }
    fprintf(f, "%s\r\n", fileName);//与本体清单一致：CRLF + ANSI
    fclose(f);
    return true;
  }
  return false;
}
//保存当前选区为模板，成功返回true
bool SaveTemplate(const char *name)
{
  if (!hasMap)
  {
    SetTip("还没有抓到游戏画面，请先按 F9");
    return false;
  }
  if (!hasSel)
  {
    SetTip("还没有框选区域，请按住左键拖出一块");
    return false;
  }
  if (!IsNameLegal(name))
  {
    SetTip("名字不合格：1-15个汉字（30字节），不能含空格和 \\ / : * ? \" < > |");
    return false;
  }

  int x = selX, y = selY, w = selW, h = selH;
  if (w < minTplSize || h < minTplSize || w > maxTplSize || h > maxTplSize)
  {
    SetTip("尺寸 %d×%d 不合格：必须在 %d~%d 之间（20×20 是 Picture::color 的数组上限）",
      w, h, minTplSize, maxTplSize);
    return false;
  }

  char fileName[maxPath];
  sprintf_s(fileName, "(%d,%d)%s.png", x, y, name);
  char fullPath[maxPath];
  sprintf_s(fullPath, "%s\\%s", outDir, fileName);

  //从截图中扣出选区
  COLORREF *pixels = new COLORREF[w * h];
  for (int row = 0; row < h; row++)
    for (int column = 0; column < w; column++)
      pixels[row * w + column] = map[y + row][x + column];
  ColorToBitmap(pixels, w, h, fullPath);
  delete[] pixels;

  //回读校验，尺寸不符就删掉坏图
  int realWidth = 0, realHeight = 0;
  GetBitmapRect(fullPath, &realWidth, &realHeight);
  if (realWidth != w || realHeight != h)
  {
    DeleteFileA(fullPath);
    SetTip("保存校验失败：文件实际 %d×%d，期望 %d×%d", realWidth, realHeight, w, h);
    return false;
  }

  bool listOk = AppendToList(fileName);
  sprintf_s(lastName, name);
  SaveConfig();
  SetTip("已保存 %s（%d×%d）%s", fileName, w, h,
    listOk ? "，已写入图片目录.txt" : "，未写入清单（检查 ini 里的清单文件路径）");
  return true;
}

//========== 名字输入框 ==========
void StartNameInput()
{
  if (enteringName)
    return;
  enteringName = true;
  hEdit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", lastName,
    WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
    92, paneY + 34, 340, 28, hWndSelf, (HMENU)1001, GetModuleHandleA(NULL), NULL);
  HFONT hFont = CreateFontA(18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, GB2312_CHARSET,
    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, "微软雅黑");
  SendMessageA(hEdit, WM_SETFONT, (WPARAM)hFont, TRUE);
  SetFocus(hEdit);
  SendMessageA(hEdit, EM_SETSEL, 0, -1);
  SetTip("输入模板名字后按回车保存，Esc 取消");
}
void EndNameInput(bool accept)
{
  char name[64] = {};
  if (hEdit)
    GetWindowTextA(hEdit, name, 64);
  if (hEdit)
    DestroyWindow(hEdit);
  hEdit = nullptr;
  enteringName = false;
  SetFocus(hWndSelf);
  if (accept)
    SaveTemplate(name);
  else
    SetTip("已取消保存");
}
//输入状态下轮询回车/Esc（EDIT 自己处理字符，这里只处理确认键）
void PollNameInput()
{
  static bool lastEnter = false, lastEsc = false;
  bool enter = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
  bool esc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
  if (enter && !lastEnter)
    EndNameInput(true);
  if (esc && !lastEsc)
    EndNameInput(false);
  lastEnter = enter;
  lastEsc = esc;
}

//========== 绘制 ==========
void DrawPane()
{
  solidrectangle(0, paneY, wndWidth, wndHeight);
  settextstyle(16, 0, "微软雅黑");
  settextcolor(RGB(230, 230, 230));
  outtextxy(8, paneY + 6, tip);

  if (hasMap)
  {
    char info[200];
    int px = mouseX, py = mouseY;
    COLORREF color = 0;
    if (px >= 0 && px < gameWidth && py >= 0 && py < gameHeight)
      color = map[py][px];
    if (hasSel)
      sprintf_s(info, "选区 (%d,%d) %d×%d   鼠标 (%d,%d) #%02x%02x%02x   吸附:%s",
        selX, selY, selW, selH, px, py,
        GetRValue(color), GetGValue(color), GetBValue(color),
        snapMode ? "20×20" : "内容边界");
    else
      sprintf_s(info, "鼠标 (%d,%d) #%02x%02x%02x   吸附:%s",
        px, py, GetRValue(color), GetGValue(color), GetBValue(color),
        snapMode ? "20×20" : "内容边界");
    settextcolor(RGB(160, 210, 255));
    outtextxy(8, paneY + 28, info);
  }

  settextcolor(RGB(130, 130, 130));
  outtextxy(8, paneY + 52,
    "F9 抓窗口  拖拽框选  回车保存  Ctrl+拖=内容边界  右键取消选区  Esc 退出");
}
void DrawUI()
{
  BeginBatchDraw();
  if (hasMap)
    putimage(0, 0, &imgMap);
  else
  {
    setbkcolor(RGB(26, 26, 26));
    cleardevice();
    settextstyle(24, 0, "微软雅黑");
    settextcolor(RGB(120, 180, 255));
    outtextxy(250, 240, "按 F9，然后用鼠标点选游戏窗口");
    settextstyle(16, 0, "微软雅黑");
    settextcolor(RGB(140, 140, 140));
    outtextxy(250, 280, "抓到的画面会显示在这里，拖框选择要保存的模板区域");
  }

  if (dragging)
  {
    int left = Clamp(min(dragX0, dragX1), 0, gameWidth - 1);
    int top = Clamp(min(dragY0, dragY1), 0, gameHeight - 1);
    int right = Clamp(max(dragX0, dragX1), 0, gameWidth - 1);
    int bottom = Clamp(max(dragY0, dragY1), 0, gameHeight - 1);
    setlinecolor(RGB(255, 64, 48));
    rectangle(left, top, right, bottom);
    char sizeText[64];
    sprintf_s(sizeText, "%d×%d", right - left, bottom - top);
    settextcolor(RGB(255, 255, 0));
    outtextxy(left + 2, max(0, top - 18), sizeText);
  }
  else if (hasSel)
  {
    setlinecolor(RGB(255, 64, 48));
    rectangle(selX, selY, selX + selW - 1, selY + selH - 1);
    char sizeText[64];
    sprintf_s(sizeText, "%d×%d", selW, selH);
    settextcolor(RGB(255, 255, 0));
    outtextxy(selX + 2, max(0, selY - 18), sizeText);
  }

  DrawPane();
  FlushBatchDraw();
}


//========== 隐藏自测（不动鼠标、不建窗口，仅用于自动验证） ==========
//用法：模板截取.exe --selftest <png> <x> <y> <w> <h> <名字> [--snap]
//从一张现成的游戏截图里裁出指定区域，走一遍「尺寸校验→保存→回读→写清单」流程
static int SelfTest(int argc, char *argv[])
{
  char exeDir[maxPath] = {};
  GetModuleFileNameA(NULL, exeDir, maxPath);
  char *bar = strrchr(exeDir, '\\');
  if (bar)
    *(bar + 1) = 0;
  char logPath[maxPath];
  sprintf_s(logPath, "%s模板截取_selftest.log", exeDir);
  FILE *log = nullptr;
  fopen_s(&log, logPath, "a");

  if (argc < 8)
  {
    printf("usage: --selftest <png> <x> <y> <w> <h> <name> [--snap]\n");
    if (log)
      fclose(log);
    return 2;
  }
  const char *png = argv[2];
  int x = atoi(argv[3]), y = atoi(argv[4]), w = atoi(argv[5]), h = atoi(argv[6]);
  const char *name = argv[7];
  bool snap = false;
  for (int i = 8; i < argc; i++)
    if (strcmp(argv[i], "--snap") == 0)
      snap = true;

  auto write = [&](const char *fmt, ...) {
    va_list a1, a2;
    va_start(a1, fmt);
    va_start(a2, fmt);
    vprintf(fmt, a1);
    if (log)
      vfprintf(log, fmt, a2);
    va_end(a1);
    va_end(a2);
  };

  LoadConfig();
  write("outDir=%s\nlistPath=%s\nwriteList=%d\n", outDir, listPath, writeList ? 1 : 0);

  int iw = 0, ih = 0;
  if (!GetBitmapRect(png, &iw, &ih) || iw <= 0 || ih <= 0)
  {
    write("[FAIL] 读不到图：%s\n", png);
    if (log)
      fclose(log);
    return 1;
  }
  if (iw > gameWidth || ih > gameHeight)
  {
    write("[FAIL] 源图 %dx%d 超过 %dx%d\n", iw, ih, gameWidth, gameHeight);
    if (log)
      fclose(log);
    return 1;
  }
  static COLORREF buffer[gameHeight][gameWidth];
  int bw = 0, bh = 0;
  if (!BitmapToColor(png, buffer, &bw, &bh))
  {
    write("[FAIL] BitmapToColor 失败\n");
    if (log)
      fclose(log);
    return 1;
  }
  memcpy(&map[0][0], &buffer[0][0], sizeof(buffer));
  hasMap = true;

  dragX0 = x;
  dragY0 = y;
  dragX1 = x + w - 1;
  dragY1 = y + h - 1;
  snapMode = snap;
  int cx, cy, cw, ch;
  ComputeSelection(snapMode, cx, cy, cw, ch);
  write("请求 (%d,%d) %dx%d snap=%d -> 选区 (%d,%d) %dx%d\n", x, y, w, h, snap ? 1 : 0, cx, cy, cw, ch);
  dragX0 = cx;
  dragY0 = cy;
  dragX1 = cx + cw - 1;
  dragY1 = cy + ch - 1;
  selX = cx;
  selY = cy;
  selW = cw;
  selH = ch;
  hasSel = true;

  bool ok = SaveTemplate(name);
  write("SaveTemplate=%s tip=%s\n", ok ? "OK" : "FAIL", tip);
  if (!ok)
  {
    if (log)
      fclose(log);
    return 1;
  }

  char fileName[maxPath], fullPath[maxPath];
  sprintf_s(fileName, "(%d,%d)%s.png", cx, cy, name);
  sprintf_s(fullPath, "%s\\%s", outDir, fileName);
  int rw = 0, rh = 0;
  GetBitmapRect(fullPath, &rw, &rh);
  write("文件=%s 实际=%dx%d 期望=%dx%d\n", fileName, rw, rh, cw, ch);
  if (rw != cw || rh != ch)
  {
    write("[FAIL] 尺寸回读不符\n");
    if (log)
      fclose(log);
    return 1;
  }

  write("[OK] selftest passed\n");
  if (log)
    fclose(log);
  return 0;
}

//========== 主函数 ==========
int main(int argc, char *argv[])
{
  if (argc > 1 && strcmp(argv[1], "--selftest") == 0)
    return SelfTest(argc, argv);

  LoadConfig();
  initgraph(wndWidth, wndHeight);
  hWndSelf = GetHWnd();
  SetWindowTextA(hWndSelf, "模板截取 v1.0 - 从游戏窗口截取 20×20 识图模板");
  imgMap.Resize(gameWidth, gameHeight);
  mouseX = 0;
  mouseY = 0;

  bool exitProgram = false;
  while (!exitProgram)
  {
    ExMessage msg;
    while (peekmessage(&msg, EX_MOUSE | EX_KEY | EX_CHAR))
    {
      if (enteringName) //输入阶段由 EDIT 控件处理
        continue;

      if (msg.message == WM_MOUSEMOVE)
      {
        mouseX = msg.x;
        mouseY = msg.y;
        if (dragging)
        {
          dragX1 = Clamp(msg.x, 0, gameWidth - 1);
          dragY1 = Clamp(msg.y, 0, gameHeight - 1);
        }
      }
      else if (msg.message == WM_LBUTTONDOWN && hasMap && msg.y < gameHeight)
      {
        dragging = true;
        snapMode = !msg.ctrl;
        dragX0 = Clamp(msg.x, 0, gameWidth - 1);
        dragY0 = Clamp(msg.y, 0, gameHeight - 1);
        dragX1 = dragX0;
        dragY1 = dragY0;
      }
      else if (msg.message == WM_LBUTTONUP && dragging)
      {
        dragging = false;
        int x, y, w, h;
        ComputeSelection(snapMode, x, y, w, h);
        if (w < minTplSize || h < minTplSize)
        {
          hasSel = false;
          SetTip("框太小了（%d×%d），最小 %d×%d，请重新框选", w, h, minTplSize, minTplSize);
        }
        else
        {
          selX = x;
          selY = y;
          selW = w;
          selH = h;
          hasSel = true;
          SetTip("选区 (%d,%d) %d×%d，按回车输入名字保存", x, y, w, h);
        }
      }
      else if (msg.message == WM_RBUTTONDOWN)
      {
        hasSel = false;
        SetTip("已取消选区");
      }
      else if (msg.message == WM_KEYDOWN)
      {
        if (msg.vkcode == VK_F9)
          DoGrab();
        else if (msg.vkcode == VK_RETURN && hasSel)
          StartNameInput();
        else if (msg.vkcode == VK_ESCAPE)
        {
          if (hasSel)
          {
            hasSel = false;
            SetTip("已取消选区");
          }
          else
            exitProgram = true;
        }
        else if (msg.vkcode == VK_F1)
          SetTip("F9=抓窗口  拖框=选区  回车=保存  Ctrl+拖=不吸附20×20  右键/Esc=取消选区  Esc两次=退出");
      }
    }

    if (enteringName)
      PollNameInput();

    DrawUI();
    Sleep(10);
  }

  SystemParametersInfo(SPI_SETCURSORS, 0, NULL, 0);//退出时把系统光标恢复回来，防止异常路径残留十字
  closegraph();
  return 0;
}
