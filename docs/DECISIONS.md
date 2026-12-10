# FvmTrack 改造决策记录（DECISIONS）

> 依据：`skill.txt`（Skill：FvmTrack 执行器改造 —— 仅高级任务 + 多标签 + 总控台）
> 基线：`track.h` `version = "v6.7.2"`，`.sln` 四个工程，执行器单文件 36814 行。
> 本文件是第 5 节的落地版本：**凡是与 `skill.txt` 文字不同之处，以本文件的"实测修正"为准，并注明理由。**

---

## 5.1 进程模型：多进程（已定，不讨论单进程多实例）

**决策**：一个标签 = 一个独立的 `轨道执行器.exe` 进程，独立 `--data-root`。

**理由（实测支撑）**：

- `work[]`、`plot[]`、`param[]`、`reserve[]` 是文件作用域全局数组，被 3.7 万行代码**直接**引用（无访问器）。
  改造为实例维度需要触碰几乎每一个函数 —— 等同于重写。
- `Work` 结构体里 `map[596][950]` 一个字段就 566 KB，`work[maxTaskNum]`（15 个）常驻约 8.5 MB 以上；
  多实例在单进程内没有收益。
- 多进程天然获得崩溃隔离：一个实例段错误不会带走其它标签；这正是总控台"某行标红可一键重启"的实现基础。

**代价**：跨实例不能共享内存状态，全部走 IPC（见 5.3）；全局性工作（更新检查、参数迁移）必须唯一化（见 5.5）。

---

## 5.2 标签实现：两阶段

### 阶段一（MVP，本 skill 必做）：伪标签

- 每个实例是**独立顶层窗口**（`EasyXWnd` 类，由 `InitGraphDPI()` 创建）。
- Shell 顶部自绘标签栏；点标签 = `ShowWindow(SW_SHOW)` + `SetForegroundWindow` +
  `SetWindowPos` 把实例窗口摆到 Shell 内容区（不改变父窗口）。
- Dashboard 是壳窗口的"第 0 个标签"。

**为什么先做伪标签**：执行器的整个识别链路依赖 `PrintWindow(hWnd)` 抓自己窗口（`track.h` `WindowToBitmap`）。
`SetParent` 变成 `WS_CHILD` 后，DPI 缩放、焦点、消息循环、`PrintWindow` 都可能异常，
而**截图失败等于整条放卡链路静默失效**，排查成本极高。

### 阶段二（可选，后置）：真嵌入

前置条件（缺一不可，否则不做）：

1. 写一个最小验证程序：`SetParent` 后对 EasyX 窗口调用 `PrintWindow`，与 `SetParent` 前逐像素比对，SSIM/差异率达标；
2. `GetWindowRect`/`ClientToScreen` 在子窗口下仍返回正确坐标（`Lay`/`Click` 依赖它们算屏幕坐标）；
3. DPI 缩放（`WindowScaler`、`mapOffsetY`）在子窗口下不漂移。

**指令**：默认实现阶段一。除非用户明确要求内嵌，不要碰 `SetParent`。

---

## 5.3 IPC：`WM_COPYDATA`（状态/命令）+ 临时文件（大负载）

- 状态上报：子进程 → Shell，`WM_COPYDATA`，JSON，**1 Hz 定时 + 状态突变立即发**，单条 < 8 KB。
- 命令下发：Shell → 子进程，`WM_COPYDATA`，JSON。
- 大块数据（截图/日志）：子进程写 `instances\{id}\share\`，消息只传相对路径，Shell 读完即删。
- 握手：子进程启动带 `--shell-hwnd=0x...`，加载完成后主动发 `hello`；Shell 回 `ack` 并分配显示名。

**为什么不用共享内存/管道**：`WM_COPYDATA` 是 Win32 自带、无需创建命名内核对象（因此不触发 5.6 的登记义务），
与既有 `WM_USER+1/2`（`detect.exe` 通信）风格一致。

**已知代价**：`WM_COPYDATA` 是**同步阻塞**的，Shell UI 线程忙时会把发送方拖慢。
对策见 8.5：Shell 收到即拷贝 + 置脏，250 ms 合并重绘；发送侧用 `SendMessageTimeout`，
超时上限 200 ms，失败不重试（下一拍自然覆盖）。

消息 schema 见 `docs/IPC.md`。

---

## 5.4 数据目录隔离

```
FvmTrack/                        ← Shell 工作目录（安装根）
├─ shell/                        Shell 配置（settings.ini、instances.json）
├─ shared/                       只读共享：资源文件/附加程序/预制轨道/预制列表/用户参数\文本
├─ instances/
│  ├─ 1/  用户参数/ 执行记录/ 自动备份/ 报错信息/ 合成/ 战利品统计/ share/
│  └─ 2/ ...
└─ 轨道执行器.exe                支持 --data-root / --shared-root
```

**落地方式（两层，先兜底再替换）**：

1. **兜底**：Shell 创建 `instances\{id}` 后，对 `shared\*` 的每个一级子目录建 **junction**
   （`cmd /c mklink /J`，不需要管理员权限）。这样**没改到的老代码**用相对路径
   `附加程序\...` 也能命中 `instances\{id}\附加程序` → 实际指向共享只读目录。
2. **替换**：执行器新增 `DataPath()` / `SharedPath()`：

```cpp
// 可写（实例私有）→ g_dataRoot
const char *DataPath(const char *rel);   // "用户参数\\文本\\执行器参数.txt" → "<dataRoot>\\用户参数\\..."
// 只读（全局共享）→ g_sharedRoot（未设时回退到工作目录，保持单实例行为）
const char *SharedPath(const char *rel); // "附加程序\\文本\\..." → "<sharedRoot>\\附加程序\\..."
```

**归类原则**（清单见 `docs/INVENTORY.md`）：

| 归属 | 路径前缀 | 理由 |
|---|---|---|
| 实例私有（`DataPath`） | `用户参数\`（除 `用户参数\文本\` 的公共只读表）、`执行记录\`、`自动备份\`、`报错信息\`、`合成\`、`战利品统计\`、`日志` | 每个实例的参数/备份/日志必须互不覆盖 |
| 只读共享（`SharedPath`） | `附加程序\`、`资源文件\`、`预制轨道\`、`预制列表\`、`用户参数\文本\` 下的关卡表/顺序表 | 全实例同一份，且 P7 要求"只读目录零写入" |
| 程序目录 | `third_party\`、`开发者文件.txt`、`动态验证\` | 随 exe 走 |

**为什么不直接把 exe 复制到每个 instances 目录**：exe 有 15 MB 量级的多份资源依赖，
复制会带来"更新只更新了一份"的经典问题；junction 让所有实例共用同一份 exe 与资源。

---

## 5.5 全局性资源的唯一化

| 动作 | 原位置 | 处理 |
|---|---|---|
| 参数迁移 | `ParameterShifter()`（`main` 开头，`轨道执行器.cpp:36617`） | **Shell 启动时做一次**；子实例带 `--no-migrate` 跳过 |
| 在线更新检查 | `DownloadUpdate`（`LoadAndUpdate` 内，`:36463`） | **Shell 做**；子实例带 `--no-update` |
| 数据包下载 / 字典树重建 | `LoadImageAndText` 内 `BuildTrie`（`developerMode`） | Shell 做；子实例带 `--no-dict-rebuild` |
| 门票/关卡/强化卡/宝石/自定卡 | `main` 开头 `LoadTicket/LoadNormalLevel/LoadLevelTable/LoadTrie/LoadSupply/LoadJewel` | **允许每实例各自载入**（只读，无竞争） |
| `detect.exe`（验证码） | `verifyMode` 分支（`:36744`） | 见 8.3：先做多开实验，不支持则 Shell 托管单例 |
| 用户截图校验 `UpdateUserShot` | `LoadImageAndText` | 只读；多实例重复校验无害，保留 |

**实测补充**：`buildTrie` 只在 `developerMode`（上级目录有 `开发者文件.txt`）时执行，
用户模式走 `LoadTrie()` 读现成的 `附加程序\字典树.dat`，因此"字典树重建"在发布形态下不存在竞争 ——
`--no-dict-rebuild` 仍然提供，用于开发者模式下多实例同时启动的场景。

---

## 5.6 互斥锁分级（**实测修正**：与 skill.txt 假设不同，必须按本表执行）

### 关键实测结论

`grep -n "CreateMutex" 轨道执行器/轨道执行器.cpp` 的结果表明：

- **15 个任务锁**（`hMutexLoot/Prop/Invitation/UserImage/SaveParameter/LoadList/SaveList/Track/Tray/Data/EnterServer/Charge/Level/SolveVerify/ReleaseVerify/Start`）
  以及每个列表一个的 `plot[list].hMutexRefreshLog`，**全部**是
  `CreateMutexA(NULL, FALSE, NULL)` —— 第二参数 `NULL` 表示**匿名、进程内**线程锁。
- 全仓 **没有** `CreateEvent` / `CreateSemaphore` / `CreateFileMapping`（0 处）。
- 唯一**跨进程命名对象**是 `CheckMultipleRunning` 里的 `ACTUATOR_%s`（`轨道执行器.cpp:36569`），
  名字取程序所在文件夹名。

也就是说：**skill.txt 第 8.1 条担心的"全局互斥锁漏改导致第二个实例起不来"在本仓库不存在** ——
匿名互斥量按进程隔离，两个实例天生互不阻塞。真正会拦第二个实例的只有 `ACTUATOR_<folder>`。

因此本项目的锁分级不是"改名"，而是"**登记 + 保留语义 + 只改一处**"：

### G 类（全局唯一，保留原名）

| 名字 | 位置 | 语义 | 备注 |
|---|---|---|---|
| `ACTUATOR_<execDirName>` | `CheckMultipleRunning`，`:36569` | 同一实例目录不可重入 | P2 改为按 `--instance-id` 判定，**保留**这个兜底（无参数运行时仍按目录名） |

### I 类（实例级，进程内匿名锁，**不改名**）

| 全局变量 | 保护对象 |
|---|---|
| `hMutexLoot` | 战利品统计文件 |
| `hMutexProp` | 道具/卡片数据库 |
| `hMutexInvitation` | 邀请 |
| `hMutexUserImage` | 用户截图 |
| `hMutexSaveParameter` | `SaveParameter` |
| `hMutexLoadList` / `hMutexSaveList` | 列表读写 |
| `hMutexTrack` | 轨道文件读取 |
| `hMutexTray` | 承载轨道读取 |
| `hMutexData` | 强化历史数据 |
| `hMutexEnterServer` | 进服 |
| `hMutexCharge` | 日氪 |
| `hMutexLevel` | 等级信息 |
| `hMutexSolveVerify` / `hMutexReleaseVerify` | 验证码识别/输入 |
| `hMutexStart` | 任务启动 |
| `plot[list].hMutexRefreshLog` | 每列表的刷新日志 |

**这些锁跨进程保护的是"文件"，所以 P2 里真正需要的是"文件不共享"**：
只要 `--data-root` 隔离到位（每个实例一个 `用户参数\`），这些匿名锁保持原样即可，
不新增任何命名对象。**这是本项目相比 skill.txt 预期最大的简化点。**

### X 类（实例内 1P/2P 同步屏障，**不得跨实例**）

`reserve[].arriveRefresh` / `finishRefresh` / `finishBind` / `isTaskStarted_Confirm` 等
是 `plot[].advance[]` 里**同一实例的 1P/2P 之间**的同步位（`StartQuest` 用 `Sleep(50)` 轮询，
`StartTask` 两侧线程互等），没有内核对象。改造时**不许**把它们提升为跨进程/跨标签同步，
否则两个标签会互相等待死锁（8.6）。

### 登记义务（skill.txt 第 4.5 条）

任何**新增**的命名内核对象（Mutex/Event/Pipe/Mapping）都必须先在本表登记。
本项目**预期新增 0 个**：实例唯一性用 `ACTUATOR_<id>`（改名自现有命名锁，见 G 类），
IPC 用 `WM_COPYDATA`，大块数据用文件。

---

## 5.7 配置与状态落盘（新增决策）

| 文件 | 位置 | 内容 |
|---|---|---|
| `shell/settings.ini` | Shell 私有 | Dashboard 列宽、窗口位置、排序键、上次实例数 |
| `shell/instances.json` | Shell 私有 | 实例注册表（id、displayName、lastPid、lastStartedAt） |
| `instances\{id}\用户参数\文本\执行器参数.txt` | 实例私有 | 原执行器参数（结构不变，仅去掉普通任务段） |

`instances.json` 是 P6"孤儿实例接管"的唯一依据：Shell 启动时枚举 `instances\*` 与此文件比对。

---

## 5.8 版本与兼容

- 执行器版本号、`versionString` 格式**不变**（`轨道执行器%s by -云涛晓雾- 所属文件夹：%s`），
  标题追加 `[实例 n]` 由 Shell 通过 `SetWindowText` 或新增 `--instance-id` 自行拼接，
  不改 `sprintf_s(wndTitle, versionString, ...)` 的格式串语义（`CheckMultipleRunning` 用它 `FindWindow`，
  改了会让"重复启动→激活已有窗口"失效）。
- 轨道文件、列表文件、参数文件**格式全部不变**，旧 `用户参数` 目录可直接被 `instances\1\用户参数` 沿用（见 `docs/MIGRATION.md`）。

---

## 5.9 P2 实测修正（实现后回填，均为踩坑结论）

### (1) `--shared-root` 必须指向**执行器工作目录**，不是仓库根
共享只读资源（`附加程序` / `预制轨道` / `预制列表` / `资源文件` / `用户参数`）都挂在
`轨道执行器\` 之下，仓库根只有源码工程。若把 `--shared-root` 指向仓库根：
`mklink /J` 依然返回 0（Windows 建联接**不校验目标存在**），但生成的是**悬空联接**，
`CheckAppendix` 随即弹「缺少依赖文件（夹）：[附加程序\文本\最优强化方案.txt]」。
判据：`instances\<id>\附加程序` 的 `LinkType=Junction` 且 `FileExist("附加程序\文本\最优强化方案.txt")=true`。

### (2) 命令行里拼路径**不要用 `sprintf("%s\名字")`**
带反斜杠的格式串在多次转义（生成脚本 → 源码 → CRT）中极易塌缩成单反斜杠，
此时 `"...\轨道执行器"` 变成了 `"...轨道执行器"`；更糟的是当路径**以反斜杠结尾**时，
`\"` 会被 MSVC 的 argv 解析当成**转义引号**，后面的 `--shell-hwnd` 全部被吞进上一个参数。
现象：子进程把 `--shared-root` 收成 `D:\...\FvmTrack-main轨道执行器" --shell-hwnd 3213732 --no-update`。
规避：用 `sprintf("%s", dir)` + `strcat(dir, "\\")` + `strcat(dir, name)`，或直接用 `JoinPath()`。

### (3) 实例数据目录默认落在 `%LOCALAPPDATA%\FvmTrack\data\instances\<n>`
部署目录因此**零写入**（除 `instances\` 兜底，且 Shell 会显式传 `--data-root` 从而完全不建）。
`--data-root` 缺省（只给 `--instance-id`）时退回 `<shared>\instances\<n>`，用于便携模式。

### (4) 私有目录首次播种用 `xcopy /E /I /Y /Q /H`
七类私有目录（`用户参数`/`执行记录`/`自动备份`/`报错信息`/`合成`/`战利品统计`/`日志`）
只播种一次（目录不存在时）；之后完全本地化。若历史目录是 junction，先 `RemoveDirectoryA`
摘掉链接（不删源）再建真目录，避免"播种写回共享目录"。

### (5) FvmTrackShell 工程
- 路径：`FvmTrackShell\FvmTrackShell.vcxproj`，GUID `{7C1F4B22-9D3E-4A55-B0A1-6E2D8C24F7D1}`，已加入 `轨道编辑器.sln`。
- 纯 Win32（**不依赖 EasyX**），`CharacterSet=MultiByte`（与执行器一致，便于 GBK 路径直通），
  `SubSystem=Windows` + `EntryPointSymbol=mainCRTStartup`（保留 `main(argc,argv)` 形式）。
- 职责：`CreateProcessA` 拉起 N 个 `轨道执行器.exe`、`RegisterWaitForSingleObject` 监听退出、
  退出即回收句柄并刷新界面；关闭窗口时先 `WM_CLOSE` 子进程，4 秒未退再 `TerminateProcess`。
- 配置：`shell\settings.ini` 的 `[shell] instanceCount=` / `autoStart=`。
- **禁止**：Shell 不读写子进程内存、不做画面抓取（P5 的全部状态来自 IPC 或进程粗粒度信息）。

---

## 5.10 【方向修正】废弃 FvmTrackShell，标签栏画进执行器窗口

用户决定（原文）：「错了，是在轨道执行器的上方直接加标签栏」，随即在三选一里选了
**「画在执行器窗口内，彻底去掉壳程序」**。因此：

- `FvmTrackShell\` 工程已从 `轨道编辑器.sln` 移除并删除，5.9(5) 的规格作废，仅留作历史记录。
- 标签栏成为执行器窗口自身的一部分：客户区加高 `tabBarHeight = 38`（逻辑像素），
  内容区靠 `setorigin(0, tabBarHeight * ratio)` 整体下移，原有坐标一个都不用改。
- 关键实测结论：EasyX 的 `setorigin` **按物理像素生效、不随 `setaspectratio` 缩放**
  （`physical = logical * aspect + origin`）。所以 origin 必须写 `tabBarHeight * ratio`，
  而标签栏内部绘制前临时 `setorigin(0, 0)`、画完恢复。
- 由此带来的三处配套改动（缺一个就会错位）：
  1. `InitGraphDPI()` 的高度要 `wndHeight + tabBarHeight`，`imageBackup` 同步 `Resize`；
  2. 三个 `Repaint*` 备份图像前 `setorigin(0, 0)`，备份完恢复；
  3. `AdjustZoom()` 里 `Resize` + 备份图尺寸都要带上 `tabBarHeight`。

## 5.11 标签栏交互

- 标签序号 `0 = 总控台`，`1..n = 实例`，`n+1 = 加号`；实例数存 `<共享目录>\instances.ini`（`count=`）。
- 点击别的实例标签**不切换本窗口内容**，而是 `PostMessage(HWND_BROADCAST, 注册消息)` 请那个实例
  自己 `ShowWindow(SW_RESTORE) + SetForegroundWindow`。理由：跨进程改不了别人的绘制状态。
  实测系统前台锁会拒绝自动化的 `SetForegroundWindow`（真实用户点击才可靠），已知并接受。
- 右键实例标签 = 关闭该实例（发 `100 + n` 命令，目标实例自己 `WM_CLOSE`，走优雅退出）。
- 实例存活判定：`<共享目录>\instances\<id>.pid` + `OpenProcess` 试探；退出时 `ExitActuator` 注销 pid。
- `--single` 保留 P1 之前的单实例行为（不画标签栏、不读 instances.ini），用于排障。

## 5.12 总控台：为什么是自绘表格而不是列表控件

EasyX 只有即时绘制，没有控件；引入 Win32 子窗口控件会和 `PrintWindow` 抓取、DPI 缩放、
双缓冲备份图冲突（P3 已经因为原创原点偏移踩过一次）。所以九列表格全部用
`solidrectangle` + `outtextxy` 自绘：行高 32、斑马纹、表头吸顶、点击热区用同一套几何函数
（`GetDashboardColumns` / `GetDashRowButtonRect` / `GetDashGlobalButtonRect`）算出来，绘制与命中判定
共用一份坐标，避免"画的地方点不到"。

- 列宽存在 **`<共享目录>\总控台.ini`**（`colTask/colLevel/colWave/colEnergy/colProgress/colError`），
  没用 `shell/settings.ini`：壳程序已经废弃，而列宽是"人看表格"的偏好，放共享目录让所有实例一致。
- `colError=0` 表示「最近错误」列自适应剩余宽度（默认行为）；拖动只允许第 2~6 列。
- 错误流最多 100 条、最新在上、同一条连续重复只累加 `×N`（第 3 次起状态点转红「连续出错」）。

## 5.13 没有游戏客户端时怎么验收 UI

本机无客户端，无法跑真实一局。为验收渲染，执行器带一个隐藏开关 `--dash-demo`：
灌入 8 行演示状态（运行中/已暂停/出错/连续出错/空闲）与 6 条错误记录，并跳过状态上报线程。
它是**只读的演示数据**，不影响真实路径；正式使用不要带这个参数。

## 5.14 P6 物理删除的范围

P1 只做"不可达化"，P6 才真删。已删除：

| 符号 | 行数 | 为什么可以删 |
| --- | --- | --- |
| `EditParameter()` | 242 | 普通任务模态主循环，`main` 已不再调用 |
| `RepaintParameter()` | 25 | 只被 `EditParameter` 与 `ShotActuator` 的 `mode==1` 分支调用 |
| `ViewParameter()` | 231 | 只被 `RepaintParameter` 调用（普通任务整页 UI） |
| `ShotActuator()` 的 `mode==1` 分支 | - | `mode` 恒为 2，分支不可达；报错截图只留「高级任务.png」 |

**保留**（并说明理由）：

- `StartTask` / `StartQuest` / `GetTask` / `reserve[]`：高级任务也用（`StartList` → `StartQuest` → `StartTask`）。
- `param[]`、`Plan`、`state[]`、`plot[]` 等数据结构：高级任务共用。
- `GrabTag`/`DeleteTag`/`IsHall*` 等大厅句柄工具：仍被高级任务的进服/刷新路径调用。
- `track.h`：一行未删（skill 硬约束）。

## 5.15 排序、定位、标签关闭为什么不用模态框

| 需求 | 做法 | 原因 |
| --- | --- | --- |
| 表头排序 | 点表头切换 `g_dashSortKey`（0=实例 / 1=状态 / 2=最近错误），只重排 `g_dashOrder[]` | 行内按钮命中复用同一数组，排序后不会点错行 |
| 排序指示 | 表头右侧手绘 `▲/▼`（`POINT arrow[3]` + `solidpolygon`） | EasyX 无 `filltriangle`；用 EasyX 的 `outtextxy` 打箭头字符会因 GBK 字体缺字形变成方块 |
| 错误流定位 | 点错误行 → `ActivateInstanceWindow(instanceId)`，对方收到 `focus` 后切回任务列表并置顶 | 跨进程无法直接改别人界面，只能"请对方自己切" |
| 关闭实例标签 | **二次右键**（3 秒内再右键才真关），期间标签红底显示「再右键关闭」 | 原实现用 `MessageBoxA` 在 `WM_RBUTTONDOWN` 里弹模态框，阻塞消息循环；脚本化点击无法应答，实测留下 5 个悬空对话框。改成非模态的"二次确认"后，确认逻辑留在消息循环内 |
| 已退出实例 | 状态列红「已退出」，操作列变「重启」，点它 `CreateProcess` 起新进程并复用同一 `--data-root` | 强杀后数据目录要保持原样，不能新建目录 |

## 5.16 「缺少依赖文件（夹）」弹框的真正根因（P2b/P2c/P2d）

现象：从 `轨道执行器\x64\Release` 启动实例后，每个实例都弹一次 `缺少依赖文件（夹）` 对话框后退出。

定位过程（值得记下来，因为两个错误假设都差点被当成结论）：

1. 第一反应是 `用户参数\强化方案` 缺失（`LoadData()`，`轨道执行器.cpp:3413`）→ 加了 P2b `EnsureWritableFolders()` 建 12 个目录，**没修好**。
2. 于是怀疑工作目录不对 → 在 `LoadData()` 里临时写日志，结果 `exist=1`，全对。
3. 第 3 步才想到：**对话框里的中文在 GBK 控制台下读出来是乱码**，我一直把 `清理背包` 误读成了 `强化方案`。
   在 `track.h:2452 ReportMissingFile()` 里临时加日志后，真相一行就出来了：

   ```
   [missing] path=用户参数\清理背包 cwd=...\instances\1
   ```

真正缺失的是 `用户参数\清理背包` 与 `用户参数\角色名`——它们由 `LoadUserShotToTemp()`
（`轨道执行器.cpp:785`，启动早期）检查，上游发行包自带空目录，纯源码拷贝没有。

修法：

- `EnsureWritableFolders()` 的目录表补齐到 14 项（新增 `清理背包`、`角色名`），
  在 `PrepareInstanceDirectory()` 末尾与单实例启动路径上各调一次。
- P2c 加了 `DetectSharedRootFrom()`：从 exe 所在目录向上最多 5 级找含 `附加程序` 的目录，
  避免 `--shared-root` 缺省时指向 `x64\Release` 导致 junction 全悬空。
- P2d 回滚了两处临时日志（`LoadData`、`ReportMissingFile`），**`track.h` 恢复为原样**。

结论：这类弹框不要靠"猜文案"，先给 `ReportMissingFile()` 加一条带 `path + cwd` 的日志再跑。

## 5.17 排序的两个坑（都踩过）

1. **`compare` 漏了 key==0 的分支**：`BuildDashboardOrder()` 里 `int compare = 0;` 只给 key==1/2 赋值，
   按实例号排序时 `compare` 恒为 0，`needMove = otherValue > 0` 永远成立 → 每个元素都被顶到最前，
   升序被排成降序。修法：补 `else { compare = current; }`。
   教训：插入排序的"比较值"必须在所有 key 分支里都赋值，不能依赖初值。
2. **三角指示方向**：`POINT arrow[3]` 手绘时先写的是"顶部为底、尖朝下"，与 `g_dashSortAsc` 语义相反。
   已改为「尖朝上=升序、尖朝下=降序」，实测点击后 `▲/▼` 与行序一致（`shot_p5b_sort3.png`）。

## 5.18 从「解决方案输出目录」启动也要能跑（P2d 收尾）

`轨道编辑器.sln` 的四个工程都没有写 `OutDir`，用的是默认 `$(SolutionDir)$(Platform)\$(Configuration)\`，
所以**执行器有两个产物**：

- 编 sln → `FvmTrack-main\x64\Release\轨道执行器.exe`（同级没有 `附加程序`）
- 编单个 vcxproj → `轨道执行器\x64\Release\轨道执行器.exe`（cwd 执行器目录，资源齐）

旧版要求"cwd 必须是 exe 所在目录"，于是从 sln 产物启动必然缺 `附加程序\文本\最优强化方案.txt`。P2d 的修法：

1. `DetectSharedRootFrom()` 增加**第二轮探测**：除了向上找 `附加程序`，还找 `current\轨道执行器\附加程序`
   （覆盖"输出在仓库根、资源在 `轨道执行器\` 子目录"这种布局）。
2. 单实例/非 `--data-root` 路径在 `main` 里**显式 `SetCurrentDirectoryA(g_sharedRoot)`**，
   所以从任意目录双击都能跑（工作目录不再靠用户摆正）。
3. 验证：`cd x64\Release && .\轨道执行器.exe --no-update --single` → 0 个对话框、1 个进程、界面正常
   （截图 `shot_solution_dir.png`）。

坑：验证时用的是 **sln 旧产物**，改了源码只重编 vcxproj 不会更新它，
现象是"明明改了还是弹框"。改完要么编 sln，要么把新 exe 复制过去——别把旧二进制的行为当回归。


## 5.19 P6b：生命周期日志、关闭兜底、孤儿接管、未知状态、右键菜单、--migrate

### 为什么要生命周期日志
多实例跑起来以后，"这个进程是谁启动的、为什么没了"是第一个要回答的问题。总控台只显示当下，
历史必须落盘。选 `<共享目录>\instances\lifecycle.log` 而不是每实例一个文件：
因为大部分事件（请求关闭、强制结束、接管）都是**别人对我做的事**，写在事件发生地才查得快。

格式固定一行：`[hh:mm:ss] 实例N 动作 pid=发起者`。动作词表很小：
`退出` `请求关闭` `已关闭` `关闭超时，已强制结束` `重启` `接管孤儿实例` `迁移完成` `迁移跳过：…` `--migrate 完成`。

### 关闭兜底为什么是 5 秒
`RequestInstanceClose` 广播 `100+id`，对方收到后走自己的 `ExitActuator`（保存列表、释放锁）。
正常情况下 <1 秒就退了。5 秒是给"卡在 GetCombatInfo 的 SendMessage 里"这类情况留的余量，
超时就 `TerminateProcess`——**杀之前必须确认 pid 没变**，因为用户可能正好点了重启，
新进程继承了同一个 `N.pid`，照着编号杀会误杀新进程（这个 bug 实测出现过一次）。

### 孤儿为什么只让实例1 接管
四个实例都会跑 `AdoptOrphanInstances`，如果都接管，日志里同一条事件会被写四遍，
实例数还会被来回改写。加一条 `if (g_uiSelfId != 1) return;` 就够了。

### 未知状态
`ReceiveStateJson` 先校验 `"v" == 1`，不合法就把该实例标成 `unknown`，总控台画灰色 `?`。
这样老版本执行器（或第三方伪造的 WM_COPYDATA）不会把表格搅乱，也不会读到未初始化的字段。

### 右键菜单为什么自绘
用 `TrackPopupMenu` 会进模态消息循环，和 EasyX 的自绘消息泵打架（右键标签那次已经踩过
`MessageBoxA` 阻塞的坑）。所以菜单就是一个 `g_dashMenuVisible` + 矩形命中判定，
`DrawDashboard` 最后画一层，点击先进 `HandleDashboardMenuClick`，点外面等于取消。
六项：开始 / 暂停 / 停止 / 重启 / 移除 / 打开数据目录；「移除」是红字，因为它会少一个标签。

### --migrate
`Shell 首次启动自动执行` 在 P3 之后已经没有 Shell 了，于是改成执行器自己的开关：
`轨道执行器.exe --migrate` 会把共享 `用户参数` 播种到 `instances..N\用户参数`，已存在的跳过，
结果写进 lifecycle.log，完成后直接 `exit(0)`（不打弹窗，免得卡住自动化）。
第一次启动时不带 `--migrate` 也会因为 `EnsureWritableFolders` 把空目录补齐，两条路互补。

## 5.20 P8：从「四个窗口」改成「一个窗口 + 标签切换」

**问题**：P3 的标签只做 `ActivateInstanceWindow()` 广播——请对方自己 `ShowWindow(SW_RESTORE)` +
`SetForegroundWindow`。Windows 的前台锁会拒绝非真实输入（脚本 `PostMessage`、后台进程），
于是用户看到的是"点了标签没反应、桌面还摆着四个窗口"。

**候选方案**

| 方案 | 结论 |
| --- | --- |
| 广播 + 让对方前置 | ✗ 前台锁不可控，实测无效 |
| `SetParent` 内嵌子窗口 | ✓ 采用 |
| 单进程多实例（`work[]` 加实例维度） | ✗ skill 明令禁止；`work[]` 是 0.3 MB 的全局裸数组，实例化等于重写执行器 |
| 用 DWM Thumbnail 只做"缩略图预览" | ✗ 只能看不能操作 |

**做法**：宿主 = 实例 1，子实例带 `--embedded` 启动，client 区等于内容区（无标签栏、无边框），
宿主每秒 `ServiceEmbedding()` 把它们的窗口 `SetParent` 进自己客户区、贴在标签栏下面并隐藏；
点标签就是 `HideAllChildWindows()` + 显示目标窗口。

**踩到的两个坑（都会让内容整体下移 39~47 px，看起来像"嵌歪了"）**

1. `g_tabLogical = 0` 必须在 `ParseInstanceArgs()` 里就设好。`initgraph()` 是**按当时的
   `wndHeight + g_tabLogical` 建窗口**的，晚了就永远多出 47 px 的空白区。
2. 子窗口自己也要去掉 `WS_CAPTION/WS_THICKFRAME`（在 `InitGraphDPI()` 之后做一次
   `SetWindowLongA` + `SWP_FRAMECHANGED`）。只靠宿主 `SetParent` 后改样式，客户区仍按旧 frame
   计算，会残留 16×39 的偏移——表现为标签栏下方一条黑边、内容往下掉。

**为什么保留多进程**：每个实例仍各自持有自己的 `work[]/plot[]/param[]`，互不干扰；
一个实例崩了（或被杀）只影响它自己，总控台还能「重启」。这与 skill §5.1 的多进程决策一致。

**代价**：跨进程 `SetParent` 会把两个进程的输入队列绑在一起，一方卡死（`NtSuspendProcess` 那种）
另一方点它也会跟着等；这是已知取舍，换来的是零架构改造。

### 5.21 切换标签时闪烁：三处原因逐个修（P10 / P10b）

用户反馈「点实例2 会闪烁，总控台和实例2 来回切换，一秒七八次」。原因不是一个，而是三个叠在一起：

| # | 原因 | 表现 | 修法 |
|---|---|---|---|
| 1 | `SwitchToInstance()` 切到别的实例时**没有把 `g_isDashboard` 置 false** | 父窗口一直画总控台，子窗口同时画自己的界面 → 每秒交替七八次，就是用户看到的"来回切" | 切页时先 `g_isDashboard = false;` |
| 2 | 宿主窗口没有 `WS_CLIPCHILDREN` | 父窗口绘制时覆盖子窗口区域，实例1 的列表会"透"到实例2 页面上 | 宿主加 `WS_CLIPCHILDREN`，子页加 `WS_CLIPSIBLINGS` |
| 3 | `RepaintAdvance()` 无条件整帧重画（含内容区） | 每帧都把子页盖一遍 | 子页可见时父窗口只填底色 + 画标签条（`IsChildPageShowing()`） |

**切换顺序也改了**：原来先 `HideAllChildWindows()` 再显示目标页，中间有一帧谁都没画 → 空白闪一下；
现在先把新页摆好并 `ShowWindow(SW_SHOW)`，再隐藏其它页。

**验证（用 `FVMT_REPAINT_LOG=1` 记整帧重绘次数，`%TEMP%vm_repaint.log`）**：

| 场景 | 修前 | 修后 |
|---|---|---|
| 总控台静置 5 秒 | 每秒 7~8 次（与子页交替） | 8 次 / 5 秒（内容真变了才画） |
| 切到实例2 后静置 5 秒 | 每秒 7~8 次 | **0 次** |
| 切回总控台 | — | 4 次 / 2 秒（恢复刷新） |

另外用屏幕 DC 抓帧复核：实例2 页面静置 4 秒，帧间差异 0.06%（只有鼠标），说明没有重画抖动。

**P10b 顺带修掉的两个连带 bug**

1. **宿主把自己嵌进自己**：`instances/<id>.pid` 是上一次运行的残留，Windows 把同一个 pid 复用给
   本次宿主，`FindInstanceWindow(旧 pid)` 于是找到宿主自己的窗口，`SetParent` 到自身后主窗口从桌面消失。
   四道防线：启动时删 2..n 的残留 pid（`DeleteFileA`）；`FindInstanceWindow` 拒绝自己的 pid；
   `ServiceEmbedding` 跳过 `pid == GetCurrentProcessId()`；`EmbedChildWindow` 校验标题里带 `[实例 N]`。
2. **子实例一启动就退出**：看门狗原本「没有父窗口就退出」，但子进程从启动到被 `SetParent` 之间
   有一秒空窗，于是随机自杀（`lifecycle.log` 里表现为「实例3 退出」后紧接「实例3 嵌入窗口」）。
   改成 `g_embeddedHadParent` 标记：只有**确实被嵌入过**、父窗口又消失了才退出。

## 5.22 P11：真单进程 —— 标签就是进程内的「高级任务列表」

**为什么推翻 P2~P10 的多进程方案**

用户的话点破了问题：「你做的是分开启动的，很割裂」。回读原版代码才发现，
执行器**本来就支持一个进程里同时跑 5 个高级任务列表**：

| 事实 | 位置 |
|---|---|
| 列表数 5，任务槽 = `taskNum + list*2` | `轨道执行器.cpp:104-105`、`:4797 GetTask(list)` |
| 每个列表一个执行线程 `StartList(void *vpList)` | `:33030` |
| 每个任务槽一个 `StartTask` 线程 | `:32113` |
| `plot[listNum]`、`work[maxTaskNum]`、`state[maxTaskNum]`、`reserve[maxTaskNum]` 早就按列表/任务分开 | `:1263`、`:3576-3582` |
| `IsAnyTaskRunning()` 只在关窗确认里用，**不阻止第二个列表启动** | `:36973` |

也就是说：多进程、`instances` 目录、pid 文件、junction、`WM_COPYDATA`、
`SetParent` 内嵌、看门狗——全部是为一个并不存在的问题付的代价，
而它正是"割裂感"和"闪烁"的来源（两套界面同时往同一块屏幕画）。

**P11 的做法（`docs/_patch_p11.py`，19 处替换）**

| 旧（多进程） | 新（单进程） |
|---|---|
| 标签 = 执行器进程 | 标签 = 进程内的高级任务列表（`listNum = 5`） |
| `SwitchToInstance(id)` 显示/隐藏子窗口 | `SwitchToList(list)`：只改 `curList` + 高亮 + 重画 |
| `g_states[]` 靠对端 `WM_COPYDATA` 上报 | `RefreshLocalStates()` 每秒扫 `plot[]/state[]/work[]` 填 `g_states[]` |
| `SendCommandTo` 找窗口发消息 | `HandleCommandFor(list, cmd)` 本地启停 |
| 「全部开始/停止」广播 `HWND_BROADCAST` | 对 5 个列表循环 `HandleCommandFor` |
| `BuildStateJson(curList)` | `BuildStateJsonFor(list)`，`BuildStateJson` 变成薄封装 |
| `--instance-id/--data-root/--embedded` 切目录 | 一律 `g_singleMode = true`，单目录 |

- 状态字段派生完全沿用原来的 `BuildStateJson`（`status/level/wave/progress/energy` 的口径没变），
  所以总控台表格里显示的内容和以前多进程上报的一模一样。
- 顺手修掉一个原有隐患（【P11c】）：`RepaintAdvance` 的整屏 `solidrectangle` 沿用上一帧的填充色，
  如果上一帧最后画的是绿色按钮，这一帧整屏会刷成绿色；现在每帧显式 `setfillcolor(defaultFillColor)`，
  `DrawDashboard()` 也自己设底色。

**验证**

| 项目 | 结果 |
|---|---|
| 进程数 | 1（`tasklist` 里只有一个 `轨道执行器.exe`） |
| 顶层窗口 | 1 个 `EasyXWnd`，尺寸 1726×1017 |
| 标签栏 | 总控台 + 高级任务0..4，共 6 个，无「＋」 |
| 点标签 | `列表路径` 跟着变（高级任务2.txt）、左侧列表名变、右上「列表 3 / 5」 |
| 总控台 | 5 行、状态/关卡/波次/能量/进度全部来自内存，空闲时 4 秒帧间差异 **0.00%**（不重画 = 不闪） |
| 全部停止 / 清理错误 | 不崩、进程数仍是 1 |

截图：`docs/shot_p11_task.png`、`docs/shot_p11_list2.png`、`docs/shot_p11_dash.png`、`docs/shot_p11_buttons.png`。

**尚未验证**：两个列表真并行跑（需要游戏账号，怕打扰用户正在进行的对局）；
并行时的 `curList` 争用（理论上 `plot[]` 都是按 list 索引，`curList` 只用于绘制与点击，
但 `SaveList(curList)` 这类调用点需要再审一遍）。

## 5.23 P12：列表数量 1..8 可增删 + 「复制到」

**需求**（用户原话）：「总控台要可以添加和关闭任务；添加一个 复制到 的功能，点击后弹出可以将该窗口高级任务复制到指定窗口的，替换到赞赏作者的按钮位置」。
追问后确认：① 列表数量「1-8 随意增减」；② 复制「只复制勾选，并让我选覆盖还是追加」。

**为什么不是"运行时可变的数组"**

`listNum` 原本是 `const int`，被 3 个数组的维度用到：

| 位置 | 原写法 | 改法 |
|---|---|---|
| `轨道执行器.cpp:981` | `COLORREF head[listNum][2][headHeight][headWidth]` | `head[maxListNum]` |
| `轨道执行器.cpp:982` | `bool headExist[listNum][2]` | `headExist[maxListNum]` |
| `轨道执行器.cpp:1263` | `Plot plot[listNum]` | `plot[maxListNum]` |
| `轨道执行器.cpp:105` | `maxTaskNum = taskNum + listNum * 2` | `taskNum + maxListNum * 2` |

所以改成「槽位上限 `const int maxListNum = 8` + 运行时 `int listNum = 5`」：
数组按上限开（多占 3 个槽位的 `Plot`，每个 `Plot` 里最大的是 `contestAdvance[tournamentNum][maxAdvanceNum]`，
但 `Plot` 只有 8 个，可接受），循环一律用运行时 `listNum`，行为与原来一致。

**数量落盘**：`用户参数\列表数量.txt`（一个整数，clamp 到 1..8）。启动时在填 `advancePath` 之前
`listNum = LoadListCount();`，否则会按 5 去循环而只加载 5 个列表。

**添加**：`AddList()` —— 清空 `plot[listNum]`、按序号挂 `用户参数\自制列表\高级任务N.txt`、
`param/state/work/reserve` 清零、`listNum++`、落盘数量、立刻 `SaveList(新列表)` 生成文件、
`RefreshLocalStates()`、`SwitchToList(新列表)`。拒绝条件：已到 8 个、或有列表正在跑。

**关闭**：`CloseList(list)` —— 拒绝条件：只剩 1 个、或该列表及其后面的列表有在跑的。
做法是把 `list+1..listNum-1` 的 `plot` 与对应两个任务槽的 `param/state/work/reserve` 整体上移一格
（`monitor` 清零，因为里面是窗口句柄），然后按新序号重挂 `advancePath` 并全部 `SaveList`，
最后删掉尾部那个多出来的 `高级任务N.txt`。选"上移"而不是"留空洞"，是为了让标签序号连续、
文件序号也连续，用户看到的永远是 高级任务0..N-1。

**复制到**：`upperSettings[4]` 由「赞赏作者」改成「复制到」（`area == 204` → `OpenCopyPanel()`；
`PraiseAuthor()` 函数保留未删，符合 §4 的"先藏入口、不物理删除"）。
面板是自绘的（`DrawCopyPanel()` + `GetCopyPanelCode()` + `HandleCopyPanelClick()`），不弹模态框，
避免阻塞消息泵。面板里列出除当前列表外的所有列表、每行显示"现有 N 条，将复制 M 条"，
下方「覆盖 / 追加」二选一，再「确定 / 取消」。`ApplyCopyTasks()` 只搬 `isSelected` 为真的条目，
覆盖时先 `dst.advanceNum = 0`，追加时先查 `dst.advanceNum + count <= maxAdvanceNum`。

**点击独占**：面板打开时，`EditAdvance()` 的点击循环用
`if (g_copyPanelOpen && lastClickMessage > zero) { ... HandleCopyPanelClick(...); }`
挡在最前面，不让点击漏到下面的按钮判定里；点面板外区域等于取消。

**同时修掉的两个真 bug**

| 现象 | 根因 | 修法 |
|---|---|---|
| 总控台所有点击整体偏上 38 逻辑像素（点「添加列表」点到表头、点行按钮点到上一行） | `WM_LBUTTONDOWN` 里总控台分支 `logicalY = yPos / ratio`，但绘制原点被 `setorigin(0, g_tabLogical * ratio)` 下移过；内容区那条路径有 `yPos -= tabHeightPixel;`，总控台分支漏了 | `logicalY = (int)((yPos - tabHeightPixel) / ratio + 0.5)`（`轨道执行器.cpp:38294` 附近） |
| 「添加列表」画出来了但点不动 | 点击循环仍写死 `for (int index = 0; index < 4; index++)`，只判了前 4 个按钮 | 改成 `< 5`（`轨道执行器.cpp:36564`） |

**验证**

| 项目 | 结果 |
|---|---|
| 添加列表 | 5→6：标签多出「高级任务5」、生成 `高级任务5.txt`、`列表数量.txt`=6 |
| 关闭列表 | 6→5：标签少一个、尾部 `高级任务5.txt` 被删、`列表数量.txt`=5 |
| 复制到 | 面板列出 高级任务1..5；选 高级任务5 + 覆盖 + 确定 → `高级任务5.txt` 从 0 条变 10 条，重启后仍在 |
| 重启保持 | `列表数量.txt`=6 时重启，标签直接是 高级任务0..5 |

截图：`docs/shot_p12_dash.png`、`docs/shot_p12_add.png`、`docs/shot_p12_close.png`、
`docs/shot_p12_copy.png`、`docs/shot_p12_copied.png`。


---

## 5.24 P13：从「1」改版移植秒杀（内存补丁）

### 为什么先做逆向，而不是照抄界面

`1\轨道执行器.exe` 里没有任何源码，`附加程序` 下也没有特征码文件，说明
秒杀用的特征码与补丁字节是写死在 exe 里的常量。动手写代码前先把它挖出来：

- PE：x86，ImageBase `0x400000`，`.rdata` VA `0x9B000`。
- 站点名连续存放：`普通秒杀` RVA `0xA9A1C`、`浮空BOSS秒杀` `0xA9A28`、
  `特殊BOSS秒杀A` `0xA9A38`、`特殊BOSS秒杀B` `0xA9A48`。
- 引用它们的是 `0xA8A90` 起的**结构数组，每项 0x20 字节**（代码里
  `mov eax,edi; shl eax,5; add eax,4AA490` 反证了 32 字节步长）：

  | 偏移 | 含义 | 普通 | 浮空BOSS | 特殊A | 特殊B |
  | --- | --- | --- | --- | --- | --- |
  | 0 | `const char* name` | 0xA9A1C | 0xA9A28 | 0xA9A38 | 0xA9A48 |
  | 4 | 特征码指针 | 0xAA46C | 0xAB4CC | 0xAA414 | 0xAACA8 |
  | 8 | 补丁数组指针 | 0xAB470 | 0xAA480 | 0xAAC90 | 0xAACC0 |
  | 12 | 特征码长度 | 18 | 13 | 22 | 14 |
  | 16 | 补丁长度 | 2 | 5 | 22 | 14 |
  | 20 | 类型 | 0 | 1 | 1 | 1 |
  | 24 | 跳转长度 | 2 | 2 | 6 | 6 |
  | 28 | 原字节 | `74 6A` | `74 41` | `0F 85 00 00` | `0F 8D 00 00` |

- 特征码里 `0x00` 是通配（`74 ??` 被存成 `74 00`）；补丁数组全是 `0x78`，
  是占位而不是要写入的值 —— 真正写入的字节在运行时合成：`0x6758E` 附近
  的代码对 `跳转长度==6` 的站点现场写 `E9 00 00 00 00`，即**把
  Jcc rel32 换成等长的 JMP**（永远走“跳”的那条分支）。
- 另外 `0xA9A00` 一带就是 `track.h` 里的 `alphaHash`（内测授权表），相邻的
  `cmp [4AFB24],0` 说明特殊 BOSS 两站受内测权限控制。

### 我们的实现与改版的三处差异

1. **补丁语义显式化**：`KillPatch()` 读出现场字节，`Jcc rel8` 改 `EB`（保留
   原偏移），`Jcc rel32` 改 `E9`（保留原 rel32），并把偏移量原样保留 ——
   与改版“合成 E9 00 00 00 00”是同一个思路，但写成可读的分支，便于日后调整。
   如果实测发现方向反了（该“不跳”而不是“跳”），改 `KillPatch` 里一行即可。
2. **特征码可外部覆盖**：`用户参数\文本\秒杀站点.txt` 每行
   `名称|特征码(空格分隔, ?? 通配)|跳转偏移(-1=紧跟特征码)|跳转长度`。
   游戏更新后只改这个文件，不用重新编译 —— 这是改版没有的。
3. **默认关闭**：`普通任务秒杀=0`、`特殊BOSS秒杀=0`。打开后才会
   `OpenProcess/ReadProcessMemory/WriteProcessMemory`，默认运行时连进程都不碰。

### 每行间隔（与改版同格式）

列表文件旁边放同名 `.kill`：`行号=间隔毫秒`，`-1` 本行不秒杀、`0` 用全局
`普通任务间隔`、`>0` 该行专用。改版实测 5 个列表里 `-1` 与 `3000` 混用。

### 验证边界（必须写清楚）

- 已验证：编译通过、启动后 `执行器参数.txt` 正确写出 4 个新键（`普通任务秒杀`、
  `普通任务间隔`、`特殊BOSS秒杀`，以及被撤掉的冗余 `自动收集`）、默认关闭时
  不产生 `秒杀日志.txt`、界面与 P12 完全一致。
- **未验证**：真机上四个站点能否命中、打补丁后是否真的秒杀、还原是否干净。
  需要你开着游戏跑一局，看 `秒杀日志.txt`。命中失败时日志会写
  `站点=X 未找到特征码`，此时把新的特征码填进 `秒杀站点.txt` 即可。
- 风险：写别的进程内存属于外挂行为，可能触发反作弊。账号风险由使用者承担。

### 关于「自动收集」（原计划的 C 项）

翻代码发现原版**已经有**这个功能，而且是每个任务独立：
`param[task].isCollect[2]`（`轨道执行器.cpp:1291`、`:1653`），
保存成列表里的 `自动收集=1,1`，逻辑在 `:31068` 按 VIP 等级自动开关。
所以这一项不需要移植，我加的全局同名键会和它打架，已经撤掉。
`openid=` 多账号行同样早已支持：`SaveListTo()`（`:23408`）会写
`plot[list].harmony[]`。


---

## 5.25 P14：把秒杀搬到执行器页面上

### 为什么之前「页面没改」

P13 只做了引擎：功能默认关闭，开关藏在 `用户参数\文本\执行器参数.txt` 里，
界面上一个入口都没有。这不符合改版的使用习惯（改版直接把间隔做到任务行里），
也不符合「配置完成即可启动」的原有交互。P14 补上两处入口。

### 任务表新增第 11 列「秒杀」

| 值 | 显示 | 含义 |
| --- | --- | --- |
| -1 | `-` | 本行不秒杀（引擎会主动把原字节写回） |
| 0 | `立即` | 进图立刻打补丁，常驻 |
| 1500 | `1500` | 每 1500ms 检查并补一次补丁 |
| 识别类任务本体 | `-` | 公会/情侣/大赛的识别行固定不秒杀，改它识别出的子任务行 |

- 点击格子 → 弹 `NewInputBox`，提示「输入本行的秒杀间隔（毫秒） /
  -1=不秒杀 0=立即秒杀 大于0=间隔毫秒」，非法值夹到 -1..600000。
- 存进列表文件第 17 个字段（`秒杀间隔`），老文件读不到时默认 0；
  `KillRowInterval()` 先看这个字段，没有非零值才回落到旧的 `<列表>.txt.kill`，
  所以改版的 `.kill` 文件照样能用。

### 为什么第 11 列要缩轨道列

`advanceWidth[]` 原来是 `68,60,88,50,44,44,222,44,222,44`（合计 886），
窗口逻辑宽 1368，表格右边界离右侧按钮只剩 15px。直接把「秒杀」70 塞进去会
压到「更多设置」按钮上，所以两个轨道列各让 35（222→187），总宽不变。
轨道路径本来就会截断显示，缩 35px 不改变可用性。

### 「更多设置」新增「★ 秒杀 ★」

`IDD_SETTING` 对话框高度 207→250，在「自动暂停」下面加：

    ★ 秒杀（写游戏内存）★
    [ ] 普通任务秒杀   间隔(毫秒)：[1000]
    [ ] 特殊BOSS秒杀

三个控件 id 是 `idKillNormal/idKillInterval/idKillBoss`（resource.h 1231~1234），
`SettingProc` 的 `WM_INITDIALOG` 填入当前值、`IDOK` 读回，落到
`enableKill/killInterval/enableBossKill`，再由 `SaveParameter()` 写进
`执行器参数.txt` 的第 23~25 行。

### 验证

| 项 | 结果 |
| --- | --- |
| 第 11 列出现 | 表头「秒杀」，10 行分别显示 立即 / 数字 / - |
| 识别类行 | 公会任务那行显示 `-`，点击提示「识别任务本体不设置秒杀…」 |
| 改单行间隔 | 点行 3 → 输入 1500 → 格子变 `1500`，`高级任务0.txt` 第 17 字段变 1500 |
| 改另一行 | 行 4 输入 2500 → 格子 `2500`、文件同步 |
| 更多设置 | 对话框底部出现「★ 秒杀 ★」三件套，无遮挡、确定按钮下移后仍可见 |
| 参数落盘 | 勾选普通任务秒杀、间隔填 800 → `执行器参数.txt` 写 `普通任务秒杀=1`、`普通任务间隔=800` |

截图：`docs/shot_p14_list.png`、`shot_p14_cell.png`、`shot_p14_setting.png`。

### 仍未验证

真机上四个站点能不能命中、补丁打上后是否真的秒杀、停止后原字节是否写回 ——
这些必须有游戏在跑才能验，需要你实测后看 `秒杀日志.txt`。

## 5.25 P16：循环头 / 循环尾

### 为什么加

用户：「改版的循环头尾功能没加」。改版在 `控制` 任务里多了两个关卡，
把一段任务括起来重复执行。逆向文件 `1\轨道执行器.exe` 的 `.rdata`
（`docs/_cfg/`，20 字节步长的名称数组，文件偏移 `0xA90B0` 起）拿到顺序：

```
0 定时  1 刷新  2 退服  3 关机  4 循环  5 启动  6 进服  7 循环头  8 循环尾
```

也就是在本机原有的 7 项后面追加两项，其余完全一致。

### 怎么实现

| 改动点 | 位置 | 内容 |
| --- | --- | --- |
| 名称表 | `轨道执行器.cpp:151` 附近 | `control[7][20]` → `control[9][20]`，追加「循环头」「循环尾」 |
| 关卡数 | `levelNum[20]` | `6` → `8`，否则 UI 选不到新两项 |
| 判定 | `IsLoopHead` / `IsLoopTail` | `IsControl && level == 7 / 8` |
| 配对 | `FindLoopHead(list, order)` | 向上找第一个勾选的循环头，找不到返回 -1 |
| 执行 | `StartListCore` 主循环 | 循环头直接 `continue`（只是标记）；循环尾找到头就 `plot[list].entrance = head + 1; goto restart;` |
| 校验 | `CheckList` | 循环尾前面没有循环头时报「“循环尾”前面缺少“循环头”。」 |

### 为什么循环尾**不**调 `FinishAdvance(list, false)`

原有的「循环」任务（level 4）到末尾时调 `FinishAdvance` 再回到第 0 行，
每轮会报一次「以下任务未完成」。循环头/尾是把中间那段反复跑（典型用法：
刷到某个定时到点为止），每轮都弹一遍失败清单会淹掉日志，所以只重置
`entrance` 然后 `goto restart`；`restart:` 本身会重置全部行的
`result/state/gamesFinished/failedTimes`，语义上等价。

### 循环的出口

`restart:` 标签（`轨道执行器.cpp:33088`）之后，主循环里有一段定时扫描
（`for (int iOrder = order + 1; ...)`），它会看到循环尾**后面**的定时任务；
到点就 `order = iOrder` 直接跳出去。所以配置里排在循环尾之后的
`控制/定时 19:00` 就是出口；没有定时任务时会一直循环，需要手动停。

### 验证

| 项 | 结果 |
| --- | --- |
| 编译 | 通过，`轨道执行器/x64/Release/轨道执行器.exe` |
| 名称表 | 反查新 exe 里存在 GBK 编码的「循环头」「循环尾」 |
| 界面渲染 | `docs/shot_p16_list1b.png`：第 23 行 `控制/循环头`、第 28 行 `控制/循环尾`，与改版一致 |
| 导入的配置 | 高级任务1、高级任务2 两份配置都带这一对，页 2/2 正常显示 |
| 打包 | `dist/FvmTrack-v6.7.2-x64.zip` 重新生成，冒烟 1 进程 |

### 仍未验证

真机上「循环尾跳回循环头」的实际效果、以及定时任务到点能否跳出循环 ——
需要游戏在跑、并且把这一对勾上才能验。


## 5.26 P17：勾选多行时的批量改动

### 需求

用户：「勾选几个关卡后，改动轨道或秒杀时间视为勾选的一起批量改动」。
确认下来的语义：

| 项 | 语义 |
| --- | --- |
| 轨道 | 点 1P 轨道格子只批量改**勾选行的 1P**，2P 同理分开；不按关卡类型拦截，勾选的行全部覆盖 |
| 秒杀 | 同一个值写给所有勾选行（含 -1 不秒杀） |
| 触发条件 | 被点的那一行**自己也是勾选的**，且勾选行数 ≥ 2 |

### 实现

抽成两个纯函数，方便自测和复用：

- `int CountSelectedRows(int list)` —— 统计本列表勾选行数。
- `int ApplyKillToSelected(int list, int order, int value)` —— 写本行 + 其它勾选行，
  跳过 `type == 5`（识别类任务本体固定不秒杀），返回顺带改了几行。
- `int ApplyTrackToSelected(int list, int order, int account, const char *track)`
  —— 写本行 + 其它勾选行的**同一账号**，返回顺带改了几行。

调用点：`EditKillInterval()` 结束时调秒杀同步；轨道格子输入成功后调轨道同步，
两者都会 `PopMessage` 提示「已同步到另外 N 个勾选任务」。

轨道输入改成先落到临时 `newTrack[maxPath]` 再调用 `InputTrack(newTrack)`，
取消时不会污染原值。

### 自测开关（隐藏）

`轨道执行器.exe --batchtest`：不开窗口，把列表 1 的第 1、2 行勾上，
调上面两个函数，把结果写 `batchtest.log`，然后 `ExitProcess(0)`。
本次输出：

```
killSynced=3 trackSynced=3
row1 selected=1 kill=1234 track0=__batch_track__.txt
row2 selected=1 kill=1234 track0=__batch_track__.txt
row3 selected=0 kill=0 track0=
```

`高级任务1.txt.kill` 同步变成 `1=1234 / 2=1234 / 3=0`，
第 3 行没被勾选所以没动 —— 批量边界正确。测完已把 `.kill` 还原。

### 踩坑

用 `edit` 工具改 `轨道执行器.cpp` 会**丢掉 UTF-8 BOM**，然后满屏
`error C2131: 表达式的计算结果不是常数`；改完必须 `head -c 3 | xxd` 查一次，
用 python 补 `ï»¿`。


## 5.27 P18：卡片归属（公共 / 指定列表）

### 需求

用户：「截图得来的卡可以选择为公共：所有列表共用；或指定 1,2,3 等」。
确认下来的三条：归属**可以同时给多个列表**；范围是**全部卡片类页面**；
「卡组 1/2/3」是游戏内每个账号自己的卡组编号，与归属无关，不要混。

### 存储

`<卡片目录>\归属.txt`，每行 `卡片名<TAB>0,1,3`：

- `0` = 公共，所有列表都能用；`1..8` = 只给对应列表；
- **没有记录的卡一律按公共处理**，老截图目录零改动即可继续用；
- 三个目录各一份：`自定卡槽\归属.txt`、`目标卡片\归属.txt`、`邮寄卡片\归属.txt`。

### 工具端（综合截图工具）

- `resource.h` 新增 `idBelong 1010`；`.rc`（UTF-16LE）里 `IDD_CUSTOM` /
  `IDD_TARGET` / `IDD_MAIL_CARD` 各加一个 `LTEXT "归属"` + `EDITTEXT idBelong`，
  对话框高 66 → 96，确定按钮 `43,45` → `43,75`。
- `LoadBelongFile()` / `GetBelongValue()` / `SaveBelongValue()` / `CheckBelongText()`
  四个函数管读写与校验（只允许 0~8 和逗号）。
- 新增卡默认 `0`；重命名时把旧键换成新键；归属为 `0` 时不写文件，避免文件膨胀。
- `ViewCustom()` 里对非公共卡在格子左上角用绿色画出归属号。

### 执行器端

`LoadCustomCore(int task)` 是全局 `custom[]` 复制到 `work[task].custom[]` 的唯一入口，
在这里按 `listId = (task - taskNum) / 2 + 1` 过滤，任务只拿到「公共 + 本列表」的卡。
`CardBelongsToList()` 读 `用户参数\自定卡槽\归属.txt`，找不到记录返回 true（公共）。

### 验证（`--belongtest` 隐藏开关）

给 `归属.txt` 造三行后跑 `轨道执行器.exe --belongtest`，输出：

```
onlyPublic: list1=1 list2=1 list3=1
onlyList2: list1=0 list2=1 list3=1
both:      list1=1 list2=1 list3=1
noRecord:  list1=1 list2=1 list3=1
```

即：`0` 全可见、`2,3` 在列表1 被过滤、`0,3` 因含 0 而全可见、无记录默认可见。

### 未验证

工具端对话框需要在有游戏窗口的会话里点开才能截图确认（本机没有可用的游戏客户端）。

## 5.27 配置叠加：公共 / 独立（P19）

用户要的布局（m05217 / m05221 / m05231）：老版是「一个文件夹里放四个 exe + 配置」，那层就是公共配置；本期在它下面再开 `1`、`2` … `16` 存各标签的独立配置，**独立 > 公共**。

| 项 | 决定 | 理由 |
| --- | --- | --- |
| 解析单位 | 目录级：`ConfigReadPath("用户参数\\自定卡槽")` 先试 `<根>\N\…`，不存在回落公共 | 一次判断就能带出整片文件，不必逐文件 stat |
| 写入 | 存在 `<根>\N\` 就写独立（`ConfigWritePath`） | 独立配置是「整套」，避免一半写公共一半写独立 |
| 独立目录位置 | 与 exe 同级的 `<N>\`（`g_configRoot` 由 `GetModuleFileNameA` 推出） | 与现成的 `1`、`2` 两个配置副本结构一致 |
| 列表文件 | 仍放公共 `用户参数\自制列表\高级任务N.txt`（用户确认） | 列表是「索引」，1~16 共用一处 |
| 没找到独立目录 | `g_configDir` 置空串，所有路径退化为原来的相对路径 | 老配置零改动即可运行 |
| 兜底 | 已存在的相对路径保持相对（不拼根目录） | 兼容 `SetCurrentDirectoryA` 的既有逻辑 |

自测 `--configtest`（在 `轨道执行器/x64/Release/` 下临时建 `2\用户参数\自定卡槽` 与 `2\预制轨道\通用轨道`）实测输出：

```
list=0 dir=[]                    readCustom=用户参数\自定卡槽(1)
list=2 dir=...\x64\Release\2\   readCustom=...\2\用户参数\自定卡槽(1)  readTrack=...\2\预制轨道\通用轨道(1)
list=3 dir=[]                    readCustom=用户参数\自定卡槽(1)
```

进度：本步只接了「截图 5 个目录」（清理背包 / 自定卡槽 / 自定图像 / 角色名 / 兑换物品）。剩下 76 处 `"用户参数\…"` 与约 20 处 `"预制…"` 字面量按功能片依次替换（强化/宝石方案、QQ头像、目标卡片、自定卡片、文本、创建目录），每片单独编译验证。

### 5.27 续：路径层覆盖范围（P19 第 2~6 片）

| 片 | 覆盖的路径 | 做法 |
| --- | --- | --- |
| 2 | 强化方案 / 宝石方案 / 文本 / 自定卡片 | 把各函数里的 `const char folder[] = "用户参数\\X"` 换成 `char folder[maxPath]` + `ConfigReadPath`，下游 `%s\\%s` 自动继承 |
| 3 | QQ头像 / 目标卡片 / 角色名 / 方案文件 / 强化计算·模拟 txt | 新增 `ConfigReadf(out, fmt, ...)` / `ConfigWritef(out, fmt, ...)`，一行替换 `sprintf_s(path, "用户参数\\…")` |
| 4 | 执行器参数.txt / 不再提示.txt / 归属.txt | fopen 前先解析：写用 `ConfigWritePath`、读用 `ConfigReadPath` |
| 5 | 预制列表 / 预制轨道 | 不改几十处 `sprintf`，在**加载器入口**解析并只改局部指针：`LoadListFrom` 里 `if (strncmp(path,"预制列表\\",…)==0) path = configList;`，`LoadTrackFrom` 同理对 `预制轨道\\` |
| 6 | 启动列表 | `HandleCommandFor(list,1)` 里先 `SetConfigDir(list+1)` 再 `UpdateUserShot(true, …)` |

保持不变（有意为之）：
- 列表文件 `用户参数\\自制列表\\高级任务N.txt`、`列表数量.txt`、`秒杀站点.txt` 之外的全局开关都放公共 —— 用户确认「列表是索引，1~16 共用一处」。
- `附加程序\\`、`资源文件\\` 属于程序自带资源，不做叠加。
- 老版遗留的 `用户参数\\任务N参数.txt`、`空间3366登录设置.txt`、`shifter.txt`（普通任务已下线）未改。

已知限制：截图数组（`custom`/`item`/`trash`/`roleName`/`trade`）是全局的，两个用**不同**独立配置的列表同时运行时，以最后启动的那个配置为准（启动时会重载）。

### 5.28 列表上限 16 与标签栏自适应（P19 第 7~9 片）

| 改动 | 内容 |
| --- | --- |
| 上限 | `maxListNum` 8 → 16；`maxTaskNum = taskNum + maxListNum*2` 自动跟着变大；「添加列表」超限提示改成 `最多只能有 %d 个列表` |
| 实例常量 | `maxInstanceNum` 8 → `maxListNum`（16）。**这是必须一起改的**：`g_states[]`、`g_dashOrder[]`、`g_childWnd[]` 都按 `maxInstanceNum+1` 开，`RefreshLocalStates()` 却按 `listNum` 写 `g_states[list+1]` |
| 标签宽度 | 新增 `GetTabItemWidth()`：`(wndWidth - tabFirstX - 130) / 标签数 - 间距`，上限仍是 108，下限 56；`GetTabRect()` 改用它 |
| 标签文字 | 按**实际像素**降级：`高级任务N` → `任务N` → `N`（`textwidth() <= itemWidth-26` 才用上一级） |

踩到的坑：把 `maxListNum` 改成 16 后，启动 1 秒内 `0xC0000409`（/GS 栈缓冲区溢出）。用「启动打点 + 二分列表数量」定位：9/12/13/14/15 都正常、**16 必崩**，日志显示列表加载循环完整跑完后才崩，最终锁定 `RefreshLocalStates()` 写 `g_states[16]` 越界（数组只有 9 个元素）。修法：`maxInstanceNum = maxListNum`。

实测：`列表数量.txt=16` 启动正常，标签栏显示 `总控台 + 0..15`、右上 `列表 1 / 16`，17 个标签共 1368 逻辑宽度内排满不溢出（截图 `docs/shot_p19_tabs16.png`）；改回 5 后与改动前一致。

### 5.29 配置路径层：公共 + 独立（P19）

目标：四个 exe 各自独立，但**共用一份公共配置**；每个「高级任务」标签还可以有自己的独立配置，独立优先。

| 名字 | 位置 | 说明 |
| --- | --- | --- |
| 公共配置 | `<exe 目录>` | 老的单根目录布局，原样保留 |
| 独立配置 | `<exe 目录>\<N>\`（N = 1..16） | 只放要覆盖的那部分，其余自动回落公共 |

解析顺序（`ConfigReadPath`）：先试 `<root><N>\<相对路径>`，存在就用它；否则用 `<root><相对路径>`。
写路径（`ConfigWritePath`）永远落在独立目录 `<root><N>\...`，并在返回前用 `EnsureDirForFile` 逐级建目录——这是「无法保存记录信息」那个报错的根治点（`<N>\用户参数\强化方案\` 不存在时 `fopen_s` 失败）。

开关点：`SetConfigDir(int list)`（list 0 = 公共），在 `HandleCommandFor(list, 1)` 启动分支里、`UpdateUserShot` 之前调用；`LoadData()` / `LoadList()` 热重载时也重新指向。

接入范围（都是「读时解析、写时建目录」）：

- `LoadUserShotToTemp`（5 个截图目录）、`UpdateUserShot`
- `LoadData`（强化方案、`记录信息.dat`）、`LoadServerLevel`
- `LoadPlanList` / `LoadJewelPlanList` / `LoadCard` 的 `folder[]`
- `LoadListFrom`（`预制列表\\`）与 `LoadTrackFrom`（`预制轨道\\`）——只改局部 `path` 指针，不动 `track.h`
- `SaveParameter` / `LoadParameter` / `不再提示.txt` / `ReloadBelongText`

自测：`轨道执行器.exe --configtest` 写 `configtest.log`，打印 list=0..3 的解析结果与写探针。

### 5.30 导入配置（P20）

入口：总控台第 6 个全局按钮「导入配置」（`globalText[5]`）。

面板（`DrawImportPanel` / `GetImportPanelRect`，w=520 h=316 居中）：

- 「来源：<路径>」一行，点击弹 `NewInputBox` 改路径；上次用过的来源记在 `用户参数\文本\导入来源.txt`
- 「目标标签 1..listNum」，每行 8 个
- 四个勾选项：列表文件 / 预制列表 / 预制轨道 / 截图数据
- 确定 / 取消

落盘：列表文件写公共 `用户参数\自制列表\高级任务<N-1>.txt`（连同 `.kill`）；其余三类写 `<root><N>\`。已存在的目标文件先备份成 `<name>.bak-YYYYMMDDhhmmss`。导入完成后 `SetConfigDir(list)` + `LoadData()` + `LoadList()` + `ReloadBelongText()` + `UpdateUserShot(true)` 热重载，并自动收起面板。

踩过的坑（都已修）：

1. **`ImportMkdir` 一个目录都不建**：原来用 `if (temp[0] != 0 && temp[1] != 0 && temp[1] != ':')` 判断要不要跳过盘符，而 `temp[1]` 永远是 `:` → 于是 `CreateDirectoryA` 从来没被调用，`CopyFileA` 全部因目标目录不存在失败。改成循环里 `if (i < 2) continue;` 跳过根，最后一个分隔符后补建整路径。修完一次导入 721 个文件全部成功。
2. **面板在总控台上画不出来**：`DrawImportPanel()` 一开始只加在列表视图分支。挪到 `DrawTabBar()` 之前，所有视图统一画。
3. **总控台上点不动面板**：dashboard 的 `WM_LBUTTONDOWN` 直接 `HandleDashboardClick` 后 `break`，不写 `lastClickMessage`，面板分支收不到。改成在 `HandleDashboardClick` 开头判断 `g_importPanelOpen` 并调 `HandleImportPanelClickLogical(xPos, yPos)`。
4. **坐标漏了标签栏原点**：`HandleImportPanelClick` 只除以 `ratio`，没减 `tabHeightPixel` → 面板点击整体偏移 38 逻辑像素。
5. **导入完面板还挂着**：`ApplyImport` 结尾才置 `g_importPanelOpen = false`，中途 `PopMessage` 触发的重绘把面板又画了一遍。改成函数第一行就收起并 `isRepaintRequired = 1`。
6. **`g_importIgnore` 把用户真正的点击吃掉**：dashboard 的 `WM_LBUTTONUP` 不进面板分支，计数永远减不到 0。改成不使用忽略计数。

### 5.31 总控台表格：列宽 / 列顺序 / 行顺序 / 列表改名（P22）

用户诉求（m06697）：「总控台的表格有问题 不能自由拖动；高级任务不能改名」，选择「1 全都要，2 总控台改，3 截断」。

| 能力 | 做法 |
| --- | --- |
| 列宽 | 9 列全部可拖（状态/列表/任务名/关卡/波次/能量/进度/最近错误/操作）。命中边界 ±6 逻辑像素，**表头行和数据行都能拖**；双击同一条边界 → 该列恢复默认宽 |
| 列顺序 | 按住表头左右拖，松手把这一列挪到落点槽位；点表头（没拖动）= 排序（只有状态/列表/最近错误三列可排） |
| 行顺序 | 按住某行上下拖，松手插到新位置；一旦手排过就进入「手排模式」，点表头排序会退出该模式 |
| 改名 | 双击总控台「列表」格子 → 输入框改名；留空 = 恢复「高级任务N」 |

数据模型：
- `const int dashColumnNum = 9`；`int g_colOrder[9]`（下标 = 视觉槽位，值 = 逻辑列号）。`GetDashboardColumns()` 按 `g_colOrder` 逐槽累加，`colX[9] = wndWidth - 12`。
- 宽度仍存在原来的全局变量里，新增 `colState/colId/colOp/colOrder/manualOrder/rows` 六项到 `总控台.ini`；`colOrder` 读进来要校验是不是 0..8 的排列，坏数据整体恢复默认。
- 最近错误列宽度 0 = 自适应剩余（兜底 120）。
- 手排行序：`g_dashManualOrder` / `g_dashManualRows[]` / `g_dashManualRowNum`，`BuildDashboardOrder()` 开头手排优先（跳过重复、补齐缺失实例）。
- 列表名：`用户参数\列表名称.txt`，每行 `序号=名字`（序号从 1 开始）；`GetListDisplayName(list)`（1 基）没自定义就返回「高级任务N」。

统一入口：`GetColumnWidth` / `GetColumnLeft` / `GetColumnRight` / `GetColumnMinWidth` / `GetColumnMaxWidth` / `GetColumnDefaultWidth`；`GetDashRowButtonRect` 改用 `GetColumnLeft(8)`，所以操作列被拖到哪儿按钮都跟着走。

鼠标状态机（`DashboardMouseDown` / `DashboardMouseMove` / `DashboardMouseUp`）：
- 按下先记账（`g_pressKind`：1 表头 / 2 行 / 3 列宽 / 4 列表格），移动超过 8 像素才算「拖动」，否则松手按点击处理；
- 全局按钮和行内「启动/停止/关闭」按下即生效，不参与拖动；
- 「列表」格子单击**不再切窗口**（否则双击的第一下就把视图切走了），双击才改名，刷新靠 `isRepaintRequired`；
- 边界悬停把光标换成左右箭头，行拖动时换成上下箭头。

踩到的坑：
1. `GetDashboardColumns()` 原来是硬编码累加 7 个宽度，新增 9 列后必须重写，否则 `colX[8]`（操作列）后面还有列时按钮位置全错。
2. `g_dashManualOrder` 在 `LoadDashboardLayout()`（读 ini）里就要用，所以三个手排全局必须在 `LoadDashboardLayout` **之前**声明；放到排序区块（`g_dashSortKey` 旁边）会 `未声明的标识符`。
3. `RenameList()` 用的 `NewInputBox` 定义在 9400 行左右，而改名函数在 4600 行 → 要在前面补 `int NewInputBox(char *dest, int maxLength, const char *prompt, const char *title, const char *defaultStr);`。
4. 标签文字原来按「整栏统一降级（高级任务N → 任务N → N）」，改成 `FitTextToWidth(GetListDisplayName(index), GetTabItemWidth() - 18, ...)` 后放不下就截断加省略号；可用宽度写 -26 会把 5 个标签时的「高级任务0」也截掉。
5. `p22c` 的补丁脚本里，行绘制那段 `old` 字符串必须用 **p22a 改完之后**的文本（列表名已换成 `FitTextToWidth(GetListDisplayName(id), ...)`），否则 `AssertionError: 0`。
6. 自动化验证：`_cap.click` 每次点击间隔约 0.5 秒，凑不出 400ms 内的双击；要用 `_capdrag.post()` 直接发 `WM_LBUTTONDOWN/UP`，间隔 30~60ms。程序是 ANSI 程序，给对话框 Edit 填字必须用 `SendMessageA + WM_SETTEXT`（宽字符版会被当成字节流写坏，名字变乱码）。

实测（截图 `docs/shot_p22_final.png`、`shot_p22_colorder.png`、`shot_p22_roworder.png`、`shot_p22_renamed.png`、`shot_p22_longname.png`）：
- 拖「状态」列右边界 +32 → `总控台.ini` 里 `colState=132`；
- 拖表头「列表」到第 3 槽 → `colOrder=0,2,1,3,4,5,6,7,8`，界面变成 `状态 | 任务名 | 列表 | 关卡…`；
- 拖第 1 行到第 3 行 → `manualOrder=1`、`rows=2,3,1,4,5`；
- 双击「列表」格子改名为「一号机器」→ `列表名称.txt` 写入 `2=一号机器`，标签栏和总控台同时显示；
- 名字超长（「这是一个很长很长的列表名字」）→ 标签栏与表格都显示「这是一…」。

### 5.32 总控台去掉「波次 / 能量 / 进度」三列（P23）

用户反馈：「波次 能量 进度都没用 可以去掉」。

- `dashColumnNum` 9 → 6，逻辑列重新编号：**0 状态 / 1 列表 / 2 任务名 / 3 关卡 / 4 最近错误 / 5 操作**。
- 删掉 `g_colWave / g_colEnergy / g_colProgress` 三个全局与 ini 里对应三项；`colOrder` 从 9 个数改成 6 个。
- 连带要改的映射（这几处漏一个就会出现「拖边界没反应 / 操作按钮跑到空列」）：
  - `GetColumnWidthPtr`：`case 4 → &g_colError`、`case 5 → &g_colOp`；
  - `GetColumnMinWidth` / `GetColumnMaxWidth` / `GetColumnDefaultWidth` 数组缩到 6 项；
  - `GetColumnSortKey`：最近错误的判断从 `column == 7` 改成 `column == 4`；
  - `GetDashRowButtonRect` 与行点击判定：`GetColumnLeft(8)` / `GetColumnLeft(8)` → `GetColumnLeft(5)`；
  - 表头文字数组缩到 6 项；行绘制 switch 里删掉波次/能量/进度的三个 case，最近错误 7→4、操作 8→5。
- 腾出来的宽度补给「任务名 168→220」「关卡 186→200」，最近错误列继续吃剩余空间。
- 数据本身不动：`InstanceStateInfo` 里 `wave / energy / progress` 还在（JSON 心跳仍在传），只是不画了；以后要恢复只需把三列加回去。

实测：6 列显示正常（`docs/shot_p23_final.png`），拖「状态」边界仍然有效（`colState=124`），`总控台.ini` 里 `colOrder=0,1,2,3,4,5`。
兼容性：旧 ini 里 `colOrder` 有 9 个数，`sscanf_s` 按 6 个读会取到前 6 个并返回 6 —— 默认顺序恰好是 `0..5`，所以老用户升级后看到的还是默认布局。

### 5.33 任务-营地（营地任务）：特殊预制列表 + 固定坐标领奖（P24）

需求原话（m07318）：「我要做一个营地任务；就是一个特殊的预制列表，每次做完每项列表的任务后就重复领取一次奖励，奖励位置是指定的不变的……参考大赛任务的方法，但是没有那么复杂，不用识别任务。」
后续补充（m07350 / m07391）：「加在任务功能中，也就是任务-营地，1P轨道内固定是这个列表，右键就可以打开并编辑」「保险来说10次」「只用点这一个位置（左下角探险任务第一行）」。

**入口**：`任务` 类型的第 5 个关卡（`missionName[4] = "营地"`，`levelNum[5] = 4→5`）。原来的索引 4 是死值「双塔」（双塔实际走 type 2 的 `level/1000 == 2`），直接改成「营地」。

**数据**：新增 `plot[].campAdvance[maxAdvanceNum] / campAdvanceNum / isCampAdvanceLocked`，`GetAdvancePointer/GetAdvanceNumRef/GetLockRef` 加 `CAMP_MISSION` 分支；预制列表文件固定为 `预制列表\营地任务.txt`（`IsMissionList` 返回 `CAMP_MISSION`）。

**执行链**：
1. `EnterMission(task, 4)`：每个参与号 `EnterIsland(task, account, 6)`（营地）→ 等 1 秒 → `ClaimCampReward`（先领一次，避免上次残留）。
2. 主循环 `IsMission && level == 4` → `InsertCampMission(list)`：把预制列表里**所有勾选行**按顺序插到锚点后，`missionStyle = CAMP_MISSION(5)`，房主沿用锚点；锚点是 2P 单人时交换 1P/2P 轨道与卡组；不额外做卡组加法（轨道/卡组按每行自己的设置走）。
3. 每条子任务结束（`:22749` 的领奖分派）→ `missionStyle == CAMP_MISSION` → `ClaimCampReward`。
4. `ClaimCampReward`：默认坐标 `(174,321)`，点 10 下、间隔 300ms，然后 `DealInvitation`；坐标可用 `附加程序\文本\营地领奖.txt`（每行 `x y`，最多 4 组）覆盖。
5. 区服绑定：`AdvanceBindGame` 里 `listStyle == CAMP` **或** 正在执行的这一条 `type == 12`（营地）时强制只去营地一区/二区。原来的写法只认列表风格，把营地关卡塞进普通列表时会被分到别的岛、点不到关卡按钮。

**检查链**：`CheckAllListAndReport` 增加营地分支（`LoadListFrom(list, "预制列表\\营地任务.txt", CAMP_MISSION, 0)` 失败则 `StopAdvance("载入营地任务列表失败。")`）。`CheckListAndReport` 里那段「与顺序表比对任务数量/类型/关卡」只对公会/情侣/大赛有效，营地列表由用户自由维护，用 `itemInfo != ADVANCE && itemInfo != CAMP_MISSION` 跳过。

**界面**：
- 营地行的 1P 轨道格固定画 `预制列表\营地任务.txt`（绿色），2P 格仍是「-」。
- 右键 1P 轨道格 → `OpenCampPreset`：先保存当前列表，把 `advancePath` 切到预制列表并 `LoadList`（和拖 txt 进窗口完全同一套动作），编辑完切回自己的列表即可。注意这时写盘目标就是预制列表本身。
- `ReturnMission`/`ReturnCheckedMission` 的 `level < 4` 改成 `< 5`，否则营地子任务删不掉（`missionStyle == level + 1 == 5`）。

**自测**：`--camptest` 写 `camptest.log`。实测结果：`listLoad=1 rows=11 anchor=10 campLoad=1 campNum=3`；插入后 `before=11 after=14`，row12~14 为 `type=12 level=0/1/2 ms=5`、轨道与预制列表一致；`ReturnMission(list,4)` 后回到 11 行。界面侧实测：类型→任务→关卡对话框显示 5 个按钮（公会/情侣/大赛/单塔/营地），营地行的 1P 轨道格显示预制列表路径，右键能打开并编辑。

**注意**：`missionStyle` 的 `5` 与 `listStyle` 的 `DAILY = 5` 数值相同但字段不同，领奖分派里 `listStyle` 先判、`missionStyle` 后判，互不影响；`fullMissionName` 同时扩到 5 项，`missionName[missionStyle-1]` 才能取到「营地」。

### 5.34 秒杀为什么没生效：只扫主模块 + 开关默认关（P25）

用户反馈「秒杀没有生效」。查下来是**两个独立原因叠加**，只修一个都不会好：

**原因 1：`普通任务秒杀=0`（开关是关的）**
`bool enableKill = false;` 是默认值，`用户参数\文本\执行器参数.txt` 里也存着 `普通任务秒杀=0`，于是 `KillService()` 里 `want = running && enableKill && rowInterval >= 0` 恒为 false，整个秒杀引擎一次都不会跑，也不写任何日志（所以「看起来什么都没发生」）。
- 修法 A：默认值改成 `true`（每行自己的秒杀间隔才是真正的开关，`-1` = 不秒杀）。
- 修法 B：打包时把参数文件里的 `普通任务秒杀=0` 改成 `1`（`LoadParameter` 会用文件值覆盖默认值，只改代码不够）。
- 修法 C：开关没开但运行中的行有秒杀间隔时，`秒杀日志.txt` 每 30 秒写一条 `秒杀开关没打开（更多设置 → 普通任务秒杀）…`，下次能一眼看出来。

**原因 2：`KillLocate` 只扫进程主模块**
原实现用 `CreateToolhelp32Snapshot(TH32CS_SNAPMODULE)` 取**第一个模块**（exe 本体）的 `modBaseAddr/modBaseSize` 去搜特征码。但 4399 美食大战老鼠跑在 360 大厅的 Flash/CEF 里，游戏逻辑是**运行时 JIT 的代码**，落在私有 `PAGE_EXECUTE_READ` 段（实测命中 `0x323D6D14`，区大小 576KB），根本不在 exe 模块里 —— 所以特征码永远找不到。
- 实测数据：`360Game.exe` pid 41464 全进程 966MB，其中可执行内存只有 138MB；四条站点里「普通秒杀 / 浮空BOSS秒杀 / 特殊BOSS秒杀A」都能在可执行区命中，「特殊BOSS秒杀B」这个版本不存在。
- 修法：`KillLocate` 先在主模块里找（照顾老的纯原生客户端），找不到就 `VirtualQueryEx` 遍历整个地址空间，只读 `PAGE_EXECUTE*` 且 `RegionSize <= 16MB`、跳过 `PAGE_GUARD/PAGE_NOACCESS` 的区，逐区 1MB 分块比对。命中后写日志 `在可执行内存区命中（共扫 N KB）`。

**顺带修的：JIT 代码会搬家**
关卡切换后 JIT 段可能换地址，老实现只要 `rt.active` 成立就永远认老地址 → 「头几关好使，后面不灵」。
- `KillRuntime` 加 `locateTick`，改成**每 15 秒重定位一次**；重定位后发现 `site` 变了就先 `KillRestore` 老地址再对新地址打补丁（日志：`代码搬移，重新定位`）。
- 没找到特征码时 `locateTick = now - 12000` → 3 秒后重试，避免每秒全量扫内存。

**验证**（都在真机进程上跑过，只读/立刻还原）：
| 自测开关 | 结果 |
| --- | --- |
| `--killtest:41464` | `普通秒杀 match=0x323D6D14 site=0x323D6D16 bytes=74 6A cost=62ms`；浮空BOSS `0x3238413B → 74 3F`；特殊A `0x773DF56 → 0F 85`；特殊B 未找到；单站点 31~172ms |
| `--killpatch:41464` | `site=0x323D6D16 patched=1 afterPatch=EB 6A` → `Sleep(200)` → `afterRestore=74 6A`，日志 `在可执行内存区命中（共扫 35744 KB）`、`立即秒杀(常驻)已打上`、`已恢复原字节(自测还原)` |

**结论**：引擎本身（定位/改 Jcc/还原/VirtualProtectEx）都是好的，坏在「找的地方不对」和「开关没开」。性能上单站点 60ms、每秒最多 4 站点，可接受；稳态下 15 秒才重扫一次。

### 5.35 秒杀（三）：多个列表互相拆台 + 双开两个游戏进程（P26）

**结构问题（比 P25 那两个原因更致命）**：`KillRuntime killRuntime[8]` 是「每个站点一份」的**全局**变量，可 `KillService()` 是**按列表循环**的：

```
for (list = 0; list < listNum; list++) {
    int rowInterval = ...;          // 这个列表当前行要不要秒杀
    bool want = running && enableKill && rowInterval >= 0;
    if (!want) { KillRestore(...); continue; }   // ← 空闲列表也走到这里
    ...
}
```

16 个列表里只要**有一个空闲**（或者这一行填 -1），它就会在每一轮里把**别人**刚打上的补丁恢复掉。结果是打了又撤、撤了又打，肉眼看上去就是「秒杀完全没生效」。用单列表测试时碰不到，一旦多列表就废。

修法：

| 项 | 改成 |
| --- | --- |
| 运行时数组 | `KillRuntime killRuntime[8][2]` —— `[站点][槽位]`，槽位 0/1 对应两个参与号，互不干扰 |
| 进程收集 | 新增 `int KillTaskPids(int task, DWORD pids[2])`：把两个参与号的窗口进程 pid 都收进来、去重；`KillTaskPid(task)` 保留（取 `pids[0]`），加前向声明否则 `error C3861` |
| 服务流程 | ① 先汇总「这一轮到底要给哪些 pid 打、间隔多少」；② 把**不在** wanted 里的运行时还原并清零；③ 再逐个 wanted 进程维持补丁（15 秒重定位不变） |

间隔取值：`rowInterval > 0 ? rowInterval : killInterval`，下限 100ms；同一个进程被两个号同时要时取**较大**的间隔（跑得慢的那个说了算）。

**自测 `--killsvc:<游戏窗口hwnd>`**（隐藏开关，只给开发用）：把列表 0 伪造成「正在跑、本行间隔 3000ms」，`work[task].isInvolved[0]=1`、`param[task].hWnd[0]=<hwnd>`，然后真的调 3 轮 `KillService()`，再「停任务」调 1 轮，写 `killsvc.log`。

实测（`--killsvc:0x800114A`，游戏 pid 41464）：

```
hwnd=0x800114A rowInterval=0 enableKill=1 pid=41464
round1 active=1 addr=0x323D6D16 pid=41464
round2 active=1 addr=0x323D6D16 pid=41464
round3 active=1 addr=0x323D6D16 pid=41464
afterStop active=0 addr=0x0
```

秒杀日志同一时刻：

```
站点=普通秒杀 在可执行内存区命中（共扫 35744 KB）
站点=普通秒杀 定位成功 地址=0x323D6D16
站点=普通秒杀 立即秒杀(常驻)已打上 地址=0x323D6D16 原字节=74 6A 补丁字节=EB 6A
站点=浮空BOSS秒杀 … 原字节=74 3F 补丁字节=EB 3F
站点=普通秒杀 已恢复原字节(任务停止/本行不秒杀) 地址=0x323D6D16
```

也就是说：定位 → 打补丁 → 一直维持（三轮地址不变、active 不掉） → 停任务立刻还原，整条链路通了。

**这一版仍然没在真关卡里验证**：`--killsvc` 验证的是「引擎能打上、能维持、能还原」，不等于「进关卡后 BOSS 真的被秒」。真关卡还取决于：

1. 用户那一行的「秒杀」列必须不是 `-1`（接口上填任意 ≥0 的值，`0` 表示立即）；
2. `更多设置 → 普通任务秒杀` 必须是开的（`执行器参数.txt` 里 `普通任务秒杀=1`）；
3. 游戏必须在「关卡内」——JIT 代码段是进关后才生成的，若在关卡外定位到的是另一份代码，进关后 15 秒内会自动重定位到新地址（日志里会看到「代码搬移，重新定位」）。

自查方式：跑一关，看根目录 `秒杀日志.txt` 有没有「已打上」；有就是打上了，没有就把日志发我。

### 5.36 秒杀（四）：补丁方向反了 —— 跳过「死亡状态」导致模型不消散（P27）

用户反馈：「没有秒杀，反而老鼠死亡的模型不刷新了」。

先看日志（`秒杀日志.txt`，19:00:43 起）：

```
站点=普通秒杀 定位成功 地址=0x323D6D16
站点=普通秒杀 立即秒杀(常驻)已打上 原字节=74 6A 补丁字节=EB 6A
站点=浮空BOSS秒杀 … 原字节=74 3F 补丁字节=EB 3F
（19:02:16 换到新地址 0x34405B05 / 0xADBAA2A 又打了一次）
```

也就是说：**补丁确实打上了**（不是没跑），两个游戏进程都打了。那「模型不刷新」就不是“没生效”，而是**打错了地方**。

看被改的那段代码（特征码就是它）：

```
85 C9        test ecx, ecx
74 6A        je  +0x6A          ← 我们把这 74 改成了 EB（永远跳）
C7 45 ?? 87 01 00 00   mov dword [ebp+??], 0x187
C7 45 ?? 8A 01 00 00   mov dword [ebp+??], 0x18A
```

`je` 跳过的正是「设置 0x187 / 0x18A 两个状态」的那两行。这两个值成对出现，很像是**死亡动画 / 死亡模型的状态 id**。

于是逻辑就通了：
- 原来的改法（`74`→`EB`，永远跳）= **永远跳过死亡状态设置** → 怪物死了但没人登记，死亡模型就留在场上不消散；
- 而且它也不会让怪物“更快死”，所以用户看到的是「既没秒杀、模型还卡住」。

**改法**：补丁方向做成可配，`普通秒杀` 默认改成 **NOP 直落**（`74 6A` → `90 90`）——不跳，让「设置死亡状态」那段**永远执行**：游戏还没判定死亡时我们也把它置成死亡状态，这才是“秒杀”该有的方向。

| 方式 | 字节 | 语义 |
| --- | --- | --- |
| `jmp`（旧默认） | `74 6A` → `EB 6A` | 永远走跳转 = 跳过目标块 |
| `fall`（普通秒杀新默认） | `74 6A` → `90 90` | 不跳 = 永远执行目标块 |

站点表现在可以带第 5 段（`用户参数\文本\秒杀站点.txt`）：

```
名称|特征码|跳转偏移|跳转长度|方式
普通秒杀|85 C9 74 00 C7 45 00 87 01 00 00 C7 45 00 8A 01 00 00|2|2|fall
浮空BOSS秒杀|8B 4D E8 85 C9 00 00 8B 45 AC 8B 58 38|5|2|jmp
```

文件不存在时程序会自己导出一份带注释的模板，改完重启执行器生效。

另外两处顺手修的：

- **JIT 会复制“已经打过补丁的模板”**，于是新地址读出来就是 `EB 6A`，日志里出现「原字节=EB 6A 补丁字节=EB 6A」。现在检测到「当前字节 == 补丁字节」就只记状态、不重复写。
- `未找到特征码（3 秒后重试）` 每秒刷一行、一节 600 多行。改成每个站点每 30 秒最多记一次。

**验证**（不需要游戏在关卡里，本进程内造一段特征码走真实 `KillPatch`，`--patchtest:<0|1>`）：

```
mode=0 buf=0x15800000 patched=1 afterPatch=EB 6A expect=EB 6A
mode=1 buf=0x842A0000 patched=1 afterPatch=90 90 expect=90 90
```

顺带发现一个隐患：特征码里 `00` 是通配符，`85 C9 74 00 …` 这种模式在全进程里可能命中多处（自测第一版就误命中了别处、写出 `EB 00`）。所以「定位」仍然依赖游戏在关卡内、JIT 段里只有一处命中；如果以后出现“打上了但不灵”，先看日志里的地址是不是每关都在变。

**仍然没在真关卡验证**：`fall` 方向能不能真的秒掉怪物、死亡模型是否正常消散，需要实测一关。判断依据还是 `秒杀日志.txt`：出现 `方式=NOP直落` 且关卡真的秒了，才算通过。

### 5.37 公共/独立配置：裸名轨道、根目录 txt、截图目录（P28）

用户反馈两条：「之前的更新配置导入了 1、2 的配置，但是 k1p / k2p 在这几次更新后没有了」、
「你的文件夹跟 1、2 的路径不同，1、2 的路径综合截图工具和一些文件夹在单独的文件夹里」。

**现象**：标签 2 的列表里那行 `跨服/古堡14` 的 1P/2P 轨道填的是裸名 `k1p.txt` / `k2p.txt`，
启动就报 `轨道文件不存在。`；把文件放在 `N\` 独立目录里也一样。

**五个根因**（少修一个就仍然失败）：

| # | 位置 | 问题 |
| --- | --- | --- |
| 1 | `轨道执行器.cpp:17572` `LoadTrackFrom` | 只有 `预制轨道\\` 前缀才走 `ConfigReadPath` 叠加，裸名/其它相对路径直接 `fopen_s(path, "r")` 按**当前工作目录**打开 |
| 2 | `轨道执行器.cpp:16971` `GetWaveExist` | 它在叠加之前（`:17606`）就用原 path 做 `IsTxtFile`/`FileExist`，裸名必然判不存在 → 报错走不到叠加 |
| 3 | `轨道执行器.cpp:826` `ConfigReadPath` | 回落分支是裸 `sprintf_s(out, "%s", rel)`，依赖 CWD（程序启动后 CWD 会变成 `轨道执行器\`），不是 exe 目录 |
| 4 | `轨道执行器.cpp:33552` `CheckAllListAndReport` | 没有 `SetConfigDir(list + 1)`，跨列表检查时用的是上一个标签的独立目录 |
| 5 | `ImportCore` / `package.py` | 导入只搬 4 类（列表/预制列表/预制轨道/截图数据），**根目录散落的 txt 完全没搬**；打包每次 `rmtree(OUT)` 重建 → 更新几次后 k1p/k2p 就消失了 |

**修法**：

- 新增 `bool IsAbsolutePath(const char *path)`（`X:` 或 `\\` 开头）。
- `ConfigReadPath`：绝对路径直通；否则先试 `g_configRoot + rel`（exe 目录），再兜底裸名。
- `LoadTrackFrom`：把叠加块**上移到 `GetWaveExist` 之前**，条件改成 `!IsAbsolutePath(path)`；
  删掉原来只处理 `预制轨道\\` 的那段重复逻辑。
- `LoadListFrom`：条件同样改成 `!IsAbsolutePath(path)`。
- 新增 `struct ConfigDirScope { char oldDir[maxPath]; explicit ConfigDirScope(int list); ~ConfigDirScope(); }`
  （构造里 `SetConfigDir`，析构恢复原目录），`CheckAllListAndReport` 首行 `ConfigDirScope configScope(list + 1);`。
- `ImportCore` 增第 5 类：`FindFirstFileA(source\\*.txt)` 把源目录根下所有 txt 搬到 `<root><list>\`；
  `g_importPick` 扩到 5 项（默认勾上「根目录文件」），面板高度 316→344。
- `综合截图工具.cpp` 的 `main` 里把工作目录切到 `<exe>\\用户参数`（它用裸目录名读写，且用 `..\\附加程序\\图片\\合成\\卡片`，
  工作目录必须是 `用户参数\`）；`package.py` 改用 `SHOT_DIRS` 把这些素材合并到 `OUT\\用户参数\\<item>`，
  截图目录只建在 `用户参数\` 下，并把 `综合截图工具.exe` 复制进 `用户参数\`（对齐老版 `1\用户参数\综合截图工具.exe`）。

**验证**（`--tracktest[:名字]`，写 `tracktest.log`；`LoadTrackFrom` 返回 0 = 合格，正数 = 出错行数）：

| 场景 | 结果 |
| --- | --- |
| 公共根 `k1p.txt`（真轨道） | `list=0/3 result=0`（合格） |
| 独立 `1\k1p.txt`、`2\k1p.txt` | `list=1 dir=[...\1\] result=0`、`list=2 dir=[...\2\] result=0` |
| 公共 `t.txt` 合法 + `1\t.txt` 非法 | `list=0 result=0`（读公共）、`list=1 result=3`（读 `1\t.txt`，info 里路径就是 `...\1\t.txt`）、`list=2 result=0`（没有 `2\t.txt` → 回落公共） |

结论：**独立目录优先、没有就回落公共**，裸名 txt 与其他相对路径一视同仁。

**数据迁移**（`docs/_migrate_configs.py`，一次性脚本，只对 dist 生效）：
把用户原来的 `D:\Deep Learning\guidaoplus\1\`、`2\` 里「轻量、需要覆盖公共」的部分搬进 dist——
根目录 txt（k1p/k2p/Track/空轨道/生产信息/防御卡背包）、`用户参数\自制列表\高级任务0.txt(+.kill)`（1）、
`高级任务1.txt(+.kill)`（2）、`用户参数\文本\*`；并在 dist 公共根放一份 k1p/k2p。
预制轨道/预制列表/附加程序仍用公共那份，避免 dist 里出现三套 22MB 重复数据。共 28 个文件。

打包结果：`dist/FvmTrack-v6.7.2-x64` 16.0 MB、`dist/FvmTrack-v6.7.2-x64.zip` 12.7 MB
（比上一版 18.1/14.6 小，因为截图目录不再在根目录和 `用户参数\` 各存一份）。

### 5.38 「秒杀还是失败」的真凶：站点文件解析错位（P29）

用户反馈「秒杀还是失败」。这次不是没钱定位、也不是开关没开——**补丁一次都没打上**。

**日志证据**（`秒杀日志.txt`，每 200 毫秒刷一行）：

```
[19:30:43.069] 站点=普通秒杀 在可执行内存区命中（共扫 35424 KB）
[19:30:43.069] 站点=普通秒杀 定位成功 地址=0x3AC7AF7E
[19:30:43.069] 站点=普通秒杀 补丁点不是 Jcc rel32(当前=00 00 00)，跳过
```

**根因**：P27 给站点表加了第 5 段（`jmp` / `fall`），解析时三个字段整体**错位一格**。

行格式：`名称|特征码|偏移|长度|方式`，解析代码里：

```c
char *bar3 = strchr(bar2 + 1, '|');   // bar3 = 偏移后的 |
jumpOffset = atoi(bar3 + 1);          // ← 读到的其实是「长度」字段（这里恰好也是 2）
char *bar4 = strchr(bar3 + 1, '|');   // bar4 = 长度后的 |
jumpLen = atoi(bar4 + 1);             // ← 读到的是 "fall" → atoi = 0
```

于是 `jumpLen = 0`：
`ReadProcessMemory` 读 0 字节 → `current` 全 0；
`jumpLen == 2` 和 `== 6` 两个分支都不正常，走 `else`（6 字节分支）打印
「补丁点不是 Jcc rel32(当前=00 00 00)」并 `return false` —— 一次都没写。

**修法**（`docs/_patch_p29.py`）：

1. 偏移读第 3 段、长度读第 4 段、方式读第 5 段；长度字段单独 `*bar4 = 0` 截断后再 `atoi`。
2. 校验后再落地：`patternLen > 0 && (jumpLen == 2 || jumpLen == 6) && jumpOffset >= -1 && jumpOffset < patternLen`，
   不满足就**忽略该行、保留内置定义**并写日志——避免以后一个笔误把秒杀全废掉。
3. `KillInitStations()` 末尾把最终生效的站点表写进日志：

```
站点表[0] 普通秒杀 特征码=18字节 偏移=2 长度=2 方式=NOP直落
站点表[1] 浮空BOSS秒杀 特征码=13字节 偏移=5 长度=2 方式=JMP跳过
站点表[2] 特殊BOSS秒杀A 特征码=22字节 偏移=-1 长度=6 方式=JMP跳过
站点表[3] 特殊BOSS秒杀B 特征码=14字节 偏移=-1 长度=6 方式=JMP跳过
```

这样以后一眼就能看出「配置有没有被读到、读成什么样」。

**验证**：

| 自测 | 输出 |
| --- | --- |
| `--killtest:41464` | `普通秒杀 match=0x3AC7AF7C site=0x3AC7AF7E bytes=74 6A cost=31ms`；`特殊BOSS秒杀A match=0x3A9AAE4D site=0x3A9AAE63 bytes=0F 85` |
| `--killpatch:41464` | `site=0x3AC7AF7E patched=1 afterPatch=90 90` / `afterRestore=74 6A`；日志 `已打上 原字节=74 6A 补丁字节=90 90 方式=NOP直落` → `已恢复原字节` |

**顺带的打包改动**（`docs/_patch_p29b.py`）：`package.py` 不再 `rmtree(OUT)` 整体重建，
改成增量——保留用户导入的 `1\`、`2\` 与改过的列表，只覆盖 4 个 exe 和说明；
根目录历史上遗留的截图目录（现在统一放 `用户参数\`）在有同名副本时删掉。
之前每次打包都会把用户导入的配置冲掉，这也是「更新几次 k1p/k2p 就没了」的一半原因。

### 5.39 与老版（1、2 文件夹）的秒杀实现逐字节对照（P30）

用户问「你的秒杀原理跟 1、2 文件夹下的一样吗」，于是把老版 exe 拆开做了对照。

| 对照项 | 老版 `1\轨道执行器.exe`、`2\轨道执行器.exe` | 改版（本次） | 结论 |
| --- | --- | --- | --- |
| 文件 | 1,344,000 字节、10-12 19:50（两份完全相同，是改版前基线） | 1,613,8xx 字节 | 同一份源码演化而来 |
| 进程 API | `OpenProcess` / `ReadProcessMemory` / `WriteProcessMemory` / `VirtualProtectEx` / `CreateToolhelp32Snapshot` / `Module32First` / `VirtualQueryEx` 各 1 次 | 相同 | 同一套思路 |
| 日志格式串 | `定位[%s] 地址=0x%X 原字节=%s 补丁字节=%s 原字节可写=%d`、`站点=%s 已被游戏还原(可能截图/JIT)…` 等 | 相同（P25 起还加了可执行区扫描与重定位） | 同源 |
| 普通秒杀特征码 | `85 C9 74 00 C7 45 00 87 01 00 00 C7 45 00 8A 01 00 00`（8 个 `00` 是通配，文件偏移 `0xA8A6C`） | 完全一致 | **相同** |
| 浮空BOSS 特征码 | `8B 4D E8 85 C9 00 00 8B 45 AC 8B 58 38`（`0xA9ACC`） | 完全一致 | **相同** |
| 站点表结构 | 每条 0x20 字节：`{名称指针, 特征码指针, ?, 特征码长度, 跳转偏移, flag, 跳转长度, 原字节[4]}` | 字段顺序不同（我的多了 `patchMode`），数值相同 | 等价 |
| 四个站点参数 | 普通秒杀 18/2/2/`74 6A`；浮空 13/5/2/`74 41`；BOSS A 22/22/6/`0F 85`；BOSS B 14/14/6/`0F 8D` | 完全一致（我的 `-1` 表示「紧跟特征码」，老版用 `jumpOffset == 特征码长度`；两者算出的地址相同） | **相同** |

**关键差异只有「补丁字节怎么算」这一处**，老版反汇编（`0x004681C2`）：

```
004681B2: 8B 40 18        mov  eax,[eax+18h]              ; eax = 跳转长度
004681C2: 83 F8 06        cmp  eax,6
004681C5: 75 0C           jne  004681D3
004681C7: 66 C7 45 E8 E9 00  mov  word ptr [ebp-18h],0E9h  ; 6 字节 → 补丁[0] = E9
004681CD: C6 45 ED 90     mov  byte ptr [ebp-13h],90h     ;        补丁[5] = 90
004681D1: EB 06           jmp  004681D9
004681D3: 66 C7 45 E8 90 90  mov  word ptr [ebp-18h],9090h  ; 2 字节 → 90 90（NOP 直落）
```

即老版只有两条规则：

1. **跳转长度 2（`74 xx`）→ 写 `90 90`**，也就是「不跳，直落执行目标块」；
2. **跳转长度 6（`0F 85 xx xx xx xx`）→ 写 `E9` + 原 4 字节偏移 + 第 6 字节 `90`**。

对照我的实现：

- `patchMode == 1`（`fall`）→ 全部写 `90`，用于普通秒杀（`74 6A` → `90 90`）——**与老版规则 1 完全一致**；
- `patchMode == 0`（`jmp`）且 `jumpLen == 6` → `E9` + `current[2..5]`，P30 把第 6 字节补成 `90` ——**与老版规则 2 完全一致**（P30 之前这里「保持原样」，属唯一字节级差异，现已对齐）。

所以：**原理、站点、特征码、偏移、长度、原字节、补丁字节，全部与老版一致**。之前「没秒杀」不是方案错，而是两处实现 bug：P25 之前 `KillLocate` 只扫主模块（Flash 的 JIT 代码不在里面），P29 之前站点文件字段解析错位一格导致 `jumpLen=0` 一次都没写。

自测（不碰游戏，本进程造特征码）：

```
--patchtest:0  → mode=0 patched=1 afterPatch=EB 6A expect=EB 6A
--patchtest:1  → mode=1 patched=1 afterPatch=90 90 expect=90 90
--patchtest:2  → mode=2 patched=1 afterPatch=E9 02 00 00 00 90 expect=E9 02 00 00 00 90
```

真机上 `--killtest:41464` / `--killpatch:41464` 也验证过：`普通秒杀 site=0x3AC7AF7E bytes=74 6A` → `补丁字节=90 90 方式=NOP直落`，`特殊BOSS秒杀A site=0x3A9AAE63 bytes=0F 85`。

### 5.40 浮空BOSS秒杀不掉：站点方式配错 + 历史 EB 残留（P31）

用户反馈「BOSS秒杀不掉，看一下浮空秒杀的问题」。

**站点本身的位置是对的**，错在「补丁方式」：

浮空BOSS 站点的特征码是 `8B 4D E8 85 C9 74 41 8B 45 AC 8B 58 38`（`74 41` 处是通配，实际值随场景变化），
也就是：

```
mov  ecx,[ebp-18h]
test ecx,ecx
je   +0x41          ← 跳转长度 2，补丁点在这里
mov  eax,[ebp-54h]
mov  ebx,[eax+38h]
```

按老版规则（§5.39 反汇编），**跳转长度 2 一律写 `90 90`**（NOP 直落，永远执行目标块）。
我这边站点文件里却写的是 `jmp`，等于写 `EB 41` = **永远跳过** `mov eax,[ebp-54h]; mov ebx,[eax+38h]`，
BOSS 对象根本没被读出来 —— 表现就是「怎么打都不掉、秒不掉」。

修法（`docs/_patch_p31.py`）：

1. 内置站点表 `浮空BOSS秒杀` 的最后一列 `0 → 1`（jmp → fall）；
2. `轨道执行器\用户参数\文本\秒杀站点.txt` 与 dist 里同名文件的该行 `|5|2|jmp` → `|5|2|fall`，并把注释改成
   「跳转长度 2 → 90 90；跳转长度 6 → E9」。

**顺带发现的第二个坑**：`--killtest:41464` 读出的当前字节是 `EB 3F`，不是 `74 41` ——
游戏 JIT 段里还留着上一版 jmp 模式打进去的 `EB`。如果照抄当成「原字节」，
停止秒杀时又会把 `EB` 写回去，等于永远跳。修法（`docs/_patch_p31b.py`）新增：

```
static void FixHistoricPatch(KillStation &st, unsigned char *original, const unsigned char *current)
  jumpLen == 2 且 current[0] == 0xEB  → original = 74 + current[1]
  jumpLen == 6 且 current[0] == 0xE9  → original = 0F 85
```

打补丁前若读到 `EB xx`，先把 `rt.original` 修正成 `74 xx` 再写 `90 90`；停止时还原的就是正确的 `74 xx`。
日志同时打印「当前字节」与「原字节」，两者不一致时能一眼看出是历史残留。

自测（不碰游戏，本进程造特征码）：

```
--patchtest:3 → mode=3 patched=1 afterPatch=90 90 expect=90 90 original=74 3F expect=74 3F
```

真机站点表日志：

```
站点表[0] 普通秒杀   特征码=18字节 偏移=2  长度=2 方式=NOP直落
站点表[1] 浮空BOSS秒杀 特征码=13字节 偏移=5  长度=2 方式=NOP直落
站点表[2] 特殊BOSS秒杀A 特征码=22字节 偏移=-1 长度=6 方式=JMP跳过
站点表[3] 特殊BOSS秒杀B 特征码=14字节 偏移=-1 长度=6 方式=JMP跳过
```

规则可以背下来：**2 字节站点用 `fall`，6 字节站点用 `jmp`**，与老版完全对应。

### 5.41 配置迁移补齐 + 秒杀开关按独立配置生效（P32）

用户反馈：「1/2 修改的公会任务列表没有搬过来，以及秒杀时间的设定也被重置了」。

#### 一、迁移脚本升级（v2）

`docs/_migrate_configs.py` 原来只搬「根目录 txt + 列表 txt + 文本目录」这三类，用户的
`1\预制列表\公会任务.txt`（7134 字节，与公共的 7412 不同）、`1\预制列表\公会任务.txt.kill`
（672 字节）、`1\用户参数\自制列表\高级任务0.txt.kill`（230 字节）全都没过去。

新逻辑：对 `1\`、`2\` 的 `预制列表 / 预制轨道 / 附加程序 / 用户参数` 四个目录**递归比对
dist 公共**的同名文件——公共没有、或内容不同 → 复制到 `dist\<配置号>\<相对路径>`；
`.exe/.dll/.log/.pdb/.ilk` 一律跳过（老版程序不能覆盖新版）。

结果：配置1 658 个文件 1.45 MB、配置2 660 个文件 1.45 MB。

#### 二、第三个「BOSS 秒不掉」的原因：开关从来没读过独立配置

`1\`、`2\` 的 `用户参数\文本\执行器参数.txt` 里 `特殊BOSS秒杀=1`，公共是 `0`。
`轨道执行器.cpp:3810 bool enableBossKill = false;`，`:36531` 里 BOSS 站点直接
`continue; // 特殊BOSS秒杀受开关控制` —— 开关为 0 时 BOSS 站点根本不处理。

而加载顺序是：

| 行号 | 调用 | 说明 |
| --- | --- | --- |
| `:41632` | `LoadParameter()` | 读 `用户参数\文本\执行器参数.txt` |
| `:41647` | `SetConfigDir(curList + 1)` | 这时才切到独立配置目录 |

→ **`LoadParameter` 永远只读公共那份**，独立配置里的两个开关等于不存在。

#### 三、修法

```c
static void LoadKillSwitches(); // 【P32】按当前独立配置覆盖秒杀开关

static void LoadKillSwitches()
{
  char path[maxPath] = {};
  ConfigReadPath("用户参数\\文本\\执行器参数.txt", path);
  if (path[0] == 0 || !FileExist(path))
    return;
  ...
  if (strstr(line, "普通任务秒杀=") == line)
    enableKill = atoi(line + 13) ? true : false;
  else if (strstr(line, "特殊BOSS秒杀=") == line)
    enableBossKill = atoi(line + 13) ? true : false;
}
```

- `SetConfigDir()` 末尾无条件调用它（切标签、跨列表操作都会走这里）；
- `ConfigDirScope` 析构时先恢复 `g_configDir` 再调一次，否则跨列表操作后开关会停在临时配置的值；
- `ConfigReadPath` 返回 `void`（不是 bool），所以只能「先解析、再用 `FileExist` 判断」——
  一开始写成 `if (!ConfigReadPath(...))` 直接 `error C2171: 一元 '!' 不能应用于类型为 'void' 的操作数`。

#### 四、实测（`killswitch.log`，验证后已删）

故意把三份参数设成不同值（公共 `特殊BOSS秒杀=0`、配置1 `=1`、配置2 `=0`）：

| 动作 | g_configDir | 读到的文件 | kill | boss |
| --- | --- | --- | --- | --- |
| 启动（当前标签1 → 配置1） | `...\1\` | `1\用户参数\文本\执行器参数.txt` | 1 | **1** |
| 切到标签2（→ 配置2） | `...\2\` | `2\用户参数\文本\执行器参数.txt` | 1 | **0** |
| 切到标签3（无 `3\` 目录） | `[]` | 公共 `用户参数\文本\执行器参数.txt` | 1 | **0** |

→ 独立配置优先、没有就回落公共，行为正确。验证完已把三份都恢复成 `特殊BOSS秒杀=1`。

#### 五、附带更新

`使用说明.txt` 的「秒杀」一节：自定义站点补上第 5 段 `方式`（`fall`/`jmp`）与口诀，
并写明「开关也按标签的独立配置读」。

### 5.42 标签名 = 配置文件夹名 + 关闭/删除/拖动（P33）

用户需求（m08739 / m08743）：`1.仍用数字 1、2；2.启动时一次性改名成当前标签名 3.已有同名标签就拒绝并提示 4.标签直接从栏里消失，从中控台启动，把上面的标签改为可拖动 5.再加一个「删除」`，并在追问里选了「A 只换显示顺序」「B 跳号显示」。

#### 文件夹命名

| 标签情况 | 独立配置目录 |
| --- | --- |
| 没改过名（默认「高级任务0」） | `<exe>\1\`、`<exe>\2\` |
| 改过名（叫「一号机器」） | `<exe>\一号机器\` |

- `GetConfigFolderName(list)`：有自定义名返回过滤后的名字（`\ / : * ? " < > |` → `_`、去尾部空格与点），否则返回序号字符串；`SetConfigDir()` 改成 `sprintf_s(candidate, "%s%s", g_configRoot, GetConfigFolderName(list))`。
- 改名时（`RenameList`）：重名直接 `PopMessage("已存在同名标签，换个名字")` 拒绝；否则 `RenameConfigFolder(旧, 新)` + `SetConfigDir(list)` 刷新。改回默认（输入框留空）会改回数字目录。
- 启动时 `MigrateConfigFolders()` 兜底：标签有自定义名、目录还是 `<序号>\` → `MoveFileA` 一次性改名。

#### 关闭 / 删除

- 关闭是**逻辑停用**：`g_listDisabled[]` + `用户参数\列表关闭.txt`（`序号=1`）。标签栏跳过被关闭的（`RebuildTabOrder`），总控台那一行仍在、状态显示「已关闭」、按钮文案在「关闭 / 启用」间切换。
- 删除是真删：连点两次（5 秒内）才 `CloseList()`，会删列表 txt、`.kill`、独立配置目录，并把后面的标签序号补上。
- 标签栏顺序单独存 `用户参数\标签顺序.txt`（一行逗号分隔的 1 基序号）；拖动只改这个文件，不动列表文件与目录。

#### 踩到的坑

1. `RebuildTabOrder()`（4050 行附近）用到 `g_listDisabled`，但它定义在 37843 行之后 → `error C3861 / C2065`。补 `extern bool g_listDisabled[maxListNum];` + `void LoadListDisabled();` 前向声明。
2. `_cap.click` 内部固定 `sleep(0.9)`，用它连点两次凑不出 400ms 的双击 → 改名要靠「连发 `WM_LBUTTONDOWN/UP` 两次、间隔 0.10s」的自写双击；同理删除的两次点击必须自己控间隔。
3. 删除的二次确认窗口一开始写 3 秒，用 `_cap.click`（每次自带 0.9s 等待）点时两次间隔约 3.5 秒，判定超时、删不掉 → 放宽到 **5 秒**。
4. 关闭/启用的按钮在操作列第 3 个（物理 x ≈ 1600，不是 1421），点错会落到「最近错误」列并误触「点行切到该列表」。

#### 验证

| 操作 | 结果 |
| --- | --- |
| 双击「列表」格改名「一号机器」 | `用户参数\列表名称.txt` = `1=一号机器`；`x64\Release\1\` → `x64\Release\一号机器\`（`marker.txt` 仍在）；标签栏与表格同步显示 |
| 点「关闭」 | `列表关闭.txt` = `1=1`；标签栏从 6 个变 5 个（跳过它）；当前标签自动切到下一个可见的；状态「已关闭」、按钮变「启用」 |
| 点「启用」 | `列表关闭.txt` 清空；标签回来、状态回「空闲」 |
| 拖「一号机器」到第 4 位 | `标签顺序.txt` = `2,3,4,1,5,…`；标签栏顺序变，**总控台表格行顺序不变** |
| 连点两次「删除」（5 秒内） | `列表数量.txt` 5→4、`高级任务4.txt` 被删、该行与标签都消失、后面序号补上 |

### 5.43 标签数 = 磁盘上的配置文件夹数（P34）

用户要求（m08997/m09009）：「按理说应该只有两个 1 和 2，因为线下只有这两个文件夹，如果多创建就多几个文件夹，里面有预制的几个文件夹配置」；确认「添加按钮留着 / 关闭重启后仍隐藏 / 手动建的非数字文件夹也认 / 标签名 = 文件夹名」。

改动前后对照：

| 行为 | 改动前 | 改动后 |
| --- | --- | --- |
| 标签数量 | `用户参数\列表数量.txt` 里的数字 | 扫 `<exe>\` 下的配置文件夹（有 `用户参数` 子目录的才算） |
| 标签顺序 | 序号 1..N | 纯数字文件夹按数值排序在前，其它名字按字典序接在后面 |
| 添加列表 | 只建一个 `高级任务N.txt` | 建 `<下一个空号>\用户参数\自制列表\`，并把默认列表写进去 |
| 删除列表 | 删 txt + 文件重排 | `RemoveFolderRecursive(<exe>\<文件夹名>)` + 重扫 |
| 关闭列表 | 写 `用户参数\列表关闭.txt` | 往该文件夹里写 `.disabled` 标记，扫目录时跳过 |
| 列表文件 | 按标签序号硬套 `高级任务<序号>.txt` | `ResolveAdvancePath()` 扫该文件夹里**非空**的 `高级任务*.txt`，取不到的才用公共那份 |

新增函数（`轨道执行器/轨道执行器.cpp`）：`IsDigitFolderName`、`LooksLikeConfigFolder`、`HasDisabledMark`、`ScanConfigFolders`（返回文件夹数，同时填 `g_configFolders[]`、`g_configFolderDisabled[]`、同步 `g_listDisabled[]`）、`ResolveAdvancePath(list)`、`ReloadAllLists()`。

踩到的 4 个坑：

1. **`SaveListTo` 只写不读叠加**（`:24349`）：`fopen_s(&f, path, "w")` 直接用 `plot[list].advancePath`（相对路径），所以不管当前是哪个标签，编辑结果全写回公共 `用户参数\自制列表\高级任务N.txt`，独立配置文件夹里那份永远是导入时的旧数据。修法：函数开头 `ConfigWritePath(path, configPath)` 后改指针。
2. **`LoadListDisabled()` 把扫描结果冲掉**：它开头 `for (...) g_listDisabled[i] = false;` 再从 `列表关闭.txt` 读，导致 `.disabled` 标记失效、重启后关掉的标签又冒出来。改成只从 `g_configFolderDisabled[]` 同步，`SaveListDisabled()` 变空函数。
3. **`AddList()` 的 `SaveList` 写错目录**：`g_configDir` 还停在上一个标签，写出来的是旧目录的列表。修法：`SaveList` 之前先 `SetConfigDir(curList + 1)`。
4. **GUI 坐标**：总控台按钮的客户区 y = 截图 y - 33；表格行高约 39px（第 1/2/3 行客户区 y = 182/221/260）；操作列四个按钮 x = 1500(启动)/1548(停止)/1600(关闭)/1650(删除)。

实测闭环（`x64\Release\` 里只放 `1\`、`2\`）：启动 2 个标签 → 点「添加列表」得到 `3\用户参数\自制列表\高级任务2.txt` 且标签 3 个 → 第 3 行连点两次「删除」→ `3\` 消失、标签回 2 个 → 第 2 行点「关闭」→ `2\.disabled` 生成、标签剩 1 个 → 重启仍是 1 个 → 点「启用」→ 标记删除、标签恢复 2 个。
截图：`docs/shot_p34_scan.png`（2 标签）、`docs/shot_p34_add.png`（添加后）、`docs/shot_p34_deleted.png`（删除后）、`docs/shot_p34_disabled.png`（关闭后）、`docs/shot_p34_restart.png`（重启仍隐藏）、`docs/shot_p34_enabled.png`（启用恢复）。

#### 补充：标签名严格等于文件夹名（P34g/h/i）

用户要求：「标签名 = 文件夹名：文件夹叫 1 就显示『高级任务0』 错了 要严格同名」。

- `GetListDisplayName(int list)` 改成直接返回 `g_configFolders[list-1]`（文件夹名），不再有 `高级任务%d` 这种默认名；越界时返回序号字符串。
- `RenameList()` 改成：净化输入 → 与其它 `g_configFolders[]` 查重（重名弹「已存在同名文件夹，换个名字」）→ `RenameConfigFolder(旧, 新)` → 更新 `g_configFolders[list-1]` → `SetConfigDir(list)`。不再写 `用户参数\列表名称.txt`。
- 顺带把另外两处还在拼「高级任务N」的地方改成 `GetListDisplayName()`：关联列表下拉框（`:6820` 附近）、`InitTaskParam()` 里的 `param[task].title`（`:35026` 附近，就是列表页脚那个「◀ 名字 ▶」）。
- 编译坑：`g_configFolders` 定义在 `GetListDisplayName`（`:4858`）之后（`:4903`），要补 `extern char g_configFolders[maxListNum][64];` 与 `extern int g_configFolderNum;`（`error C2065: "g_configFolderNum": 未声明的标识符`）。

实测：`1\`、`2\` 启动 → 标签与总控台「列表」列都显示 `1`、`2`（`docs/shot_p34_dash_names.png`）；双击「列表」格把 `1` 改成 `一号机器` → 目录 `1\` 变 `一号机器\`、标签与表格同步（`docs/shot_p34_renamed.png`）。

### 5.44 删除确认改红底「确认」+ 添加列表不跳转（P35）

用户反馈：「删除变成确认删除越界了，改成红色底的『确认』就行；添加列表后不要立刻跳转」，并明确「不设置 5s」「不继续点击就恢复成灰色的删除」。

- `DrawDashButton()` 加第 8 个参数 `bool isDanger = false`（默认 false，其它按钮不受影响）：`true` 时底色 `RGB(170,40,40)`、文字白 `RGB(255,255,255)`。
- 删除按钮文案 `确认删` → `确认`（两个字，40px 按钮放得下），确认态传 `isDanger = true`。
- **去掉倒计时**：`isPendingDelete = (g_pendingDeleteId == id)`，不再比较 `g_pendingDeleteTick`。
- 取消条件改成「点了别处」：`HandleDashboardClick()` 开头先 `int previousPendingDelete = g_pendingDeleteId; g_pendingDeleteId = 0;`，只有点中的正是同一个「删除」按钮且 `previousPendingDelete == instanceId` 时才 `CloseList()`。
  - 坑：清掉 `g_pendingDeleteId` 后必须 `isRepaintRequired = 1`，否则红色的「确认」不会重绘回灰色（第一次实测就是卡在这里）。
- `AddList()` 末尾不再 `SwitchToList()`：记住 `oldCurList`，生成完新标签的列表文件后把 `curList` / `g_activeInstance` / `g_configDir` 全部还原，界面停在原处（在总控台就还在总控台），用户自己点新标签进去。

实测（`x64\Release\`）：点「删除」→ 第 1 行变红底白字「确认」（`docs/shot_p35_confirm.png`）；点表格空白 → 恢复灰底「删除」（`docs/shot_p35_cancel.png`）；连点两次 → `1\` 目录删除、标签与行数减一（`docs/shot_p35_deleted.png`）；点「添加列表」→ 标签多一个「3」但界面仍停在总控台、右上仍是「列表 1 / 3」（`docs/shot_p35_add.png`）。

### 5.45 总控台序号列 / 排序持久化 / 翻页移除（P36）

用户口径（m09461）：「D + A；双击序号 弹框改数字 然后用户自己点表头排序，一键执行一定是从上到下依次执行」。

九项改动：

| # | 需求 | 落点 |
| --- | --- | --- |
| 1 | 去掉列表视图标题行的 ◀ ▶ 翻页 | 删 `RegisterHorizontalAdjust(2, FindButton(buttonParameter[1],0,0), 2507, 3507)` 与 `Adjust(curList, 0, listNum-1, 1, 2507, 3507)`；`PaintHorizontalAdjust(FindButton(buttonParameter[1],0,0))` 一并删掉（只留居中列表名） |
| 2 | 右上「列表 x / y」分母改成可见标签数 | 先 `for (checkIndex…) if (!g_listDisabled[checkIndex]) { visibleTotal++; if (checkIndex==curList) visibleIndex=visibleTotal; }` 再 `sprintf_s` |
| 3 | 单击总控台行完全无效果 | `HandleDashboardClick` 尾部「点行内其它位置」改成 `if (xPos < GetColumnLeft(6)) return;` |
| 4 | 双击行打开（「列表」列改名，其它列打开；关闭的自动启用） | `DashboardMouseUp` 里 `kind==2` 的 400ms 双击判定 → `column==0 ? EditListSeq : OpenListFromDashboard`；`OpenListFromDashboard` 内部先 `EnableList` 再 `SwitchToList` |
| 5 | 最左「序号」列，双击弹框改数字 | `dashColumnNum` 6→7，新列序 **0 序号 / 1 状态 / 2 列表 / 3 任务名 / 4 关卡 / 5 最近错误 / 6 操作**；`g_colIndex=56`；`EditListSeq()` 用 `NewInputBox`；数值存 `用户参数\列表序号.txt`（`文件夹名=序号`） |
| 6 | 点表头排序并永久保存 | `GetColumnSortKey` 改为 `column<=5 ? column : -1`；`CompareDashboardRow` 统一比较；`ToggleDashboardSort` 末尾 `SaveDashboardLayout()`；ini 增 `colIndex=/sortKey=/sortAsc=` |
| 7 | 「全部开始」按序号从上到下依次启动 | `BroadcastCommand(command==1)` 先按 `GetListSeq` 插入排序，再跳 `IsListDisabled` 依次 `HandleCommandFor(id, 1)` |
| 8 | 内部按位置定位配置，改名不影响运行 | 一律用 `g_configFolders[list]` 下标，不再依赖标签名 |
| 9 | 关闭状态存 `总控台.ini` 的 `disabled=` | 新增 `g_disabledFolders[][64]`/`AddDisabledName`/`RemoveDisabledName`/`IsFolderDisabledName`/`MergeMigratedDisabled`；`MigrateDisabledMark()` 读旧 `<folder>\.disabled` 记名字后删文件；`main()` 里 `ScanConfigFolders()` **之前**先 `LoadDashboardLayout()` |

踩到的坑（都实测定位过）：

1. **双击没反应**：`DashboardMouseDown` 开头把 `g_pressSlot` 置 0 且行分支不更新，双击时 `column = g_colOrder[0] = 0` 恒等于「序号列」，于是每次都去弹「修改序号」而不是打开列表。修法是在行分支补 `g_pressSlot = GetDashboardSlotAt(logicalX);`。
2. **红色「确认」不回灰**：清 `g_pendingDeleteId` 后没置 `isRepaintRequired = 1`；且 `GetDashboardSignature()` 不含 pending 状态，签名不变就不重绘。
3. **`.disabled` 重启后又出现**：`LoadListDisabled()` 开头清空 `g_listDisabled[]` 再用旧文件覆盖，把扫描结果冲掉。
4. **`disabled=` 读到但扫描时还没读**：`main()` 里 `LoadDashboardLayout()` 必须在 `ScanConfigFolders()` 之前。

实测：序号列显示并按序号排序（`docs/shot_p36_seq.png`）；点「序号」表头变降序 + ini 写 `sortKey=0/sortAsc=0`（`docs/shot_p36_sort.png`）；重启后排序保持（`docs/shot_p36_persist.png`）；双击关闭的标签自动启用并切入（`docs/shot_p36_opened.png`）；标题行箭头已消失（`docs/shot_p36_title.png`）。

补记（用户报「填 7、8 都没反应」）：`EditListSeq` 里原本写 `if (NewInputBox(...) != 0) return;`，但 `NewInputBox` 内部是 `DialogBoxParamA`，成功时 `EndDialog(hDlg, IDOK)` 返回 **1**、取消返回 **2**，永远不会是 0 —— 于是每次都在第一行就 return 了。改成 `!= IDOK` 后实测：双击序号列 → 填 7 → `用户参数\列表序号.txt` 写出 `1=7`，表格立刻按新序号重排（`docs/shot_p36_seq7.png`）。

已知限制：`NewInputBox` 的 Edit 控件拒绝程序化 `WM_SETTEXT`（`_dialoga.fill` 返回 `edit=''`），所以「改序号」这一步只能人工点，序号生效逻辑用直接写 `用户参数\列表序号.txt` 验证过。

### 5.46 截图目录：独立目录缺的图回落到公共目录读（P38）

用户要求：「改成小目录里不存在的读公共目录」——不要物理复制。

**旧行为**：`LoadUserShotToTemp`（`轨道执行器/轨道执行器.cpp:956`）先用 `ConfigReadPath` 取目录，只要 `<配置>\用户参数\自定卡槽` 存在就**只读它**。而迁移脚本只搬了「与公共不同」的图，于是配置 1 的目录里只有 18 张，缺小火炉 → 检查任务时报「自定卡槽中没有小火炉截图」。

**新行为**（`docs/_patch_p38.py` + `_p38b.py` + `_p38c.py`）：

| 改动 | 内容 |
| --- | --- |
| `LoadUserShot` 签名 | 加 `const char *fallbackFolder` 参数（nullptr = 不回落到公共） |
| 合并列表 | 先按 `folder` 取文件列表；若 `fallbackFolder` 存在且与 `folder` 不同，再扫公共目录，`_stricmp` 去重后追加 |
| 记录来源 | 新增 `static char srcDir[maxShotNum][maxPath]`，每张图记住它实际来自哪个目录，读图时 `sprintf_s(path, "%s\%s", srcDir[i], shotList[i])` |
| 五处调用 | 清理背包 / 自定卡槽 / 自定图像 / 角色名 / 兑换物品，各传一次 public 目录（若解析结果就等于公共路径则传 nullptr） |

**踩到的两个坑**（都是 `srcDir` 与 `shotList` 不同步）：

1. `自定卡槽` 的精排序里 `SwapStr(customList[minCode], customList[code1])` 只换了文件名 → 补 `SwapStr(srcDir[minCode], srcDir[code1])`（`_p38b.py`）。
2. 粗排序 `qsort(customList, filesNum, ...)` 是整个数组重排，`srcDir` 原地不动 → 整体错位。修法：排序前把「文件名 + 来源目录」各存一份 `static` 副本，qsort 之后按文件名反查回填（`_p38c.py`，O(n²) 但 n≈140 无所谓）。

**症状特征**：错位后拼出「独立目录 + 公共文件名」这种不存在的路径，`GetBitmapRect` 读不到 → 报【`<路径>`】尺寸错误，而报错里的路径指向一个根本不存在的文件。

验证：把 `1\`、`2\` 里与公共 md5 相同的图删掉（配置1 删 179 张、配置2 删 177 张，`自定卡槽` 回到 18/20 张、一张小火炉都没有），启动与切标签 2 都**没有报错弹窗**，公共 122 张被正确合并读入。

### 5.47 导入配置面板排版修正 + FitTextToWidth 的 sizeof 坑（P39）

用户报「导入配置的界面错位了」，截图显示来源框、目标标签、勾选项都挤在一起。

| 问题 | 原因 | 修法 |
| --- | --- | --- |
| 「目标标签：」压在来源框底边上（间距 2px） | 来源框 `py+46..py+72`，标签文字画在 `tagTop - 22 = py+70` | 标签文字改 `tagTop - 28`，`tagTop` 从 `py+92` 提到 `py+96`（绘制与点击判定**两处**同步改，否则点击热区错位） |
| 16 个标签时勾选项和按钮重叠 | 面板高度固定 344，标签占 2 行会把勾选区和按钮挤到一起 | `GetImportPanelRect` 里 `h += (ceil(listNum/8) - 1) * 30` |
| 来源路径太长画出面板 | 直接 `outtextxy` 整串 | 用 `FitTextToWidth(srcRaw, pw - 48, ...)` 截断 |

**另一个更隐蔽的 bug**：`FitTextToWidth`（P22 引入，标签名/任务名/导入来源都在用）末尾写的是

```c
if (best >= (int)sizeof(out))   // out 是 char*，sizeof 是指针大小 = 4！
  best = (int)sizeof(out) - 1;
```

于是任何需要截断的字符串都被砍到 3 个字节（一个汉字 + 省略号），所以修之前来源那行只显示「`D…`」、标签栏稍长一点就只剩「`高…`」。改成 `if (best >= outSize - 1) best = outSize - 1;` 后就正常了。

验证：`docs/shot_p39_panel.png` —— 来源显示到 `D:\Deep Learning\guidaoplus\FvmTrack- mai…`，五个勾选项文字全部在框内，确定/取消居中。
- 补记：第一版把 `tagTop` 只提到 `py+96`、文字放 `tagTop - 28`（= `py+68`），比原来更靠上，反而更挤；最终值是框底 `py+72` → 文字 `py+86` → 按钮 `py+104`。

### 5.48 组队邀请「搜索框粘不上名字」整链路加固（P46）

用户报：组队任务第一次查找队友时，房主好友界面的搜索框被粘成空，随后「未找到队友名字」。一开始怀疑粘贴端，真机把底层动作拆开逐段复刻后，问题不在「粘不进去」，而在下面三处叠加。

| 缺陷 | 实测证据 | 修法 |
| --- | --- | --- |
| 10 次退格清不干净搜索框 | 先粘 `FvmTestName123`（14 字符）再粘 `zzzi`，输入框实测变成 `FvmTzzzi`——退格只删掉 10 个（`docs/_probe_shots/stage_fr_paste.png`） | `ClearFriendInputBox`：先 Ctrl+A 全选再 `VK_DELETE`，随后 15 次退格兜底；点击位置从 692 移到 600（692 距输入框右缘只剩 5px，白区到 x≈695、边框到 697、「搜索」按钮从 700 起） |
| 三击之间零间隔 | 冷状态（先点场景空地取消选中、清空剪贴板）能复现复制失败：剪贴板保持为空 → Ctrl+V 粘不出东西 | 三击之间加 `CheckSleep(80)`，三次之后再等 350ms，让 Flash 认成三击再选词 |
| 全链路零校验 | 剪贴板空 → 粘贴无效 → 输入框空 → 点搜索 → 游戏弹「您输入的用户名为空，请重新输入」，列表原地不动 → `WaitPictures("加为好友")` 必然超时 → `ReportError` 中断任务 | 复制后先 `CompleteClipboard()` 再 `GetClipboardString()` 校验（空串 / 超 24 字符都算失败）；粘贴后用 `ReadSelectedText`（Ctrl+A→Ctrl+C 读回）比对；最多重试 3 轮，全失败时先关好友界面，再按原因（剪贴板空 / 校验不一致）分别报错 |

配套改动：

- `CatchInviteeName` 成功后补 `work[task].IsLightNameMatched[account] = true`——这个标志原来只写不读、且从不复位，抓过还会重复抓。
- 新增四个函数（`轨道执行器.cpp:24063` 起）：`bool ReadSelectedText(int task, int account, char *dest, int destSize)`、`void ClearFriendInputBox(int task, int account)`、`bool CopyInviteeName(int task, int account, char *dest, int destSize)`、`bool PasteInviteeName(int task, int account, const char *expect, char *actual, int actualSize)`。

验证（真机，两个号同在一个大厅，非模拟）：

1. 新时序端到端：先制造残留读回 `zzziFvmTestName123` → 新逻辑清空后读回空串 → 三击 + Ctrl+C 得 `zzzi` → 粘贴后读回 `zzzi`，无残留。
2. 对照原时序：粘贴端本身连做 10 轮，成功率 10/10（点输入框 → 退格 → 粘贴 → Ctrl+A/Ctrl+C 读回），证明「粘不进去」不是主因。

顺带记一个 ctypes 坑：读剪贴板时 `GlobalAlloc` / `GlobalLock` / `GetClipboardData` 必须显式设 `restype = ctypes.c_void_p`，否则 64 位句柄被截成 32 位，报 `OSError: exception: access violation writing 0x0000000000000000`。

## 5.49 P47：附加程序资源纳入配置叠加（公会任务读错配置）

**现象**：用户报「公会任务执行时没有先读 `1\` 文件夹下的，而是读的公共」。

**根因（三条同时成立）**

1. `附加程序\` 目录整体没走叠加。P19 的 `ConfigReadPath` 只覆盖了「用户参数」「预制列表」「预制轨道」和 `附加程序\文本\营地领奖.txt` 一处；其余全是裸 `fopen_s(相对路径)`：
   - `LoadLevelTable()` 轨道执行器.cpp:22142 → `附加程序\文本\关卡全称表.txt`
   - `LoadUpgradeParam()` 轨道执行器.cpp:2026 → `附加程序\文本\强化参数.txt`
   - `LoadCustomPage()` 轨道执行器.cpp:15626 → `附加程序\文本\选卡翻页位置.txt`
   - `LoadProgress()` 轨道执行器.cpp:35212 → `附加程序\文本\进度条颜色.txt`、`鼠头颜色.txt`
   - `LoadNormalLevel()` 轨道执行器.cpp:35266 → `附加程序\文本\普通关卡.txt`
   - `LoadSequence()` 轨道执行器.cpp:22187 → `附加程序\文本\公会任务顺序表.txt`、`情侣任务顺序表.txt`
   - `LoadGuildImage()` 轨道执行器.cpp:12392 → `附加程序\公会任务\%d.png`、`进行中.txt`
2. 加载时机：`LoadImageAndText` 线程在轨道执行器.cpp:42938 就起来了，而 `SetConfigDir(curList + 1)` 直到轨道执行器.cpp:43240 才执行 —— 线程里这些加载全在 `g_configDir` 为空时完成，必然落到公共。
3. 这些全局数组只加载一次，切标签不重载，所以「哪个标签」从来没参与过决策。

**证据**：dist 下同一套文本，「公共」与 `1\` 的 md5 全部不同（关卡全称表 b215bee9 / 971ba1ea、普通关卡 817c6f9c / 8897d5c1、进度条颜色 80f472f3 / e54a27ba、鼠头颜色 f94cbdb7 / c4f6ad04、强化参数 a29db7f6 / 27f7db70、选卡翻页位置 7ebe337e / 254b635e、跨服关卡 6d43fcf9 / b27f1169、公会任务顺序表 813f8036 / f00b8e97）——用户确实按标签定制过，但一个都没生效。

**改动**

- 上述 7 个加载函数统一改成 `ConfigReadPath(rel, path)` 之后再 `fopen_s(&f, path)`，路径变量从 `const char path[]` 改为 `char path[maxPath]`。
- 新增 `ReloadConfigAssets()`（轨道执行器.cpp:42837 前定义，前置声明放在 `ConfigDirScope` 前）：按 `LoadNormalLevel → LoadLevelTable → LoadSequence → LoadGuildImage → LoadProgress → LoadUpgradeParam → LoadCustomPage` 顺序重载。顺序不能乱：`LoadSequence` 要用 `levelTable` 把 type/level 换成 code。
- 重载入口两处：启动时在 `SetConfigDir(curList + 1)` + `LoadHallNamesForCurrent()` 之后调用一次；`SwitchToList()` 里 `SetConfigDir` 之后调用，切标签即按新标签重载。
- 保护：`!isLoadFinished` 时直接返回（后台线程还没跑完，避免数据竞争）；任一 `reserve[task].isTaskStarted` 为真时直接返回（任务运行中不换资源）。
- `LoadGuildImage()` 补了 `fopen_s` 的失败判断：原来 `进行中.txt` 缺失时会拿空 `FILE*` 去 `fgetc`，改成 `return` 保留默认值。
- `--configtest` 增加 `addonText` / `addonGuild` 两条探针，把「附加程序」两条代表性的 `ConfigReadPath` 解析结果写进 `configtest.log`。
- 把公共 `附加程序\公会任务\`（80 张任务名 png + `进行中.txt`，177 KB）复制到 `1\`、`2\`，让各标签可以直接改自己的任务名图库。

**注意**

- `guildSequence` 目前只有 `LoadSequence()` 写入，而 `GetSequence()`（轨道执行器.cpp:24426）/ `GetSequenceSize()`（轨道执行器.cpp:24415）全代码没有调用者（疑似死代码）；公会识别实际走 `LoadGuildImage` 的图片匹配（`ReadGuild` → `IsGuildEqual`）。所以「读对顺序表」目前是空转，真正生效的是任务名图库和关卡表。
- 重载 `LoadNormalLevel()` 会重跑 `InitTicket()`；若某标签的 `普通关卡.txt` 条目比公共少，`levelName` 等数组可能残留旧值。当前 `1\`、`2\` 与公共条目数一致，无影响。

**验证**

- `--configtest`：list=1 / list=2 时 `addonText` 解析到 `1\附加程序\文本\关卡全称表.txt`、`2\附加程序\文本\关卡全称表.txt`，`addonGuild` 同理，`ConfigExists` 均为 1。
- 编译 exit 0，仅剩既有警告；启动后任务列表 16 行正常载入，无缺失文件提示。


## 5.50 P48：.kill 秒杀间隔走配置叠加，插入任务时同步行号与预制值

**现象**：用户报「公会任务插进来的三个任务，秒杀列还是 0s（显示 `-`），但我在 `1\` 里设的是别的数值」。

**`.kill` 的格式与语义**（原本就有，未改）：每行 `行号=值`，行号 1-based（= order + 1）；`-1` = 本行不秒杀、`0` = 用全局默认间隔（`int killInterval = 1000` 轨道执行器.cpp:3878）、`> 0` = 该行秒杀间隔毫秒。总控台显示规则见轨道执行器.cpp:36490：type == 5 或值 < 0 → `-`，值 == 0 → 「立即」，> 0 → 数字。

**三处缺陷**

1. **`.kill` 路径没走配置叠加**。`plot[list].advancePath` 是相对路径（`ResolveAdvancePath` 轨道执行器.cpp:39295 拼出 `用户参数\自制列表\高级任务0.txt`，不带标签目录），而 `KillRowValue`（原轨道执行器.cpp:37211）`sprintf_s(path, "%s.kill", advancePath)` 之后直接 `fopen` —— 读到的是 cwd 下**公共**那份；`WriteKillRow` 同理，写也写进公共。读 `.txt` 的 `LoadListFrom` 是走 `ConfigReadPath` 的（轨道执行器.cpp:24520 附近），两边不一致，所以「列表是标签的、秒杀是公共的」。
2. **预制列表的 `.kill` 从来没被读**。全代码 `.kill` 只出现在 4 处：37214 读、37242 写、39734/39735 导入时拷贝。用户在 `预制列表\公会任务.txt.kill` 里设的值，`InsertMission` 完全不看 —— 它只拷 `Advance` 结构，而 `killInterval` 来自 `.txt` 第 17 字段（老文件只有 16 字段，走轨道执行器.cpp:24621 的默认 0）。
3. **插入行导致 `.kill` 行号错位**。`InsertMission`（:34258）和 `InsertCampMission`（:34322）把 `plot[list].advance` 整体后移 N 行，却不动 `.kill`。每插一次任务，插入点之后所有行的秒杀值就串到别的任务上一次。

**用户数据佐证**：`1\预制列表\公会任务.txt.kill` = `1=3000 2=3000 3=-1 4=0 5=0 6=0`；`1\用户参数\自制列表\高级任务0.txt.kill`（10-21 19:58，230 B，31 条）= `1=-1 2=-1 3=-1 4=-1 5=2000 … 18=3000 19=-1 …`；公共 `用户参数\自制列表\高级任务0.txt.kill`（10-21 22:09，54 B）= `1=2000 2=0 3=0 …`。两边内容完全不同。

**改动**

- `KillRowValue`：`advancePath + .kill` 先拼到 `rel`，再 `ConfigReadPath(rel, path)` 后 fopen。
- `WriteKillRow`：同样改成 `ConfigWritePath(rel, path)`，改完的秒杀值写进当前标签自己的目录（呼应 P44「执行器参数只读写公共、其余按标签」的划分）。
- 新增 `int ReadPresetKillValue(const char *presetRel, int order)`：拼 `presetRel + ".kill"` 走 `ConfigReadPath`，按 `row == order + 1` 取值，读不到返回 0。
- 新增 `void ShiftKillRowsForInsert(int list, int fromOrder, int count, const int *values)`：读当前 `.kill` 到 `static int rows[2048] / vals[2048]`，把 `rows[i] > fromOrder + 1` 的记录整体 `+= count`，新行 `fromOrder + 2 + i` 写入 `values[i]`，冒泡排序后整文件重写。
- `InsertMission`：插入前先按 `todayMission[i]` 从 `预制列表\公会任务.txt`（`level == 0`）或 `预制列表\情侣任务.txt` 读出各自的秒杀值，再调 `ShiftKillRowsForInsert(list, missionOrder, todayMissionNum, presetKill)`。
- `InsertCampMission`：同样读 `预制列表\营地任务.txt` 的 `.kill`，再调 `ShiftKillRowsForInsert`。

**验证**：启动后总控台第 1~4 行秒杀列由 `2000 / 立即 / 立即 / 立即` 变成 `- / - / - / -`，第 5 行仍是 `2000`，第 6 行仍是「立即」—— 与 `1\用户参数\自制列表\高级任务0.txt.kill`（`1=-1 2=-1 3=-1 4=-1 5=2000`，第 6 行无记录 → 默认 0）逐行吻合，证明叠加读生效。编译 exit 0，`2 functions were new`，仅剩既有警告。

**注意**

- 这次只修「以后不再错位」，**已经错位的历史数据不会自动纠正**。如果某份列表的秒杀值看起来串行了，需要手动重设一遍。
- `.kill` 行号是 1-based，和界面上的 ID 列一致（ID = order + 1），不是数组下标。
- `ReadPresetKillValue` 只读、不写；预制列表的 `.kill` 仍然由「编辑预制列表时改秒杀」来产生（`EditKillInterval` → `WriteKillRow` 那条链路），只是现在写对了目录。

## 5.51 P49：`.kill` 改为「加载时合并进内存」，秒杀间隔回到原版语义

**现象**：用户先报「秒杀写的 6000ms，实际是 0 秒」，随后纠正方向：「秒杀间隔应该是 .kill 控制的，看原版跟 .kill 的交互逻辑」；再补充「公会任务是读取列表，列表里是秒杀几秒就是几秒，跟本体没关系」。

**原版实现**（反汇编 `1\轨道执行器.exe`，ImageBase 0x400000）

- 写：函数 `00437050`，`sprintf("%s.kill", advancePath)`（`0x4A9A58`）→ `fopen(..., "w")`（`0x4A2BE8`）→ 逐行 `fprintf(f, "%d=%d\r\n", i + 1, advance[i].killInterval)`（`0x4A9A60`）→ `fclose`。整表导出，值取内存结构体，`Advance` 步长 `0x268`。
- 读：`004679B4` 起，`fopen(path, "r")` → `fgets(128)` → `sscanf("%d=%d", &row, &value)`（`0x4A9A68`）→ `advance[row].killInterval = value`（`imul ecx,ecx,268h; mov [ecx+esi-18h],eax`），并用 `loaded[row]` 标记该行有记录。
- 读后修正（`00467A89`–`00467ACB`）：`type == 5` → `killInterval = -1`（识别任务模板本身不战斗）；`killInterval > 0 && !loaded` → 强制 `3000`（`0xBB8`）；`type >= 18` → `-1`。
- 运行时（`0046892D` / `00468A60`）只用 `advance[i].killInterval`：`-1` 恢复原字节、`0` 按 `1000 ms`（`cmp eax,3E8h`）节流、`> 0` 按该值节流；`00468A60 cmp eax,edx; jb skip` 是**无条件**节流。

**我们的错误链路**

1. `LoadListFrom`（轨道执行器.cpp:24591）从 `.txt` 第 17 字段读 `killInterval`，而预制列表每行只有 16 字段 → 24623 落成 0。
2. `InsertMission`（:34293）`advance = missionAdvance[todayMission[i]]` 是整行拷贝，拷过去的 `killInterval` 也是 0。
3. 运行时 `KillRowValue`（P48 版）**每次 fopen 主列表的 `.kill`**，插入的行在里面没有记录 → `return 0` → `interval` 回落 `killInterval = 1000` 或被当成「立即」，于是「写的 6000，实际 0 秒」。
4. `KillService` 用 `!needLocate &&` 把节流短路了，与原版的无条件节流不符。

**改动**

- 新增 `void MergeKillFile(Advance *advance, int advanceNum, const char *txtPath)`：`sprintf_s(rel, "%s.kill", txtPath)` → `ConfigReadPath` → 逐行 `sscanf_s("%d=%d")` → `advance[row - 1].killInterval = value`（`row` 限 `1..advanceNum`）→ 末尾对 `type == 5` 强制 `-1`。
- `LoadListFrom` 在 `fclose(f)` 之后调用 `MergeKillFile(advance, advanceNum, path)`。主列表与预制列表（`GUILD` / `LOVER` / `CAMP`）都走这个函数，各自的 `.kill` 都会在加载时合并。
- `KillRowValue` 改为 `return plot[list].advance[order].killInterval;`（越界返回 0），不再 fopen。
- 删除 `ReadPresetKillValue`（函数定义 + 前置声明）。
- `InsertMission` / `InsertCampMission` 的 `presetKill[i]` 改为取 `plot[list].advance[missionOrder + 1 + i].killInterval`（新行已由整行拷贝带进预制列表的值），仍交给 `ShiftKillRowsForInsert` 同步 `.kill` 行号。
- `KillService` 节流改为无条件：`if (rt.lastWriteTick != 0 && nowTick - rt.lastWriteTick < (DWORD)interval) continue;`；`rt.pid != pid` 分支补 `rt.lastWriteTick = 0;`。

**验证**：新包启动后总控台秒杀列第 1~4 行 `-`、第 5 行 `2000`、第 6 行起「立即」，与 `1\用户参数\自制列表\高级任务0.txt.kill` 的 `1=-1 2=-1 3=-1 4=-1 5=2000` 逐行吻合 —— 此时 `KillRowValue` 已经不读文件，能显示这个结果说明 `MergeKillFile` 的合并生效。编译 exit 0，`1 functions were new`（= `MergeKillFile`）。

**注意**

- `.kill` 里的 `0` 与「全局 `killInterval`」是两回事：`0` 在原版里固定按 1000 ms 节流，现在我们也一样（`interval` 下限 100，见 :37402）。
- 读不到 `.kill` 时 `MergeKillFile` 直接返回，`killInterval` 保持 `.txt` 里的值（老文件即 0），不会凭空写值。
- 预制列表的秒杀间隔靠 `InsertMission` 的整行拷贝继承，所以**以后再改预制列表的 `.kill`，要重新插一次任务才生效**；已插入的行不受影响。

## 5.52 P50 秒杀间隔改成「脉冲开关」（照桌面版实测节奏）

**现象**：给公会任务的行设了 `6000`（6 秒），进关后怪一出现就死，等于 0 秒秒杀；`秒杀日志.txt` 里普通秒杀 `定位成功` 后只打了一次 `立即秒杀(常驻)已打上`，此后一分钟内没有任何重打，补丁一直挂着。

**根因**：我们打的是 `85 C9 74 xx → 85 C9 90 90`（把「怪已死就跳走」改成永远走死路），**打上之后不撤销，等于整局都在秒**。`.kill` 里的间隔只被用来节流「多久允许重新定位并重打一次」，而重打一个已经是补丁的地址没有意义 —— 所以设 6000 和设 0 表现一样。

**参照物（`C:\Program Files (x86)\MSDZLS Desktop` 桌面版）**：用同样的特征码、同样的补丁字节，但它是**脉冲**：

- 进程树 `游戏窗口.exe`(22308) → `cefview(e_pair).exe`(22544) → 游戏进程 **22220**（日志 `游戏PID find 22220`；接口就是 `OpenProcess` + `ReadProcessMemory` / `WriteProcessMemory` / `VirtualQueryEx`）。
- `_scan_feat.py 22220` 命中 `patNormal` 一处：`0x265CF8A8` = `8B 4D E0 85 C9 74 6C C7 45 8C 87 01 00 00`，与我们的 `85 C9 74 ?? C7 45 ?? 87 01 00 00` 是同一条指令。
- `_watch_addr.py 22220 0x265CF8A8`（150 ms 轮询）实测：`74 6C` → `90 90`（开）→ `74 6C`（关）循环，**开约 150 ms、关约 850 ms、周期约 1000 ms**，与它的配置 `秒杀间隔=1000` + `游戏_单次秒杀持续时间=120` 对应。

**改动**（`轨道执行器.cpp`，只动 `KillService` / `KillRuntime`，其余不动）：

- `KillRuntime` 加 `DWORD patchOnTick;`（本次补丁打上的时刻）。
- 新增 `int killHoldMs = 120;`（单次秒杀持续时间，和桌面版同名字段）。
- `LoadKillSwitches` 支持 `单次秒杀持续时间=`，`SaveParameter` 同步写出。
- **顺手修掉一个隐藏 bug**：`LoadKillSwitches` / `LoadParameter` 里读 `普通任务秒杀=` 用的是 `atoi(line + 13)`，而本文件是 UTF-8、这个键占 **19** 字节，13 落在汉字中间 → `atoi` 恒 0，会把 `enableKill` 读成 `false`。三处偏移全改成 `strlen("...")`。此前没暴露是因为 `执行器参数.txt` 里根本没有这三个键。
- 新增 `KillRestoreHold()`：把 `rt.original` 写回 `rt.addr`，**但保留地址**，下个周期直接复用，避免每秒重扫 92 MB 可执行内存。
- `KillService` 主循环：`bool pulseMode = wantedPulse[slot] && interval > 0;`
  - 脉冲且补丁在、`now - patchOnTick >= killHoldMs` → `KillRestoreHold()`，`patchOnTick = 0`；
  - `needLocate` 判定从「补丁是否在」改成「地址是否已知」（`rt.addr == 0 || 超过 15 秒`），脉冲「关」阶段不再重扫；
  - 打上成功且脉冲时 `rt.patchOnTick = nowTick`；失败时 `rt.addr = 0` 让下轮重定位。
- 脉冲每次打上都会打日志，加了 `killPulseQuiet` 抑制「立即秒杀(常驻)已打上」刷屏，改为每 10 秒一条 `站点=%s 脉冲秒杀 间隔=%dms 单次持续=%dms 地址=0x%X`。
- `interval == 0`（「立即」）**完全不进这个分支**，保持原来的常驻行为。

**验证**：编译 exit 0（P50 `1 functions were new` = `KillRestoreHold`；P50b `0 functions were new`），仅既有警告。真机节奏验证需要游戏客户端在跑（测的时候本机 360Game / cefview / 游戏窗口 均为 0 个进程），跑一局后看 `秒杀日志.txt` 里的 `脉冲秒杀 间隔=…ms 单次持续=…ms` 与 `已恢复原字节` 交替出现即可。

**注意**

- 脉冲窗口 120 ms 是照桌面版抄的，太小可能「怪还没生成完窗口就关了」，太大就退化成常驻；要改就改 `单次秒杀持续时间=`。
- 脉冲模式每秒至少一次 `WriteProcessMemory`，`KillRestoreHold` 失败会打 `脉冲还原失败`——一般是目标页被改成只读，重开一局即可。
- 特殊 BOSS 两个站点用 `jmp`（`E9`）补丁，脉冲闭合时写回 6 字节原字节，和普通站点同一条路径。

## 5.53 P51 事件 / 强化 / 控制类任务不再参与秒杀

**现象**：总控台第 3 页里「事件」行（施氪 / 清包 / 日氪 / 签到 …）的秒杀列显示 `3000` / `6000`，用户要求这些行留空。

**根因**：原版合并 `.kill` 时有两条强制规则（`00467A89–00467ACB`）：

- `type == 5`（识别任务本体）→ `killInterval = -1`
- `type >= 18`（事件 18 / 强化 19 / 控制 20）→ `killInterval = -1`（`00467AB8: cmp edx,12h; jl 00467AC3`）

P49 抄 `MergeKillFile` 时只写了第一条，把第二条当成「语义不明」略过了。于是 `.kill` 里历史残留的 3000/6000（行号错位留下的脏值）被合并进事件行，界面按 `advance[order].killInterval` 原样显示。

**实测对齐**（`1\用户参数\自制列表\高级任务0.txt` 共 28 行任务，`.kill` 44 行）：

```
18 遗迹 txt=6000 .kill=6000
19 事件 txt=-1   .kill=3000   ← .txt 本来就是 -1，是 .kill 脏了
20 事件 txt=-1   .kill=6000
21 事件 txt=-1   .kill=3000
23 控制 txt=-1   .kill=3000
28 控制 txt=-1   .kill=6000
```

即 `.txt` 里这些行一直是 `-1`，脏值只在 `.kill`。

**改动**（5 处）：

- `MergeKillFile`：`type == 5 || type >= 18` → `killInterval = -1`。
- 界面 `KILL_COLUMN` 绘制：`type == 5 || type >= 18` → 显示 `-`。
- `EditKillInterval`：点这些行的秒杀列时弹 `[%s] 是 %s 任务，不参与秒杀（秒杀列固定为空）` 并返回。
- `ApplyKillToSelected`：批量同步时跳过 `type >= 18` 的行。
- `WriteKillRow`：**兜底**——这些行写回时强制 `-1`，防止脏值再回流到 `.kill`。

**数据清理**：另跑了一次性脚本把现有 `.kill` 里 `type == 5 || type >= 18` 的行改成 `-1`（`1\` 修正 8 行、公共修正 4 行），之后界面与文件就一致了。

**验证**：编译 exit 0；启动后第 1 页「控制 定时 / 控制 刷新 / 事件 发任务 / 事件 双倍卡 / 事件 买魔塔」秒杀列全部为 `-`，战斗行（龙渊 2000、勇士「立即」…）不受影响。

**注意**

- `type >= 18` 正好覆盖 typeName 的后三项：`事件`(18) / `强化`(19) / `控制`(20)，`maxTypeNum` 是 21，不会越界。
- 若以后新增类型，只要排在 18 之后就会被视作「不参与秒杀」，需要同步调整这条判断。
- `.kill` 行号错位（`ShiftKillRowsForInsert` 的历史遗留）本身没有修，脏值由 P51 的兜底挡住；真要根治得让插入时同步重排 `.kill` 与 `advance` 的对应关系。

### 5.54 P52 区分「-1 不秒杀」与「事件类不适用」，并修掉改秒杀不刷新

**起因**：用户报「选择跨服14 改秒杀间隔没有反应」，随后又要求「-1 是不秒杀，而指定的那些功能是不应该有秒杀，应该区分开来」。核实后确认这是两个独立问题，前者是 P49 引入的回归。

**问题一：改了不刷新（回归）**

P49 把 `KillRowValue()` 从「读 `.kill` 文件」改成「读内存 `plot[list].advance[order].killInterval`」（加载时由 `MergeKillFile` 合并一次），但 `WriteKillRow()` 从头到尾只 `fopen("w")` 重写 `.kill`，**一句都没更新内存**。界面每帧按内存绘制，所以：

- 点秒杀列 → 弹窗 → 确定 → 文件确实变了；
- 界面下一帧仍是旧值 → 表现为「没反应」；
- 必须重开列表（重新 `LoadListFrom` → `MergeKillFile`）才看得到新值。

现场数据佐证（`1\用户参数\自制列表\高级任务0.txt` 与同名 `.kill` 已分叉）：

```
行  类型     txt 字段      .kill
 5  龙渊     2000          0
18  遗迹     6000          0
25  跨服     3000          0
27  跨服     3000          0
```

`.txt` 第 17 字段（由内存写出）是对的，`.kill` 是错的 —— 说明 `WriteKillRow` 读原文件那步 `fopen_s(..., "r")` 失败时 `values` 全 0，然后原样写回，把好值冲成了 0。重开列表后 `0` 就是「立即秒杀」，比原来更激进。

**问题二：`-1` 语义被污染**

P51 用 `type == 5 || type >= 18` 统一强制成 `-1`，导致两种完全不同的状态在界面上都显示成 `-`：

- **战斗任务**把秒杀设成 `-1` = 有效配置，表示「这一行能秒，但我不让它秒」，可以再改回来；
- **事件 / 强化 / 控制** = 根本没有秒杀这个概念，不该出现任何值。

**改动**（5 处，`_patch_p52.py`）：

- 界面 `KILL_COLUMN` 绘制：`type >= 18` → 整格留空（`content[KILL_COLUMN][0] = '\0'`）；`type == 5` 仍显示 `-`；其余按 `-1 / 立即 / 数字` 显示。这样 **`-` 一定是「用户主动关掉」，空白一定是「这类任务没有这功能」**。
- `EditKillInterval`：`type >= 18` 时**直接 return**（用户选了「完全无反应」），不再弹提示；`type == 5` 保留原提示。
- `WriteKillRow`：
  1. `type >= 18` 直接 return —— **不写文件、不动内存**（用户选了「完全不写该行」）；
  2. `type == 5` 强制 `value = -1`；
  3. 读不到 `.kill` 时**以内存 `advance[i].killInterval` 为准**重写，不再一律当 0；
  4. 写完文件后 `plot[list].advance[order].killInterval = value;` **同步内存**，界面下一帧即可见；
  5. 写文件时跳过 `type >= 18` 的行，`.kill` 里不再出现事件类的行号。
- `ShiftKillRowsForInsert`：写回时同样跳过 `type >= 18` 的行。
- `ApplyKillToSelected`：P51 已跳过不适用行，未再改。

**数据清理**（`_fix_kill_p52.py`，一次性）：按 `.txt` 的 type 重写 `.kill`，`type >= 18` 的行整行不写，`type == 5` 写 `-1`，其余保留原值。结果：

```
1\...\高级任务0.txt.kill  任务 28 行 -> 写 15 行
  5=2000 6=0 7=0 8=0 9=0 10=0 11=0 12=0 14=0 15=0 16=0 17=-1 18=6000 25=3000 27=3000
公共 ...\高级任务0.txt.kill  任务 31 行 -> 写 17 行
  5=0 … 17=-1 … 29=-1 …
```

**踩坑**：`.txt` 里每个任务占 3 行（任务行 17 字段 / 预制轨道路径 / 空行），清理脚本第一版拿**物理行号**当 `.kill` 行号，写出来变成 `29=0 32=0 35=0 …`；改用「第几个任务」计数后才对齐。`.kill` 的行号 = `advance` 索引 + 1 = 任务序号，与物理行号无关。

**验证**：编译 exit 0（`0 functions were new`，改动都在已有函数内）。启动后第 1 页：控制（定时/刷新）、事件（发任务/双倍卡/买魔塔）的秒杀列**空白**，龙渊 `2000`、勇士 `立即` 不受影响 —— 与 `.kill` 里只有 15 行战斗记录一致。

**注意**

- 界面上「空白」与「`-`」现在是两种含义，不要再合并。
- `.kill` 里出现 `-1` 一定是用户主动关掉的战斗任务行；事件类根本不会出现在文件里。
- 若以后新增类型，排在 18 之后的仍然视作「不参与秒杀」，需要同步调整 `type >= 18` 这条判断。
- `WriteKillRow` 每次仍是整文件重写，`ApplyKillToSelected` 勾选 N 行就是 N 次重写，行数多了会慢；暂未优化。

### 5.55 P53 秒杀列的 0 直接显示 0，不再显示「立即」

**起因**：用户要求「把文本「立即」改回0吧」。`0` 本来就是 `-1=不秒杀 / 0=立即秒杀 / >0=间隔毫秒` 这个约定里的「立即」，界面却把它翻译成了中文字样，反而和 `.kill` 里的数字对不上。

**改动**（1 处）：`DrawDashboard` 的 `KILL_COLUMN` 绘制分支，`killValue == 0` 从 `sprintf_s(content[KILL_COLUMN], "立即")` 改成 `sprintf_s(content[KILL_COLUMN], "0")`。

现在秒杀列只有三种显示：

| 显示 | 含义 |
|---|---|
| 空白 | 事件 / 强化 / 控制，没有秒杀这个概念（P52） |
| `-` | 战斗任务被主动关掉秒杀（`killInterval = -1`） |
| `0` / 数字 | `0` = 立即秒杀（常驻，最多每秒补一次）；`>0` = 该毫秒间隔（P50 起为脉冲） |

**文档**：`package.py` 内嵌 README 两处 `0 / 显示「立即」` 改为 `0 / 显示 0`。

**踩坑**：用 `edit` 工具改这一行时，**`edit` 把文件开头的 UTF-8 BOM 吃掉了**，紧接着编译报 `轨道执行器.cpp(266,20): error C2131: 表达式的计算结果不是常数` 并连带 `C1003 错误计数超过 100`。补回 `\xef\xbb\xbf` 后一次编译通过。教训：本项目执行器源码必须带 BOM，用 `edit` 改完要 `head -c 3 | xxd` 核对，必要时用 Python 补 BOM。

**验证**：编译 exit 0（`0 functions were new`）；启动后第 1 页勇士 / 跨服 / 悬浮 / 魔塔等行秒杀列显示 `0`，龙渊仍为 `2000`，控制与事件行仍空白。

### 5.56 P54 列表路径显示带标签目录

**起因**：用户看到左上角写「列表路径：用户参数\自制列表\高级任务0.txt」，问是不是错了 —— 看着像公共目录的路径，而标题栏写的是「所属文件夹：FvmTrack-v6.7.2-x64」。

**查证**：读的其实是对的。`ResolveAdvancePath()`（轨道执行器.cpp:39503）扫的正是 `<配置根><标签目录>\用户参数\自制列表\高级任务*.txt`，只是找到后 **`sprintf_s(plot[list].advancePath, "用户参数\\自制列表\\%s", best)` 只存了相对路径**，标签目录前缀在显示时丢失，真正读写时由 `ConfigReadPath` / `ConfigWritePath` 补回去。用任务数验证：公共那份 31 个任务，`1\` 那份 28 个，界面显示 28 个 → 读的是 `1\`。

**改动（1 处，轨道执行器.cpp:35250–35262）**：显示前临时拼上标签目录，`advancePath` 本身不动：

```cpp
char displayPath[maxPath] = {};
sprintf_s(displayPath, "%s\\%s", GetConfigFolderName(list + 1), plot[list].advancePath);
TruncateWithEllipsis(truncatedPath, displayPath, 480);
```

**为什么不能改 `advancePath` 本身**：它是逻辑路径，`ConfigReadPath` / `ConfigWritePath` 会再叠加一次标签目录，改成带前缀会变成 `1\1\用户参数\...`。所以只改显示。

**验证**：编译 exit 0（`0 functions were new`）；启动后左上角显示 `列表路径：1\用户参数\自制列表\高级任务0.txt`，与任务列表内容一致。

### 5.57 P56 右键标签关闭；P55 撤销（原版 Ctrl+点编号本来就是复制任务行）

**P55 已撤销**。原因：用户原话「任务页的 ctrl 复制是复制那行，这是原版的轨道编辑器内容，
你误操作了，现在改回去」（m02527）。查证后发现，轨道执行器**本来就有**按住 Ctrl 点
「编号」列 = 复制任务行的功能：

- `轨道执行器.cpp:42045` `case ID:` 分支：
  ```cpp
  GetAsyncKeyState(VK_CONTROL);
  if (GetAsyncKeyState(VK_CONTROL)) // 按住Ctrl点击编号：复制
  {
    if (plot[curList].advanceSelected == 0) // 无选中轨道：复制本轨道到后面
    {
      CopyAdvance(curList, order);
      InsertAdvance(curList, plot[curList].advanceNum - 1, order + 1);
    }
    else // 已选中轨道：将选中轨道复制到所点轨道之前
    {
      CopyAdvance(curList, plot[curList].advanceSelected - 100);
      InsertAdvance(curList, plot[curList].advanceNum - 1, order);
    }
  }
  ```
- 不按 Ctrl 点编号 = 选中 / 交换；同一编号 300ms 内再点 = 双击，从该任务中途启动。

我当初把 Ctrl 状态写进 `lastClickMessage` 高两位（`(wParam & MK_CONTROL ? 300000000 : 100000000)`），
在 `buttons == 3` 时提前 `DuplicateList()` 并 `return`，**直接把这个既有功能吃掉了**
——真实 Ctrl+点击时 `wParam` 会带 `MK_CONTROL`，所以用户按 Ctrl 点编号想复制行，
结果什么也没发生（或复制了整个列表）。**现已全部回退**：`lastClickMessage` 回到
`100000000 + xPos*10000 + yPos`，判断回到 `buttons == 1`，新增分支删除。
`DuplicateList()` 函数保留但**不再被调用**（留作以后做「复制列表」时的现成工具）。

**P56：右键顶部标签 = 关闭该标签**

- `HandleTabBarRightClick(int xPos, int yPos)`（:4921）在 P11 之后是空实现。
  现在遍历 `GetTabNum()` + `GetTabRect()` 找命中的标签，`index != 0`（总控台不可关）
  就 `ListOfTabIndex(index)` → `DisableList(list)`。
- `DisableList`（:39314）是既有函数：最少保留 1 个、运行中禁止、
  `AddDisabledName` + `SaveDashboardLayout()`，状态写进 `总控台.ini` 的 `disabled=`。
- **只隐藏不删数据**：目录和里面的配置原样保留，只是不上标签栏；
  把 `disabled=` 里那一项删掉（或手工改 ini）就能恢复。

**踩坑记录**

1. `edit` 工具会吃掉 UTF-8 BOM，改执行器源码必须用 Python 脚本并写回 `\xef\xbb\xbf`。
2. `.kill` 行号 = `advance` 索引 + 1（任务序号），**不是** `.txt` 的物理行号
   —— `.txt` 里每个任务占 3 行（任务行 17 字段 / 预制轨道路径 / 空行）。
3. `ReloadAllLists()` 在复制场景会让 UI 卡死；`AddList` 用它没问题，
   差别在复制出来的目录结构，未深究，建议复制路径不要用。


### 5.58 P55-2 总控台列表行 Ctrl+点「序号」格 = 复制该行列表

**需求**（m02573）：「在总控台的列表行上，按住 Ctrl 左键点某一行（点「序号」那一格），
就把那一行的列表整套复制一份，新列表取最小空号；不要弹出对话框」。

**实现**（轨道执行器.cpp:39042 `DashboardMouseDown` 的行内分支，插在「勾选列」判断之前）：

```cpp
int rowInstanceId = (rowIndex < g_dashOrderNum) ? g_dashOrder[rowIndex] : rowIndex + 1;
/*【P55-2】Ctrl+左键点「序号」格 = 把这一行的列表整套复制一份，新列表取最小空号。*/
if (GetAsyncKeyState(VK_CONTROL) != 0
  && logicalX >= GetColumnLeft(1) && logicalX < GetColumnRight(1))
{
  DuplicateList(rowInstanceId - 1);
  return true;
}
```

- 列号：`g_colOrder = {0,1,2,3,4,5,6,7}`，逻辑列 **0=勾选、1=序号、2=状态、3=列表、
  4=任务名、5=关卡、6=最近错误、7=操作**。「序号」用 `GetColumnLeft(1)/GetColumnRight(1)`
  取边界，列序/列宽被拖动过也能命中（`GetColumnLeft` 内部按 `g_colOrder` 反查）。
- 复用 P55 写的 `DuplicateList(srcList)`（:39488）：`xcopy /E` 整个配置文件夹、
  清掉复制来的 `.disabled`、最小刷新（**不调 `ReloadAllLists`**，它会卡 UI）。
- **命名规则（P55-3，用户 m02691 纠正）**：新列表名 = **原列表名 + 「副本N」**，
  N 从 1 往上找第一个不存在的（`ConfigExists` 探测 `g_configRoot + 名字`），
  上限 99。例如复制 `1` → `1副本1`，再复制 → `1副本2`；复制 `萨芬` → `萨芬副本1`。
  最初写成了「取最小空数字（4、5、6…）」，用户明确否掉：「命名和逻辑不对，
  应该是复制的为名字+副本1,2 以此类推」。
  `ScanConfigFolders`（:5147）第 2 段本来就会把非纯数字、且 `LooksLikeConfigFolder`
  通过的目录当一整套配置收进来（按名字排序接在数字列表后面），所以「1副本1」
  这种名字能正常出现在标签栏，不需要额外登记。
- **Ctrl 状态用 `GetAsyncKeyState(VK_CONTROL)`**，与任务页「Ctrl+点编号复制任务行」
  （:42045 `case ID:`）的既有写法保持一致。
- **成功不弹对话框**（多出一行就是反馈）；只有失败才 `PopMessage` 说明原因
  （超过 16 个列表 / 有列表在运行 / 找不到配置文件夹 / 没有空号）。
- 需要前置声明 `void DuplicateList(int srcList);`（定义 :39488 在 `DashboardMouseDown` 之后）。

**踩坑（测试方法）**

`SendInput` 注入的 Ctrl **读不到** —— `GetAsyncKeyState` 返回 0，分支永远不触发。
必须用老的 `keybd_event(0x11, 0, 0, 0)` 按下、配合 `PostMessage(WM_LBUTTONDOWN,
MK_LBUTTON|MK_CONTROL, ...)`，松开再 `keybd_event(0x11, 0, 2, 0)`，这样既不抢鼠标
又能让 `GetAsyncKeyState` 读到 Ctrl。实测这条组合能稳定创建新列表。

**验证**：现场 3 个列表（`1`、`萨达`、`萨芬`），真实 Ctrl+点第 1 行序号格 →
标签栏变成 `总控台|1|1副本1|萨达|萨芬`，总控台多出第 2 行「1副本1」，
右上角「运行中 0 / 共 4 个列表」，全程无弹框；再点一次 → 多出 `1副本2`。


### 5.59 P55-4 列表列与状态列互换；双击改名修正

**需求**（m02748）：「双击列表名可以改名，但是现在逻辑错误，双击状态才能改名，
应该把列表和状态调换位置」。

**根因**：`DashboardMouseDown`（轨道执行器.cpp:39104）判双击用
`GetColumnLeft(2)`，注释写着「列表列是逻辑列 2」—— 这是 **P36 时代的映射**
（那时 0=序号、1=状态、2=列表）。P41 在最前面插了「勾选」列，所有逻辑列号 +1，
现在的映射是 **0=勾选、1=序号、2=状态、3=列表**，所以 `GetColumnLeft(2)` 指向的是
**状态列**，才会「双击状态弹改名」。

**改动（`_patch_p55_4.py`，3 处）**

1. 默认列顺序 `g_colOrder` 从 `{0,1,2,3,4,5,6,7}` 改成 `{0,1,3,2,4,5,6,7}`
   —— 界面上变成 **序号 | 列表 | 状态 | 任务名 | 关卡 | 最近错误 | 操作**，
   与用户的直觉一致（列表在前、状态在后）。
2. `LoadDashboardLayout` 里两处：
   - 坏数据兜底也从 `g_colOrder[slot] = slot` 改成新默认；
   - 增加**旧默认迁移**：解析出的顺序若**正好等于** `{0,1,2,3,4,5,6,7}`，
     自动换成新默认；用户自己拖过列（顺序不等于旧默认）则完全不动。
3. 双击判断从 `GetColumnLeft(2)` 改成 `GetColumnLeft(3)`（列表），
   注释改成说明 P41 插列导致编号 +1 的历史包袱。
   `GetColumnLeft/Right` 内部按 `g_colOrder` 反查逻辑列号，**与显示位置无关**，
   所以即使以后把列表列拖到别处，双击照样命中。

**验证**：总控台现在显示 `序号 | 列表 | 状态 | …`；双击第 2 行「萨达」那格 →
弹出独立窗口「列表改名」（hwnd 2296682，560×201）—— 注意它是 `NewInputBox` 的
模态窗口，`PrintWindow` 抓主窗口看不到，必须枚举进程窗口才确认得到。

## 5.60 P62：启动时按标签名软校验大厅窗口

**现象**：切到某个列表后，左下 `1P大厅` / `2P大厅` 显示 `-`；一按「启动」就弹「未找到游戏大厅」并卡住。

**根因（对照原始源码确认）**：

1. 原始版（`FvmTrack-main.zip`，`轨道执行器.cpp` 36814 行）里**没有「按标签名查找进程」**——全文搜 `进程`/`Process`/`pid` 只有 3 处 `NoImageProcess`（清屏函数），搜 `360Game`/`cefview`/`CreateToolhelp32Snapshot` 全为 0。
2. 原版绑定链是 `BindGameFromHall()`：`Hall(hallName)` 找大厅 → `GetLauncher` 判大厅/微端 → `LeftClick(hWndHall, tag.x, tag.y)` 按**账号标签坐标**切号 → `GetActiveGameWindow(hWndHall)` 取游戏窗口；任一步失败 `ReportError(..., END_TASK)` 弹模态框。
3. P45 把大厅名按标签存了（`<标签>\用户参数\文本\大厅名.txt`），但 `LoadHallNamesForCurrent()` **只读名字、不验证窗口在不在** → 状态栏空着，直到跑任务才在 `BindGameFromHall` 里撞墙。

**改动**：

- 新增全局 `HWND g_hallWnd[maxListNum][2]`、`int g_hallTagNum[maxListNum][2]`、`bool g_hallChecked`（**不动 `Param` 结构**，避免影响数据盘格式）。
- 新增 `void ValidateHallWindows()`：遍历每个标签，`ConfigDirScope scope(list + 1)` 切到该标签目录后 `LoadHallNamesForCurrent()` 读它自己的大厅名，再对 1P/2P 调 `Hall()` + `GetTagNum()`，**只记录、不弹框**。
- `main` 在 `ReloadConfigAssets()` 之后调用一次。
- 左下参数面板的大厅格改成「名字 + 状态」：`(N号)` / `(未找到)` / `(未设置)` / `(无标签)`。

**验证**：启动后显示 `1P大厅 t10 (1号)`、`2P大厅 stk小号 (1号)`，与配置和实际窗口一致。

**注意**：这只是**软校验**，不改变 `BindGameFromHall` 的绑定行为；它只把「找不到」提前暴露到界面上，避免跑到一半弹框卡死。


## 5.61 P63 / P69 / P70：大厅自动绑定、标签目录改「差异层」、主列表改名

**现象**：
1. 没抓过 1P/2P 标签就按「启动」，弹「请抓取1P和2P标签。」。
2. `1\`、`2\` 各存了一份完整配置副本（与公共大量重复），改一份另一份不跟随；平铺后又出现「轨道在子目录、标签根下找不到」的问题。
3. 主列表文件名固定为 `用户参数\自制列表\高级任务0.txt`，多个标签互相看不出归属。

**根因与改动**：
1. **P63 大厅自动绑定**：`轨道执行器.cpp:34770` 的 `isLabelMissing` 判断要求 `tag[account].x != -1`，而 `tag` 默认 `{-1,-1}`、只能手工抓。改为：对每个 `advanceInvolved[account] && tag[account].x == -1 && hallName[account][0] != 0` 的号，用 `Hall(hallName)` + `GetActiveGameWindow(hHall)` 直接拿到游戏窗口，写 `param[task].hWnd[account]`、`isWindow[account] = true`、`tag[account] = {0,0}`、`plot[list].launcher[account] = GetLauncher(task, hHall)`。
   - **`tag = {0,0}` 是引擎既有的「已绑定、不用再点标签」约定**（`ViewParameter` 里 `tag.x == -1` 表示无标签、`{0,0}` 表示已绑定），它同时让 `BindGameFromHall` 的 `isBindRequired` 变 false。
2. **P69 差异层**：把 `1\`、`2\` 精简为「只放与公共不同的文件」（按忽略行尾/BOM 比较，`1\` 保留 92 个、`2\` 保留 89 个，删除 1411 个；备份在 `_layers_backup\`）。随后按用户要求**平铺到标签根**（除 `用户参数\`、`附加程序\` 两个子目录外不再嵌套）：
   - `ConfigReadPath`（`:882`）在标签目录分支里新增「同名回落」：先 `<标签>\<rel>`，不命中再取 `basename` 查 `<标签>\<basename>`，再回落公共。
   - `ConfigWritePath`（`:929`）新增：父目录存在就按原路径写，否则平铺写到标签根，不再自造 `预制轨道\通用轨道\15雷城\` 这类目录。
3. **P70 主列表改名**：`ResolveAdvancePath`（`:39853`）开头优先找 `<标签名>-主程序.txt`（如 `1-主程序.txt`），命中就用它；否则回退旧的 `用户参数\自制列表\高级任务*.txt` 规则。界面上的「列表路径」也随之显示 `1\1-主程序.txt`。

**行尾差异的教训**：初次按二进制 md5 统计出「`1\` 有 629 个不同」，其中 **577 个只是 CRLF vs LF**（74 行差 74 字节，内容逐行相同）。版本号统计也证实两侧是同一批文件（标签版本低于公共的为 0 个）。**做配置比对必须先归一化行尾与 BOM，否则会得出完全错误的结论。**

**验证**：启动后 `1P大厅 t10 (1号)`、`2P大厅 stk小号 (1号)`；`1\` 根下 39 个文件 + 两个子目录；界面显示 `列表路径：1\1-主程序.txt`。

---

## 5.62 P71–P74：变阵备份把「公共轨道」塞回卡槽（辣椒粉问题的真正根因）

**现象**：公会任务 G1「雷城(音乐夜)」每次开局都报 `[1P]未找到绑定[辣椒粉]或占位卡` 并中断。而 `1\预制轨道\通用轨道\15雷城\5音乐夜.txt`（12 槽）里**根本没有辣椒粉**，只有公共那份（13 槽）才有。

**排查过程中被排除的方向**（都验证过、都不是原因）：
- `ConfigReadPath` / `g_configDir` 解析错：`track_debug.log` 显示 `used=[...\1\5音乐夜.txt]`，读的就是标签版。
- `FileExist` 用相对路径误判：P64 已修，无效。
- `g_configDir` 线程竞争：P66 改成 `__declspec(thread)`，无效。
- 两份轨道文件都改名：仍报辣椒粉 → 证明辣椒粉来自**内存里的旧备份**，与这两个文件无关。

**真正的根因（三条叠加）**：

1. **`LoadTrackFrom` 内部的 `ConfigDirScope` 在函数返回时析构**，`g_configDir` 被还原成 `""`。
2. P72b 把「变阵备份」写在了 `LoadTrack` 里 `LoadTrackFrom` **之后**：
   ```cpp
   ConfigReadPath(GetPureTrack(track), backupSource);   // 此刻 g_configDir 已是空
   Copy(backupSource, work[task].backupTrack[account]);
   ```
   `ConfigReadPath` 见 `g_configDir` 为空 → 直接落到**公共目录** → `自动备份\Actuator50.txt` 里装的其实是**公共版 13 槽**。
3. `EnterLevel` 进关卡前会 `ReloadWave(task, account, 0)`（`:32612`），它读 `work[task].backupTrack[account]`，`LoadCurrentWave` 把公共版卡槽写回 `work[task].originalSlot`；因 `ReloadWave` 不改 `originalSlotNum`，结果是「**槽数 12（标签版）+ 卡名来自公共版前 12 位**」。

`TakeCustomGroup` 因此看到第 11 槽「辣椒粉」，在自定卡槽里找不到可绑定卡 → 报错。

**决定性证据（`tcg.log` 现场快照）**：
```
TCG task=5 acct=0 slotNum=12 backup=[自动备份\Actuator50.txt] pure=[预制轨道\通用轨道\15雷城\5音乐夜.txt] dir=[]
  [1]冰桶 … [10]多拿滋 [11]辣椒粉 [12]面粉袋
```
`dir=[]` 说明那时 `g_configDir` 为空；`[11]辣椒粉 [12]面粉袋` 正是公共版第 11、12 位。

**修复（P74）**：给备份复制自己包一层作用域：
```cpp
{
  ConfigDirScope backupScope(GetList(task) + 1);
  sprintf_s(work[task].backupTrack[account], "自动备份\\Actuator%d%d.txt", task, account);
  char backupSource[maxPath] = {};
  ConfigReadPath(GetPureTrack(track), backupSource);
  Copy(backupSource, work[task].backupTrack[account]);
}
```

配套（P72c）：`LoadTrack` 开头清空 `backupTrack[account]`；`ReloadWave` 见空路径直接 `return -1`，避免读失败时沿用上一次任务的陈旧备份。

**验证**：`自动备份\Actuator50.txt` 重写为 3615 B、0 次辣椒粉；`tcg.log` 显示 `[11]面粉袋 [12]开水壶`；执行记录 `14:12:08 任务开始` → `14:12:15 任务完成`，不再中断。

**教训**：
- **`ConfigDirScope` 的作用域边界必须和「需要按标签解析的代码」严格对齐**，隔着一次函数返回调用 `ConfigReadPath`，等于在公共目录里找文件。
- 同一个「卡名与槽数来源不一致」的现象（12 槽 + 公共版卡名）是定位关键：**槽数来自谁、卡名来自谁，指向两个不同的写入点**。
- 纯静态分析无法区分「读错文件」与「读对后被覆盖」，加一次现场快照（`tcg.log`）比翻十遍调用链有效；但**快照要落在报错前的最后时刻**，落在 `LoadTrackFrom` 里会被后续覆盖掩盖。

## §5.63 P75：平铺脚本误搬「自动备份」里的列表轮转备份

**现象**：用户反馈「1 内有很多 18 19 20」。查 `dist\FvmTrack-v6.7.2-x64\1\`，根目录下有 `1.txt` ~ `57.txt` 共 57 个纯数字 txt，另有 40 多个正常轨道（`18炼狱10.txt`、`5音乐夜.txt` 等）。

**判定依据**：文件首行
- `18.txt` → `列表版本号=v6.7.2`（是**列表**，不是轨道）
- `18炼狱10.txt` → `轨道版本号=v6.7.2`（真轨道）

**来源**：P69 平铺脚本（`_flatten.py`）的遍历规则是「除 `用户参数\`、`附加程序\` 之外的全部文件」，把 `1\自动备份\` 里的列表轮转备份（`SaveList` 每次保存前把旧版另存为 `自动备份\1.txt`、`2.txt`…递增）也当成了待平铺的轨道，搬到了 `1\` 根下。

**危害**：不只是难看。P69 给 `ConfigReadPath` 加了「basename 回落」——`预制轨道\承载轨道\2魔塔\5.txt` 找不到时，会试 `1\5.txt`，**正好命中这个垃圾备份**，于是承载轨道解析失败（列表被当成轨道读）。

**处理**：按「纯数字文件名 + 首行 `列表版本号`」两个条件精准删除，`1\` 删 57 个、`2\` 删 0 个，`1\` 剩 42 个文件、`2\` 剩 37 个。保留所有非纯数字的列表（`1-主程序.txt`、`公会任务.txt`、`情侣任务.txt`、`营地任务.txt`、`自动爬塔.txt`、`营地任务_奇境.txt`、`防御卡背包.txt`、`Track.txt`、`空轨道.txt`）。重启后 `列表路径：1\1-主程序.txt`、16 行任务正常载入。

**教训**：
- **平铺（basename 落盘）必须排除运行期产生的目录**（`自动备份\`、`执行记录\`、`临时\`），否则「备份」会被当成「配置」搬走。
- 加了 basename 回落之后，**同名不同类型文件（列表 vs 轨道）会互相污染**；判断文件类型要看首行的 `列表版本号=` / `轨道版本号=`，不能只看扩展名。
- 差异层目录（`1\`、`2\`）应只有「人能看懂的配置」，出现 `3.txt` 这种无名文件一律视为噪声。

## §5.64 P109~P112：4~5 个列表 / 8~10 个号 下的「大厅名变 īī」与「进关卡半分钟就报游戏窗口已关闭」

**用户反馈（2026-10-28）**：
1. 2 号的 2P 切到别的窗口再切回来，大厅名就变成乱码（截图里显示「π/ī | t10」）。
2. 2 号、3 号同时跑，进关卡后小半分钟就弹「找不到游戏窗口」并中断。

**现场取证**：`dist\FvmTrack-v6.7.2-x64\用户参数\文本\大厅名调试.txt`（754 行）里同一个 `task=7` 的
`[读入]` 交替读到 1 号的「stk 小号」、3 号的「天空」、`A8 A9 A8 A9` 和正确的 `C4 AA C4 AA`；
`2\用户参数\文本\大厅名.txt` 从 `2P=莫莫 | t10` 变成了 `2P=¨©¨© | t10`；
`秒杀日志.txt` 里 17:44:54.967 为新进程打上补丁 `0x37516B94`，17:44:55.567 那个 pid 就从队列消失（Δ0.6 s），
17:45:44 / 17:46:33 两次复现（Δ0.74 s / Δ0.92 s），与任务日志的三次 `[2P]游戏窗口已关闭，无法截图` 逐次对齐。

**根因一（P109，大厅名乱码）**：`track.h:381` 的两参重载
```cpp
template<size_t size> void fgets(FILE *f, char(&s)[size])   // 读一行后
  if (IsUtf8(s)) Utf8ToAnsi(s);                            // 自动判编码并原地转码
```
`IsUtf8` 只做语法判断 + 「转成 ANSI 后没有 `?`」就认定是 UTF-8。GBK 的「莫莫」= `C4 AA C4 AA`，
而 `C4 AA` 恰好是合法 UTF-8（U+012A Ī），Windows CP_ACP 的 best-fit 把 U+012A 映射成 `A8 A9`（ī）而不是 `?`，
于是 `IsUtf8` 返回真、原地转码成 `A8 A9 A8 A9`（前 4 字节被换掉，` | t10` 原样保留）。
`LoadHallNamesForCurrent()` 每次切标签（`SwitchToList`）、每次校验（`ValidateHallWindows`）都会重读一次，
坏值再被 `SaveHallNamesAll()` / `SaveParameter()` 写回磁盘 → 永久损坏。**只有双字节恰好构成合法 UTF-8 的名字会中招**，
所以只有 2P 的「莫莫」坏、1P 的「橘子」没事。

**修复一（P109）**：
- `LoadHallNamesForCurrent()` 改 `fopen(..., "rb")` + **三参** `fgets(s, sizeof(s), f)`（模板只有两个形参，三参调用只会命中 C 运行时的那个，绕开自动转码）；
- 新增 `IsHallNameBytesSane()`：只接受 ASCII + GBK 双字节（首字节 0x81~0xFE、次字节 0x40~0xFE 且非 0x7F），读到非法字节**拒绝覆盖**内存旧值；
- `SaveHallNamesAll()` 保存前再校验一次，并改成「写 `.tmp` → `MoveFileExA` 原子替换」，避免多进程读到半截文件；
- `ValidateHallWindows()` 只在内存里还没有该标签名字时才读文件（原来每次校验读 10 次）。

**根因二（P110，秒杀把游戏进程写崩）**：`KillService()` 里「槽位 = 队列下标」，而队列顺序随列表启停整体平移；
还原分支又只遍历 `for (slot = 0; slot < 2; slot++)`。8~10 个号时必然出现
「A 进程的补丁记在 B 名下 → 既不还原也不重定位」，并且 `rt.pid != pid` 重置时**不清 `rt.original`**，
pid 一被复用就把旧进程的原字节写进新进程。`addrAlive` 那句 `if (rt.active) addrAlive = true;` 更是让「地址上的字节已经变了」永远发现不了；
JIT 搬走代码后脉冲「关」把旧字节写回去 = 往新代码里插非法指令 → 渲染进程静默退出（事件日志里没有 WER 记录，符合）。

**修复二（P110~P112）**：
- `KillRuntime` 增加 `applied[8]/appliedLen`（记下我们写进去的字节）和 `failCount`；
- 新增 `killSlotPid[]` / `killSlotCreate[]` / `killSlotLastSeen[]` + `KillProcessCreateTime(pid)`，
  槽位与 `(pid, 进程创建时间)` 稳定绑定：先清理「不在本轮 wanted / 进程已换」的槽位（还原 + 清 `originalLen/appliedLen`），
  再给本轮 pid 分配固定槽位；槽位满（32）只记日志不淘汰；
- `KillPatch()` 的 NOP 直落必须先确认补丁点是 `0x70~0x7F` 的 Jcc（或已是 `90 90`），否则拒绝；
- `KillRestore()` / `KillRestoreHold()` 写回前先读一次，**字节不等于 `applied` 就只清地址、绝不写回**；
- 15 秒复查不再短路：无论 `active` 与否都读一次比对；
- 失败退避 3s→6s→15s；`wantedNum >= 6` 时全内存扫描按 `(killTurn + slot) % 2` 分两轮；`killCacheAddr[8]` 先试上次命中地址；
- `maxKillPids` 16→32；`lastMissingLog[8][2]` → `[8][maxKillPids]`（原来槽位 ≥2 就越界写）；
- `秒杀日志.txt` 超 8 MB 轮转成 `.1/.2/.3`。

**P109b（同一个根因的第二个入口）**：`LoadParameter()` 读 `用户参数\文本\执行器参数.txt` 时也是用 `fgets(f, s)`
（`轨道执行器.cpp:35887/35946/35951/35963/35972/36023`），那份文件里也存着 `1P大厅=` / `2P大厅=` / 轨道名 / 卡组名。
已全部改成 `fopen_s(..., "rb")` + `fgets(s, (int)sizeof(s), f)`，并给两个大厅键加了 `IsHallNameBytesSane()` 守卫：
历史版本写坏的 `A8 A9` 不会被读进内存（保持「未设置」，用户重抓一次标签即可），也不会再被 `SaveParameter()` 转手写回去。

**数据修复**：用 `执行器参数.txt` 里仍然正确的 `--普通任务8--` 的 `2P大厅=莫莫 | t10` 回填
`--普通任务7--` 的 `2P大厅` 与 `2\用户参数\文本\大厅名.txt` 的 `2P=`，全库复查 `A8 A9` 残留为 0；备份在 `_backup_hallnames\`。

**验证**：`MSBuild Release x64` 通过（仅遗留告警）；待真机压测 4 列表 8 号。
判定标准：`任务日志` 里不再出现 `游戏窗口已关闭` / `未找到游戏大厅`；`大厅名.txt` 十六进制无 `A8 A9`；
`秒杀日志` 每个 pid 的定位地址稳定、无 `补丁已被改写` 刷屏；`秒杀槽位已满` 不出现（8~10 个号远小于 32）。

**教训**：
- **不要在读文本文件的公共路径上做「猜编码」**。GBK 里合法 UTF-8 双字节组合非常多，任何「看起来像 UTF-8 就转」的启发式都会静默改坏数据，而且改完还能再存回磁盘，用户只会看到「莫名其妙变乱码」。
- **多开场景的「身份」必须是稳定的**：pid 会复用、队列顺序会平移，用下标/位置当身份迟早错位；正确做法是绑定 `(pid, 创建时间)`。
- 写别的进程内存属于「无法撤销的操作」，**每一次写之前都要读回来验证**；宁可少还原一次，也不能写错一个字节。
- 现象（游戏窗口已关闭）和原因（我们自己的秒杀补丁）离得很远，是 `秒杀日志` 的时间戳把两边对上的：**时间线对齐比读十遍调用链有效**。

### §5.65 P109c：修回 P109b 引入的「所有参数值带回车」回归

**用户反馈**：「公会任务等也被清空了，原本的索引逻辑你也改了吗」

**先说结论**：索引逻辑一行都没改（`GetList(task)=(task-taskNum)/2`、`GetTask(list)=taskNum+list*2`、`IsDual1P/IsDual2P`、`g_hallWnd[maxListNum][2]`、`列表名称.txt` 的 `序号=名字` 解析全部原样）。真凶是 P109b 里我对 `LoadParameter()` 的读文件方式动了刀。

**根因**：P109b 为了绕开 `track.h:381` 两参 `fgets` 的 `if (IsUtf8(s)) Utf8ToAnsi(s);` 自动转码，把 `fopen_s(&f, path, "r")` 改成了 `"rb"`，并把两参 `fgets(f, s)` 换成 C 运行时的三参 `fgets(s, (int)sizeof(s), f)`。但 `执行器参数.txt` 是 **CRLF**（实测 646 个 `\r\n`）：文本模式 CRLF 会被 CRT 翻成 LF，两参重载再把末尾 `\n` 删掉，所以原来读到的是干净一行；换成 `"rb"` 后 CRT 不再翻译，三参 `fgets` 又把 `\n` 留在串里，于是 `任务标题`、`1P轨道`、`1P大厅`、卡组名 全部拖着 `\r`。

**后果**：这些带回车的名字被拿去拼路径（`1\` + 任务标题 + `.txt`）必然打不开，界面看着就像「列表被清空 / 公会任务没了」；`执行器参数.txt` 里还留下 8 处 `\r\r\n`（`1P二级密码=2003546376\r\r\n` 这类），是那次坏版本启动后又保存过一次的痕迹。列表文件本体没有被清空（`1\公会任务.txt` 7415 B、`预制列表\公会任务.txt` 7412 B 完好）。

**修复**：新增一个只做「二进制读 + 裁掉末尾 CR/LF」的局部函数，放在 `轨道执行器.cpp:4608`：

```cpp
static void ReadConfigLine(FILE *f, char *s, int size)
{
  if (s == nullptr || size <= 0) return;
  s[0] = 0;
  if (fgets(s, size, f) == nullptr) return;
  int n = (int)strlen(s);
  while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
}
```

`LoadParameter()` 里 6 处三参调用全部换成 `ReadConfigLine(f, s, (int)sizeof(s));`；`LoadHallNamesForCurrent()` 的循环也改用它。语义与改动前完全一致：**不做任何编码猜测、只裁行尾**。

**数据修复**：`执行器参数.txt` 的 8 处 `\r\r\n` 已按 `\r\r\n → \r\n` 修回（现为 0 处）（文件 9217 字节、646 个 CRLF、0 个裸 CR；该文件是 GBK 无 BOM，首字节即「列表版本号」的 GBK 编码，不存在 BOM 问题）。

**验证**：编译 exit 0；另写了一个只含这份 `ReadConfigLine` 的独立小程序对真实文件跑：**总行数 638、含回车/换行的行 0**；python 复核 `任务标题=普通任务0..36`、`1P轨道=Track.txt`、`1P大厅=stk | t10` / `橘子 | t10`、`2P大厅=莫莫 | t10` 全部干净。

**教训**：
- **改读行方式之前先确认行尾是 CRLF 还是 LF**；`"r"` → `"rb"` 不是「更安全」，它会改变 `\r` 的可见性。
- 绕开 `track.h` 的 `fgets` 只需要「三参 + 自己裁 CR/LF」，不需要同时改二进制模式。
- 一处 `IsUtf8` 误判能在三个不同场景（大厅名、参数值、列表名）各炸一次，**同一个根因要一次查透所有调用点**。

## §5.66 P113：营地任务改「多配置」（配置1 / 配置2 / …），去掉大厅名后缀

**需求（用户原话要点）**
- 「把营地-任务改为多配置，2P 的位置改为右键弹出窗口可以选择配置1、配置2等，或新建配置、删除配置、复制配置；配置就是全新的营地列表和营地列表所属的轨道，存在 列表/(配置名)/ 下。」
- 「标记是上次对话的『未找到』」→ 大厅名后面的 `(未找到)/(无标签)/(N号)` 直接去掉。
- 「用 预制列表\营地配置\<配置名>\，这个列表和下面所属的轨道存在公共文件夹中，但是用户配置会存一份『勾选的』配置，这样可以定制。」
- 「只显示配置名」；「老的改名为配置1，可删除；可以设置某个配置为默认配置」；「默认配置是设置为默认，但是名字不改，比如说 1 为默认配置，显示为 1（默认）」。

**设计**
- 目录：公共层 `预制列表\营地配置\<配置名>\营地任务.txt`；老文件 `预制列表\营地任务.txt` 直接改名成 `配置1` 下的同名文件（不复制、不留旧文件）。
- 用户层：勾选覆盖 `用户参数\文本\营地配置勾选\<配置名>.txt`（每行 `行号=0/1`），默认标记 `用户参数\文本\营地配置默认.txt`（一行配置名）。
- 有效默认 = 文件里指定的（且目录仍存在）→ 否则按名字排序第一个；`(null)` 行配置 → 有效默认。
- 列表行格式从 17 个整数扩到 18 项（行末加 `campConfig`），老文件读不到第 18 项 → 空 → 跟随默认，行为完全不变；解析前先 `campConfig[0]=0`，避免沿用上一份列表的残留。
- UI：营地行 1P 格固定 `-`（右键 = 打开该行配置的营地列表），2P 格显示配置名（默认配置加「（默认）」）；右键/左键打开 `IDD_CAMPCFG` 模态对话框（新建…/复制…/删除/设为默认/编辑营地列表…/确定/取消），沿用 `DialogBoxParamA` + `CenterDialog` + `DWLP_USER` 的既有范式。

**改动位置（`轨道执行器.cpp`，改后 45995 行）**
- `struct Advance` 末尾加 `char campConfig[32];`（结构体在 cpp 内，不动 `track.h`）。
- 基础函数块（`maxCampConfigNum`、`campConfigDir`、`ListCampConfigs`、`LoadCampDefaultConfig`、`SaveCampDefaultConfig`、`GetCampDefaultConfig`、`ResolveCampConfig`、`FormatCampConfigLabel`、`CampSelectionPath`、`ApplyCampSelectionOverride`、`SaveCampSelectionOverride`、`EnsureCampLoaded`）放在 `LoadListFrom` 之前。
- `LoadListFrom` / `SaveListTo`：营地配置路径强制走 `g_configRoot`（公共层），并在读写后套/写勾选覆盖。
- `InsertCampMission`：按锚点行的 `campConfig` 解析 + `EnsureCampLoaded` 再插入；开场校验按「本列表用到的配置去重」逐个 `LoadListFrom + CheckListAndReport`。
- `OpenPresetList(list, kind, campCfg = nullptr)`：kind=3 时路径拼成 `预制列表\营地配置\<名>\营地任务.txt`；`OpenCampPreset(list, order)` 负责取该行的配置。
- `EditCampConfig` + `CampCfgProc` + 新建/复制/删除/设为默认/填列表等辅助；删除是整目录移到 `g_configRoot_backup_campconfigs\<时间戳>\<名字>`，删默认时把默认落到剩下的第一个并写回。
- 大厅名显示：删掉 `hallState/hallShown`，`content[1+account]` 直接放名字；`g_hallWnd/g_hallTagNum/ValidateHallWindows` 全部保留（刷新/重绑仍要用）。
- 资源：`resource.h`（GBK）新增 `IDD_CAMPCFG=127`、控件 id `4719~4724`；`轨道执行器.rc`（UTF-16LE）新增对话框模板。

**验证**
- 编译 exit 0（四个 exe）。
- `--camptest`：`configs=1 default=[] resolvedEmpty=[配置1]`、`label=[配置1（默认）]`、`campLoad=1 campNum=33`、18 项存读 `cfgBefore=[配置1] cfgAfter=[配置1]`、`insert=1` 行数按配置内容增长；另建 `配置2`（只留 5 行、故意没写轨道行）复核「按行切配置」——`cfgBefore/cfgAfter=[配置2]` 且只插入 2 行，说明用的确实是配置2 而非默认。
- `--campdltest`：`dialogRet=1 num=1 chosen=[配置1]`，并用 PrintWindow/前台抓图确认窗口布局正常（列表显示 `配置1（默认）`、7 个按钮齐全）。
- 老数据兼容：`1\1-主程序.txt` 第 26 行（任务/营地）照常载入，1P/2P 大厅名不再带后缀。

**教训**
- `轨道执行器.cpp` 是 CRLF，补丁脚本必须用 `encoding='utf-8-sig'` + 默认换行读写，否则断言全挂；`resource.h` 是 GBK、`.rc` 是 UTF-16LE，三种编码各有各的写法。
- `PopMessage` 只有 `int task` 版本，对话框里要自己写一个 `CampCfgWarn(HWND, const char*)`。
- 加默认参数（`const char *campCfg = nullptr`）能一次兼容既有的 `OpenPresetList(curList, 1)` 调用点，不必改老代码。
- 验证 UI 别靠「屏幕截图 = 窗口样子」：这台机器上游戏窗口会压在上面，必须 `SetForegroundWindow` 后再抓，或用 PrintWindow。

## §5.67 P113b：营地配置补「重命名…」

- 需求：营地配置窗口要能重命名（用户 2026-10-29 追加）。
- 位置：`轨道执行器.cpp` 新增 `CampCfgReplaceInListFile()`（按字节替换列表第 18 项）、`CampCfgSyncAfterRename()`（同步各标签自制列表、`营地配置勾选` 文件、默认标记、载入缓存）、`RenameCampCfg()`（校验 → `MoveFileExA` 改目录 → 同步引用 → 提示同步条数）；`CampCfgProc` 里加 `idCampCfgRename` 分支。
- 资源：`resource.h` 加 `idCampCfgRename 4725`；`轨道执行器.rc` 的 `IDD_CAMPCFG` 按钮重排成 6 个动作按钮 + 确定/取消（`新建 7 / 复制 25 / 重命名 43 / 删除 61 / 设为默认 79 / 编辑 97 / 确定 115 / 取消 133`）。
- 自测：新增隐藏开关 `--camprename`，实测 `moved=1 refs=1 itemAfter=[配置T2] okFlag=1`（目录改名成功、列表第 18 项被同步、清理干净）。
- 注意：替换只认「第 18 个制表符分隔字段正好等于旧名」的行，纯字节比较，不做任何编码转换；文件按 `rb` 读、`wb` 写，CRLF 原样保留。

## §5.68 P113c：营地配置自带轨道，列表里只写文件名

- 需求（用户 2026-10-29）：「该列表只能引用自己文件夹下的轨道，而且不用填路径只用填名字」；「配置1 也改」。
- 规则：营地配置列表里的 `1P轨道` / `2P轨道` 两个字段**只存文件名**（`1.txt`、`1+.txt`），固定解析到该配置自己的目录 `预制列表\营地配置\<配置名>\`。
- 实现：新增 `ExpandCampTrackName()`（读列表时把裸文件名展开成完整相对路径，带目录的老写法原样保留）与 `StripCampTrackName()`（写列表时还原成裸文件名）；`LoadListFrom` 读完两行轨道后展开，`SaveListTo` 写盘前还原，内存里始终是完整相对路径，**执行/编辑器/`.kill` 等下游代码一行没改**。
- 新建配置：`NewCampCfg()` 不再复制当前配置，改为「建目录 + 一行示例 + 两个空轨道」。示例行 = 勾选、关卡按 `typeName[]` 里「营地」反查类型（实测 12）取 `level=0`（戚风日）、局数 1、房主 1P、1P 轨道 `1.txt`、2P 轨道 `1+.txt`；轨道文件由 `CampWriteEmptyTrack()` 写空轨道（`卡槽数=0` + 宝石/铲子，人物位置 25/65 与营地真实轨道一致）。输入框默认名用 `GetFirstFreeCampCfgName()` 取第一个未占用的（配置2、配置3…）。
- 显示：营地配置列表里的轨道格只显示文件名。
- 数据迁移：`_migrate_camp_tracks.py` 把 `配置1` 与 `10月奇境` 引用的 `营地\*.txt` 复制进各自目录（每配置 56 个轨道文件）并把行内改成裸文件名；`营地\` 下原文件不动，备份在 `_backup_campconfigs\p113c\`。
- 自测（`--camptest` 第 6 步）：`newcfg wroteList=1 t1=1 t2=1 loadRet=1 rows=1`、`newcfg row type=12 level=0 levelName=[戚风日] track=[预制列表\营地配置\自测配置\1.txt] stripped=[1.txt]`。
- 教训：`type` 是 `普通关卡.txt` 里 `##` 段的序号 + 6，**不是注释里写的固定值**；反查 `typeName[]` 才稳（营地实测 12，老数据里的 15 是雷城）。

## §5.69 P113d：修「删除营地配置报目录被占用」，并统一营地行的轨道格显示

- 用户反馈：「没有打开却报占用」。
- 根因：`DeleteCampCfg()` 的备份目录是**两级**（`_backup_campconfigs\<时间戳>`），而 `CreateDirectoryA` 只能建最后一级；父目录不存在时创建失败（返回值当时没检查），随后 `MoveFileExA(src, dst, 0)` 因目标父目录不存在而失败，报错文案却写成了「目录被占用？」，把排查带偏。
- 修复：改用工程里已有的 `EnsureDirForFile(dst)` 逐级建目录；移动失败时弹窗给出 `错误码 %lu` + 源路径 + 目标路径；同一秒内目标重名自动加 `_2`、`_3`。
- 验证（端到端）：建临时配置 `自测删除` → 打开「营地配置」→ 选中 → 删除 → 确认，结果落在 `_backup_campconfigs61029-191937\自测删除\营地任务.txt`，源目录消失，无「占用」提示。
- 顺带修显示：主列表里的营地行（type=5/level=4）以前走「有轨道参数」分支，1P 格露出老数据的 `营地.txt`；现在营地行在轨道格渲染里**优先判定**，1P 格显示 `-`、2P 格只显示该行生效的配置名（默认配置带 `（默认）`）。
- 教训：`MoveFileExA` 不会自动建父目录；`CreateDirectoryA` 只建一级；报错文案要带上 `GetLastError()`，否则「被占用」这种伪因会误导排查。

## §5.70 P113e：配置改名要把所有位置的列表引用都改掉、营地行写坏配置要显示「（不存在）」

现象（用户）：列表 `2-主程序.txt` 第 26 行（营地行）的 2P 轨道格显示「（无配置）」，而「营地配置」窗口里有 `10月奇境（默认）`、`配置1`。

根因：这一行第 18 项存的是 `配置2` —— 用户新建配置时默认名就是「配置2」，随后把它重命名成「10月奇境」；
`CampCfgSyncAfterRename()` 当时只扫 `<程序目录>用户参数\自制列表\*.txt` 和 `<程序目录><标签>\用户参数\自制列表\*.txt`，
**没扫 `<程序目录><标签>\<列表>.txt`**，而主列表就在 `2\2-主程序.txt`，于是引用没被同步，解析失败显示成「（无配置）」。

改动（`轨道执行器.cpp`）：
1. 新增 `int CampCfgSyncOneDir(const char *dir, const char *oldName, const char *newName)`：扫一个目录下所有 `*.txt` 调 `CampCfgReplaceInListFile`。
2. `CampCfgSyncAfterRename()` 改为扫四处：程序目录根、各标签目录根、`用户参数\自制列表`（公共 + 各标签）。
3. 新增 `void CampConfigCellText(const char *rowConfig, char *out, int size)`：解析成功用配置名（默认带「（默认）」后缀）；
   写了但配置不存在时显示「配置2（不存在）」；两者都不是才写「(无配置)」。两处渲染都改用它。
4. 数据修复：`dist\FvmTrack-v6.7.2-x64\2\2-主程序.txt` 第 26 行第 18 项 `配置2` → `10月奇境`（原文件备份在 `_backup_hallnames\p113e_backup\`）。

验证（复制一份 dist 到临时目录跑，避免和正在运行的程序抢文件）：
`--camprename` 输出 `moved=1 refs=2 itemAfter=[配置T2] okFlag=1` —— `refs` 从 1 变成 2，
且临时放进去的 `2\_p113e_ref.txt` 里第 18 项确实由 `配置T1` 改成了 `配置T2`，说明标签目录根下的列表已被覆盖。

教训：
- 「重命名/删除」这类会牵连引用关系的操作，列表文件的**搜索路径必须一次列全**；这个工程里列表至少能放在四个位置
  （程序目录根、标签目录根、公共 `用户参数\自制列表`、标签 `用户参数\自制列表`），漏一处就会留下「配置不存在」的脏引用。
- 解析失败时不要只显示笼统的「（无配置）」，要显示「值（不存在）」，否则用户和开发者都不知道到底是没选还是写坏了。
- 按行号做行区间替换极易错位（本轮又踩了一次），一律改为**锚点字符串定位 + 断言 count 唯一**。
- 程序正在运行时 `dist` 里的 exe 会被占用（`Device or resource busy`），打包/替换前先确认进程没在跑。

## §5.71 P113f：营地配置的轨道被建到了 `<标签>\` 下（应为公共目录）

现象（用户）：在营地列表里点轨道格打开「轨道编辑器」，标题显示 `[1P] 1\2.txt`，
文件被建在 `<程序目录>1\2.txt`（标签目录），而不是 `预制列表\营地配置\<配置名>\` 这样的公共目录。

根因：营地配置列表里轨道字段存的是纯文件名（P113c 设计），展开成
「预制列表\营地配置\<配置名>\<文件名>」的动作写在 `LoadListFrom()` 里，判断条件是 `itemInfo == CAMP_MISSION`；
但从「编辑营地列表」进子列表走的是 `LoadList()`，它固定传 `itemInfo = ADVANCE`（`LoadList` 只有一行：
`return LoadListFrom(list, plot[list].advancePath, ADVANCE, 0);`），展开被跳过，轨道仍是 `2.txt`；
接着 `OpenTrack()` 见相对路径不存在，按 P42b 的规矩「不存在就用 `空轨道.txt` 在当前标签目录新建」，
于是产生了 `<标签>\2.txt`（254 字节，和 `<标签>\空轨道.txt` 逐字节相同，说明是刚复制的空模板，没丢编辑内容）。

改动（`轨道执行器.cpp`，4 处）：
1. `LoadListFrom()` 里展开轨道的条件改为 `itemInfo == CAMP_MISSION || IsCampConfigListPath(path)`；
2. 套用用户「勾选」覆盖的判断同样按路径；
3. `SaveListTo()` 里把轨道收回纯文件名的判断同样按路径（否则 `LoadList()` 存盘时会把整条前缀写进文件）；
4. `OpenTrack()` 的「不存在就新建」分支：路径属于 `预制列表\营地配置\…` 时 `destDir` 强制用 `g_configRoot`，
   永远建在公共目录，不会再落到标签目录。

验证：`MSBuild 轨道编辑器.sln -p:Configuration=Release -p:Platform=x64` exit 0；
`dist` 里替换后的 `轨道执行器.exe` 1696256 字节（md5 2e2afee555 开头）；
重新打包后 `FvmTrack-v6.7.2-x64.zip` 3154 条目，`营地配置` 相关 68 条，`<标签>\2.txt` 残留 0，
`k1p.txt`/`k2p.txt` 各 2 份，无 `执行记录`/`秒杀日志`。原代码备份在 `_backup_hallnames\scripts\before_p113f.cpp`。

教训：
- 「按 itemInfo 判断」和「按路径判断」不能混用同一件事：同一个列表文件可能从多个入口打开
  （`OpenPresetList` → `LoadList` 传 ADVANCE，`EnsureCampLoaded` → `LoadListFrom` 传 CAMP_MISSION），
  凡是「这份文件的格式约定」，判据都应该落在**路径**上，而不是调用方顺手传进来的枚举。
- P42b 的「不存在就在标签目录建一份」对普通轨道是贴心设计，对**有固定归属的公共文件**就是灾难；
  任何「文件不存在就落盘」的分支都要先问一句：这个文件该属于哪一层（公共/标签/用户）。

## §5.72 P113g：右键新建营地轨道时编辑器报「只能打开轨道文件」

现象（用户）：在营地配置子列表里右键轨道格（`2.txt` 这个格子，文件还不存在），
`轨道编辑器` 弹出「只能打开轨道文件。」后直接退出，轨道文件倒是被建出来了。

根因：`OpenTrack()`（`轨道执行器.cpp`）发现文件不存在时按 P42b 建文件，
模板取 `sprintf(tmpl, "%s空轨道.txt", destDir)`；P113f 之后营地配置的 `destDir` 是**程序根目录**，
而程序根目录**没有** `空轨道.txt`（只有 `1\空轨道.txt`、`2\空轨道.txt` 这些标签目录里才有），
`CopyFileA` 失败后走到「连模板都没有，就建个空文件」的兜底：`fopen_s(..., "wb")` 建出 0 字节文件。
编辑器启动时 `轨道编辑器.cpp:8844` 用 `CheckFileType()` 读首行，空文件既不是 `轨道版本号=` 也不是 `人物1位置=`，
返回 0 → 弹「只能打开轨道文件。」并 `return 0`。

改动（`轨道执行器.cpp`，2 处）：
1. 建文件的模板改成三级回落：`<destDir>\空轨道.txt` → `<g_configRoot>资源文件\Track_初始.txt`（随程序发布，77 字节，首行 `轨道版本号=v3.5`）
   → `CampWriteEmptyTrack()` 直接写一份最小合法轨道（`轨道版本号=v6.7.2` + 人物位置等 13 行，161 字节）。
   **删掉原来写 0 字节文件的兜底**——它只会让编辑器报错，还留下"看起来建好了"的假象。
2. `OpenTrack()` 打开前加一道自检：路径存在但**大小为 0 字节**时，说明是旧版残留，直接 `CampWriteEmptyTrack()` 补齐；
   有内容的文件一律不动（避免把用户误拖进来的列表覆盖掉）。

数据修复：`dist\FvmTrack-v6.7.2-x64\预制列表\营地配置\配置2\2.txt` 原本 0 字节，已按同目录 `1.txt` 的 161 字节空轨道内容补齐。

验证：`MSBuild 轨道编辑器.sln -p:Configuration=Release -p:Platform=x64` exit 0（0 error）；
`x64\Release\轨道执行器.exe` 1696768 字节。

教训：
- 「兜底建个空文件，让下游自己初始化」是最危险的兜底：下游用「能不能解析」判断文件类型，
  空文件必然被判无效，于是表现为「文件建出来了但打不开」，排查时容易被"文件明明存在"带偏。
- 新建文件的模板必须跟**文件归属目录**一起考虑：模板放在标签目录，而目标在公共目录，就会出现"有模板也用不上"。

## §5.73 P113h：右键营地轨道报「只能打开轨道文件。」——配置叠加的「平铺兜底」排错了位置

现象（用户反馈）：在「营地配置 → 编辑营地列表…」打开的营地列表里，右键 `1P轨道 / 2P轨道` 格，
弹出 `提示：只能打开轨道文件。`；营地配置目录里的 `1.txt` / `1+.txt` 都是 161 字节的合法轨道。

根因：`ConfigReadPath()`（`轨道执行器.cpp:885`）的规则顺序是

1. `<标签>\<完整相对路径>` 存在 → 用它；
2. **（P69 差异层平铺）`<标签>\<文件名>` 存在 → 用它**；
3. `<公共>\<完整相对路径>` 存在 → 用它；
4. 原样返回相对路径。

营地轨道在列表里是**裸文件名**（`1.txt`），`GetPureTrack` 展开成
`预制列表\营地配置\10月奇境\1.txt` 后，规则 ② 先把它试成 `<标签>\1.txt`——
而标签目录根下恰好存在历史遗留的同名文件（`1\1.txt`、`1\1+.txt`），
于是返回的是标签目录里那份陈旧副本（甚至 0 字节），编辑器 `CheckFileType()` 判 0，
就报「只能打开轨道文件」。诊断日志（临时加的 `_diag_open.log`）实测：

```
[in ] raw=[预制列表\营地配置\10月奇境\1.txt] ... configDir=[...\1\] exist=1
[out] path=[...\_t113h\1\1.txt] exist=1
```

改法：把「平铺兜底」挪到公共目录之后（规则 ② ↔ ③ 互换），即
`<标签>\<完整路径>` → `<公共>\<完整路径>` → `<标签>\<文件名>` → 原样。
营地配置的轨道有正主在公共目录里，就不会再被标签目录的同名文件劫持；
而真正只存在于标签目录里的老式平铺文件仍然能被规则 ③ 兜住。

离线验证（`_sim_readpath.py`，对真实 dist 目录逐个路径比对旧/新规则）：

| 相对路径 | 旧 | 新 |
|---|---|---|
| `预制列表\营地配置\10月奇境\1.txt` | `1\1.txt` | `预制列表\营地配置\10月奇境\1.txt` |
| `预制列表\营地配置\配置1\1.txt` | `1\1.txt` | `预制列表\营地配置\配置1\1.txt` |
| `营地\1.txt` | `1\1.txt` | `营地\1.txt` |
| `用户参数\文本\大厅名.txt` | `1\用户参数\文本\大厅名.txt` | 不变 |
| `k1p.txt` | `k1p.txt`（公共） | 不变 |

同时删掉了排查期间临时加进 `OpenTrack()` 的两处 `_diag_open.log` 诊断代码。

验证：`MSBuild 轨道编辑器.sln -p:Configuration=Release -p:Platform=x64` exit 0（0 error）；
`x64\Release\轨道执行器.exe` 1696768 字节（`_diag_open` 字符串 0 处）；
`docs\package.py` 重打包 → `dist\FvmTrack-v6.7.2-x64`（19.2 MB）+ zip（14.5 MB / 3155 条目）。

教训：
- 配置叠加的「兜底规则」必须排在「正主规则」之后；只要兜底去猜文件名，就会和
  「按文件名存在同名副本」的目录结构打架，表现为「打开的是另一份文件」这种极难看的 bug。
- 调试用的临时日志要留明确的删除清单（本轮同时清了 `_diag_open.log`、`_t113h\`、`_rclick.py`）。
- 这台机器上 `PostMessage(WM_RBUTTONDOWN/UP)` 发不进执行器（左键可以）；
  右键必须 `SetForegroundWindow` + `ClientToScreen` + `SetCursorPos` + `mouse_event`。


## §5.74 P113i：营地配置的轨道被建到了 `<标签>\1\` 下 —— 手工输入的裸文件名没展开

现象（用户反馈）：在「10月奇境」这个营地配置的列表里，把 1P 轨道填成 `2.txt` 再打开，
结果在 `<标签>\1\2.txt` 建出了一个 254 字节的文件（正好是 `1\空轨道.txt` 的副本），
编辑器标题显示「轨道路径：[1P] 1\2.txt」；而 `预制列表\营地配置\10月奇境\2.txt` 从头到尾没被创建过。

根因是三条链叠在一起：

1. 营地列表文件里轨道只写文件名（P113c 的设计），读盘时由 `ExpandCampTrackName()`
   补成 `预制列表\营地配置\<配置名>\<文件名>`；**但手工输入这条路径绕过了补全**：
   左键轨道格 → `InputTrack()` → `ApplyTrackToSelected()` 把用户输入的原始文本直接写进
   `advance[].track[]`，于是内存里留着裸名 `2.txt`。
2. `OpenTrack()` 拿裸名去 `ConfigReadPath()`：① `<标签>\2.txt` 不存在 → ② 公共 `2.txt` 不存在
   → ③ 平铺兜底 `<标签>\2.txt` 仍不存在 → 原样返回 `2.txt`。
3. `OpenTrack()` 的建文件分支靠 `strncmp(path, campConfigDir, ...)` 判断「这是营地轨道吗」，
   裸名里根本没有「营地配置」四个字，判断失败 → `destDir` 保持 `g_configDir`（`<标签>\1\`）
   → `CopyFileA("<标签>\1\空轨道.txt", "<标签>\1\2.txt")`，正好 254 字节。

二级隐患：即使内存里已经是展开后的 `预制列表\营地配置\<cfg>\2.txt`，只要该文件还没建、
而 `<标签>\2.txt` 恰好存在，`ConfigReadPath()` 的第③步平铺兜底仍会把它抢走。
P113h 只把兜底的**顺序**挪到了公共目录之后，没有排除「营地配置路径压根不该走兜底」这个前提。

改法（五处，都在 `FvmTrack-main\轨道执行器\轨道执行器.cpp`）：

- **C1** 新增 `static bool IsCampScopedRelative(const char *rel)`（`:884-893`）：
  判断 rel 是否以 `预制列表\营地配置\` 开头（或正好等于 `预制列表\营地配置`）。
  放在 `ConfigReadPath` 之前；不能直接用 `campConfigDir`——它定义在 `:24888`，在 885 行之后。
- **C2 / C3** `ConfigReadPath()`（`:895-935`）：`const bool campScoped = IsCampScopedRelative(rel);`
  之后，把「`<标签>\<完整路径>`」（`:907`）和「按文件名平铺兜底」（`:924`）两条分支都加上
  `!campScoped &&`。营地配置的相对路径只去 `g_configRoot` 找；找不到就原样返回，
  交给 `OpenTrack()` 的建文件分支落到公共目录。
- **A** `OpenTrack()`（`:43433-43443`）：拿到 `GetPureTrack()` 的纯轨道后，若当前列表是营地配置列表
  （`IsCampConfigListPath(plot[curList].advancePath)`）且路径是相对的，先
  `ExpandCampTrackName(plot[curList].advancePath, expandedPath)` 再往下走。
- **B** `OpenTrackFolder()`（`:43523-43532`）：同上，「打开所在文件夹」也先展开。
- **D** `ApplyTrackToSelected()`（`:39235-39243`）：写进内存之前就先展开
  （`char resolved[maxPath]`），三处用到 track 的地方全部改用 `resolved`。
  这样内存里的值和「刚从文件读进来」的状态一致，不留「刚输完还没重载」的窗口期。
- **E** `ExpandCampTrackName()`（`:35226-35229`）：`if (strpbrk(track, "|>") != nullptr) return;`。
  `track` 字段的完整形态是 `<加速毫秒>|<ban卡列表><纯轨道>`（`ExtractTrack` / `GetPureTrack`），
  带指令的整串不能当文件名拼；`OpenTrack()` 内部会先用 `GetPureTrack()` 切出纯名再展开，功能不受影响。

写回列表时 `StripCampTrackName()` 照旧去掉前缀，所以 `营地任务.txt` 里仍然只有 `2.txt`，
老配置照样能读，存盘格式没变。

验证：`python docs\_rebuild.py` → `build ok`（46541 → 46680 行）；
新增隐藏自测 `--p113itest`（`轨道执行器.cpp:46508` 起）跑出
`ok1=1 ok2=1 ok3=1 ok4=1 ok5=1 ok6=1`：

| 项 | 检查内容 |
|---|---|
| ok1 | 裸名 `__p113i_probe.txt` 展开成 `预制列表\营地配置\自测P113i\__p113i_probe.txt` |
| ok2 | 配置目录里没有该文件时 `ConfigReadPath` 原样返回，没被 `<标签>\` 下的同名陈旧副本顶替 |
| ok3 | `500|3.txt` 不整体当文件名拼 |
| ok4 | `ApplyTrackToSelected` 写进内存时就已展开 |
| ok5 | 普通列表写轨道不展开（回归） |
| ok6 | 普通路径仍走 `<标签>` 优先（回归） |

同时删掉了 dist 里这次 bug 产生的脏文件 `dist\FvmTrack-v6.7.2-x64\1\2.txt`（254 字节）。

教训：
- 「读时补全」和「写时短写」是一对，**任何绕开读盘路径的入口都必须手动补全**；
  否则内存里会同时存在「全路径」和「裸名」两种形态，下游判断（这里是 `strncmp` 前缀匹配）就会翻车。
- 兜底规则不仅要排对顺序，还得能识别「这条路径压根不属于兜底的适用域」。
  P113h 只调顺序治的是「有正主时被抢」，P113i 补的是「没正主时按文件名乱猜」。

## §5.75 P113j：营地「选择关卡」对话框多出一排空按钮 —— 关卡表被读了两次，计数累加

现象：右键营地行「选择关卡」，「戚风日…坚果夜」6 个按钮后面多出一排（本次 5+4+3，共 12 个）
没有名字的空按钮框。时有时无。

根因链：

1. 对话框本身在资源里只有 1 个模板按钮（`轨道执行器.rc:469`，`PUSHBUTTON "关卡0",idLevel0`），
   其余全部由 `CreateLevelButton()`（`轨道执行器.cpp:7594`）按 `levelNum[advance.type]` 动态生成。
   按钮变多 = 计数变大。
2. `LoadNormalLevel()`（`轨道执行器.cpp:36864`）里的 `levelNum[basicTypeNum + type]++` 是全文唯一一处
   关卡计数自增，**只累加、从不清零**。
3. 而启动时它被走了两遍：`:45832` 直接调一次，`:45899` 经 `ReloadConfigAssets()`（`:45473`）又调一次
   （`:45480`）。营地段在 `附加程序\文本\普通关卡.txt` 里恰好 6 行，于是 6 → 12；第 7–12 个按钮因为
   `islandLevel[6][6..11]` 零初始化，`GetLevelName()` 取到空串，就成了空框。
4. 「时有时无」是竞态：`ReloadConfigAssets()` 开头 `:45475` 有 `if (!isLoadFinished) return;`。
   后台资源线程没加载完就只走一遍（6 个），加载完了就走两遍（12 个）。
5. 更严重的是每切一次标签（`SwitchToList` `:4781` → `ReloadConfigAssets`）都会再累加：
   12 → 18 → 24…，一旦超过 `maxIslandLevelNum = 20`，`islandLevel[type][level]` 就越界写；
   超过 `maxLevelNum = 25`，`CreateLevelButton()` 里的 `HWND hButton[maxLevelNum]` 也越界。

改法（`轨道执行器.cpp`）：

- **A** `LoadNormalLevel()` 开头（`InitTicket()` 之后、`fopen_s` 之前，`:36868-36873`）先把岛屿段计数清零：

  ```cpp
  for (int i = 0; i < islandTypeNum; i++)
    levelNum[basicTypeNum + i] = 0;
  ```

  只清 `basicTypeNum` 之后的岛屿段（美味～龙渊，营地是 `basicTypeNum + 6`）；
  前面 0–5（悬赏/勇士/魔塔/跨服/副本/任务）是静态固定的，且 `InitTicket()` 只读 `levelNum[0]`，不动。
  于是本函数变成**幂等**：读几次结果都一样。
- **B** 两处越界保护（`:36894`、`:36906-36908`）：段落数 `type >= islandTypeNum`、
  单岛关卡数 `level + 1 >= maxIslandLevelNum` 时 `break` 停止读取，避免别人改坏
  `普通关卡.txt` 把 `islandLevel` / `typeName` / `islandLocation` 写爆。
- **C** 顺手删掉 `:36898-36901` 的调试残留 `if (type == 11) { int a = 1; }`。

为什么不选「启动时只调一次」：切换标签要按新标签的 `普通关卡.txt` 重载关卡表，
减少调用次数治不了根，只能让函数自己幂等。

验证：`python docs\_rebuild.py` → `build ok`，46680 → 46752 行；
隐藏自测 `--p113jtest`（`轨道执行器.cpp:46608` 起）输出 `ok1=1 ok2=1 ok3=1 ok4=1`，
`expectCamp=6 first=6 second=6 third=6 campName=[营地]`。

| 项 | 检查内容 |
|---|---|
| ok1 | 首次加载后营地关卡数 == 文件里营地段的行数（6） |
| ok2 | 第二次加载后计数不变（修复前会变 12） |
| ok3 | 第三次加载后计数不变（修复前会变 18） |
| ok4 | 越界保护没误伤段落解析：营地类型名仍是「营地」 |

教训：**「重复调用要幂等」是所有「可被重载」的载入函数的默认要求**。
`levelNum[]` 这种「静态初值 + 边读边 ++」的计数，只要函数可能被第二次调用，
就必须在入口处显式清零；靠「只调用一次」的约定是靠不住的 —— 竞态和后续新加的重载点
都会把它打破。

## 5.76 P113k：营地勾选按 (窗口, 配置) 分开存

### 问题
营地勾选只存在 `预制列表\营地配置\<配置名>\营地任务.txt` 的第 1 列，
两个标签窗口打开同一份配置时共用同一份勾选，后保存的覆盖先保存的，
无法「窗口 1 跑 A 组、窗口 2 跑同一配置的 B 组」。

### 改法
代码里其实早就预留了「用户层勾选覆盖文件」的位置（`CampSelectionPath` /
`ApplyCampSelectionOverride` / `SaveCampSelectionOverride`），但写入端是死代码
（`SaveListTo` 里条件是 `itemInfo == CAMP_MISSION`，而所有调用点传的都是 `ADVANCE`）。
本次把这条链路接通，并加上窗口维度：

1. `CampSelectionPath`（`:25112`）加 `int list`，路径变成
   `用户参数\文本\营地配置勾选\<配置名>_<list+1>.txt`。
2. `ApplyCampSelectionOverride` / `SaveCampSelectionOverride` 同步加 `int list`。
3. `LoadListFrom` 调用处（`:25380`）传 `list`。
4. `SaveListTo` 的写端条件改成 `(itemInfo == CAMP_MISSION || IsCampConfigListPath(path))`，
   传 `list`，写完 `g_campLoadedConfig[0] = 0` 让营地缓存失效。
5. `EnsureCampLoaded` 加 `bool force = false`；`InsertCampMission`（`:35758`）与
   启动检查阶段（`:36008`）都传 `true`，每次按磁盘最新勾选重读。

### 为什么这样设计
- 只动 4 个函数 + 2 个调用点，不碰 `Advance` 结构、`track.h`、主列表格式。
- `营地任务.txt` 第 1 列继续写（最近一次保存的勾选），作为新窗口第一次打开时的初始值；
  老用户没有覆盖文件时行为完全不变。
- 回退只需删掉 `用户参数\文本\营地配置勾选\` 目录。

### 自测
`--p113ktest` 写 `p113ktest.log`：
- ok1：两窗口路径不同（`_1.txt` / `_2.txt`）
- ok2：窗口 1 读回自己的勾选 [1,0,1,0]
- ok3：窗口 2 读回自己的勾选 [0,1,0,1]
- ok4：保存后互不覆盖

实测 `ok1=1 ok2=1 ok3=1 ok4=1`。

### 顺带修好的
上一轮报的「营地任务没勾的也跑了」正是 `EnsureCampLoaded` 缓存不失效 ——
第 5 条改动（force）把它一起解决了。

### 教训
**预留了接口却没接通，比没有接口更危险**：`SaveCampSelectionOverride` 一直存在、
`ApplyCampSelectionOverride` 一直在读，只有写端是死代码，结果「看起来有这个功能」
但永远不会生效。写分支条件时要用和读分支同一套判断（`IsCampConfigListPath`），
否则 `itemInfo == CAMP_MISSION` 这种「看似合理」的条件会在所有 `ADVANCE` 调用点下永久失效。

## 5.77 P113l：子列表状态按窗口分开存

### 现象
一个窗口「退回主列表」之后，另一个还在营地子列表里的窗口变得点不动，
「退到主列表」按钮变灰、点了也没反应，只能一直卡在子列表。

### 根因
`轨道执行器.cpp:1576` 原来是：

```cpp
int g_subListKind = 0;   // 0=主列表，1=公会，2=情侣，3=营地
```

**只有一份全局变量**，而旁边的 `g_subListReturnPath[maxListNum][maxPath]` 是每窗口一份。
于是多窗口同时开子列表时状态互相踩：

1. 窗口 1 进子列表：`g_subListKind` 0→3，记下窗口 1 的主列表路径；
2. 窗口 2 也进子列表：`OpenPresetList` 里 `if (g_subListKind == 0)` 不成立，
   **不记** 窗口 2 的主列表路径（`g_subListReturnPath[1]` 保持空）；
3. 窗口 1 退回：`g_subListKind` 清回 0；
4. 窗口 2 实际还在子列表，但全局状态说「在主列表」：
   - 按钮绘制（`:37780`）走主列表分支 → 变灰不可点；
   - 点击进 `BackToMainList`（`:35883`）→ `if (g_subListKind == 0) return;` 直接返回。
   即使能进去，`g_subListReturnPath[1]` 是空的，也恢复不回主列表。

### 改法（六处）
1. `:1576` `int g_subListKind = 0;` → `int g_subListKind[maxListNum] = {};`，注释注明每窗口一份。
2. `:35868` `if (g_subListKind == 0)` → `if (g_subListKind[list] == 0)`（窗口 2 也能记下自己的主列表路径）。
3. `:35876` `g_subListKind = kind;` → `g_subListKind[list] = kind;`
4. `:35883` `if (g_subListKind == 0)` → `if (g_subListKind[curList] == 0)`
5. `:35896` `g_subListKind = 0;` → `g_subListKind[curList] = 0;`
6. `:37780` `if (g_subListKind != 0)` → `if (g_subListKind[curList] != 0)`

### 自测
`--p113ltest` 写 `p113ltest.log`：
- ok1：初始两个窗口状态都是 0；
- ok2：窗口 1 置 3 之后，窗口 2 仍是 0（不串）；
- ok3：窗口 1 清回 0 之后，窗口 2 仍是 0。

实测 `ok1=1 ok2=1 ok3=1`。

### 教训
**「每窗口一份」的数组旁边，不能放一个「全局单份」的配套状态**。
`g_subListReturnPath` 已经是 `[maxListNum]` 了，但 `g_subListKind` 还停留在单变量，
这种「一半分窗、一半不分」的结构在单窗口测试里永远看不出问题，
一旦两个窗口同时进子列表就必然互相踩。新增「每窗口状态」时要连配套标志一起分窗。

## 5.78 【P113m】2P 当房主时一直报「邀请列表中未找到队友名字」

### 现象
双人高级任务里由 2P 当房主时，邀请队友失败，日志写：

```
[10/30 00:07:12] 第1局：[1P]邀请列表中未找到队友名字
任务中断
```

`执行记录\2026.10.30-00.06.48_高级任务1\` 里的两张现场图说明不是「人不在」：
`ID_第1次中断_1P.png` 是 1P 的岛屿主界面，右侧玩家列表第一行就是房主 `青酱可可爱`；
`ID_第1次中断_2P.png` 是房主的房间「玫瑰夜」，邀请面板「大厅」页里只有房主自己和
另一个人，没有 1P。也就是说 **1P 看得见房主，房主却找不到 1P**。

### 根因：截歪的细角色名图被永久复用
`Invite()` 判断「邀请列表第 line 行是不是队友」靠 `IsLightNameEqual()`，它拿
`work[task].lightName[account]`（队友的细角色名小图，83x12）去和房主窗口截图
`(460, 150+line*30)` 处逐像素比。这张小图只有三个来源：

1. `CatchLightName()` 从房主好友列表的搜索结果里截 `(280,188)`；
2. `SaveRoleName()` 把它和粗角色名一起存进 `用户参数\角色名\<code>.png`；
3. `EnterLevel()` 下次进关卡前用粗角色名在角色名库里匹配，命中就**直接用库里的细名图**。

问题出在整条链上一个检查都没有：

- `CatchLightName()` 原来是 `void`，截到什么算什么。如果那时好友列表没刷出来、
  搜索结果不在 `(280,188)`，截到的就是一整块纯底色，**一个文字像素都没有**；
- 这种空图照样被 `SaveRoleName()` 存进角色名库；
- 之后每一局 `EnterLevel()` 都拿粗角色名匹配到这个条目，直接用空图，
  `IsLightNameMatched[account]` 被置成 `true`；
- 而 `IsLightNameMatched` **全文没有任何一处置回 `false`**（只有定义、两处置 `true`），
  于是第一次截歪之后，每一局都在用同一张空图去比，必然「未找到队友名字」。

这解释了「时好时坏」：只要第一次进双人任务时截图那一下刚好没准备好，这个号就永久坏了。

### 改法（`轨道执行器\轨道执行器.cpp`）
1. `:24420-24455` `CatchLightName()` 由 `void` 改为 `bool`：转换颜色时统计转成了
   `inviteeNameColor`（0x993300）的像素数，`return textNum > 0`。
   一个都没转成，说明这块区域里根本没有好友列表的名字。
2. `:24578-24587` `CatchInviteeName()` 里检查返回值：`!CatchLightName` 时关掉好友界面、
   `ReportError(task, 1-account, "队友名字截图失败", "好友列表里没有截到队友名字")` 并返回 0，
   **不再调用 `SaveRoleName()`** —— 空图进不了角色名库，也就不会再污染后面每一局。
3. `:32929-32943` `EnterLevel()` 里从角色名库命中后，先把细名图拷到
   `work[task].lightName[account]`，再数一遍有没有 `inviteeNameColor` 像素；
   没有就当作没匹配到，继续找下一个库条目，最后落到下面重新截一次。
   （这一条专门治「历史遗留在库里的空图」，不然改完 1、2 之后旧库还会让老用户继续失败。）
4. `:24335-24350` `Invite()` 的扫描改成最多两轮：第一轮没找到时，关掉邀请面板、
   把 `IsLightNameMatched[account]` 复位为 `false`、再重新打开面板拉一次最新列表。
   复位的作用是让**下一局** `EnterLevel()` 在岛屿主界面重新截一次名字——
   房主此刻在房间里，房间界面没有好友按钮，当场重截必然失败，所以只在下一局做。

### 自测
`--p113mtest` 写 `p113mtest.log`：
- ok1：把 `work[0].map` 的细名区域整块填成底色，`CatchLightName()` 必须返回 `false`；
- ok2：底色里再点一排 `0xa45815`，`CatchLightName()` 必须返回 `true`。

实测 `ok1=1 ok2=1`。

### 教训
**「从屏幕上截一张图当模板，然后永久复用」这种设计，必须给截图加有效性校验**。
截图的失败方式是「安静的」——不会抛异常，只会得到一张纯底色图，
而这张图在逐像素比对里永远比不中，表现成「对方明明在，就是找不到」。
凡是把截图存盘、跨局复用的地方，都要先问一句：这张图怎么判断它是不是空的。

## 5.79 P113n：邀请失败后强制重走「点好友→搜索→截图」

### 现象
P113m 修完后，用户复跑两局，仍然报 `[1P]邀请列表中未找到队友名字`。
用户的原话是「还是没有搜索」。

### 取证
`dist\FvmTrack-v6.7.2-x64\用户参数\角色名\` 里 31 张名字图，**最后一次写入是 10-29 02:41:58**；
00:06 和 00:21 两次运行**一张都没新增**。
也就是说，「点好友→搜索→截图」这个模块（`CatchInviteeName`）在这两次运行里
**压根没被执行过**。

### 根因
`EnterLevel()` `:32907-32915` 那段只在 `!work[task].IsLightNameMatched[account]` 时进入。
进去之后**先**拿左上角粗角色名去 `roleName[]` 库里做 `IsBitmapEqual` 匹配：

    for (int i = 0; i < roleNameNum; i++)
      if (IsBitmapEqual(roleName[i].image, work[task].heavyName[account], heavyNameWidth, heavyNameHeight))
      {
        CopyMap(...);                       // 直接用库里的细名图
        work[task].IsLightNameMatched[account] = true;
        break;
      }

一旦库匹配命中，`IsLightNameMatched` 立刻置 `true`，**下面的 `CatchInviteeName` 就被跳过了**。
而库里那些图是 10-29 凌晨留下的，早已不是当前这个号（或当时就没截对），
拿它去和邀请列表逐像素比，必然一场比不中——表现就是「怎么也找不到队友名字」，
且整个程序生命周期内都不会再去搜索一次。

P113m 的三处改动都没解决这一点：它只保证「截到的图不能是空的」，
但库里那张图**不空、只是错的人**，校验照样放行。

### 改动（4 处 + 1 组诊断日志）
文件：`轨道执行器\轨道执行器.cpp`（46890 行 → 46928 行）

1. `:24268-24272` 新增文件级标记：

       /*【P113n】某局邀请失败时置位，表示当前这张细角色名图不可信。*/
       static bool isLightNameNeedCatch[maxTaskNum][2] = {};

2. `:24384-24392` `Invite()` 在 `invitationResult == 1` 时置位：
   `isLightNameNeedCatch[task][account] = true;`（在原有的
   `IsLightNameMatched[account] = false` 之外，再加一层「必须重截」的意图）。

3. `:32913` `EnterLevel()` 的进入条件放宽为
   `if (isLightNameNeedCatch[task][account] || !work[task].IsLightNameMatched[account])`。

4. `:32935` 库匹配循环加短路：`for (int i = 0; i < roleNameNum && !isLightNameNeedCatch[task][account]; i++)`，
   并在循环前 `if (isLightNameNeedCatch[task][account]) work[task].IsLightNameMatched[account] = false;`
   —— 标记为真时**完全不碰角色名库**，直接落到下面的 `CatchInviteeName`。

5. `:32960-32965` 重截成功后清除标记（`CatchInviteeName` 返回非 0 才清）。

6. `:4607-4621` 新增 `DumpNameCatch()`，日志落
   `<标签>\用户参数\文本\名字截取调试.txt`（追加写，带本地时间），
   在「邀请失败置位」「跳过库匹配开始重截」「重截成功」三个点各记一行。

### 为什么不在房间里当场重截
房主在房间里时，`friendButton = { 40, 106 }` 这个坐标被房间面板盖住，
点下去打不开好友界面，当场重截必然失败。所以置位只是「记账」，
真正的重截发生在**下一局 `EnterLevel`**——那时双方都回到岛屿主界面，
好友按钮可用（`FindPictureInMap(task, "排行")` 顺便确认了这一点）。

### 验证方式
这次没法用隐藏自测覆盖（全是真实界面交互），改为现场取证：
跑一局失败后，看
- `用户参数\角色名\` 是否新增了图片文件（新增 = 搜索模块真的跑了）；
- `用户参数\文本\名字截取调试.txt` 里是否有「跳过库匹配，开始重截」「重截成功」两行。

### 教训
**「缓存命中」和「缓存正确」是两件事**。P113m 校验了缓存图「不是空的」，
却没有校验它「是不是这个人的」。凡是拿旧图当模板去比对的路径，
都必须有办法在比对失败时**回到源头重新采集**，否则一个错误的缓存会永久生效。

## 5.80 P113o：邀请失败的真凶是「把路人的名字当队友」

### 现象
P113n 修完后用户反馈：「第一次刷新后能搜到了，第二次重新启动又搜不到，搜索界面输入的是 vac」。

### 取证
把 `用户参数\角色名\` 的 32 张 PNG 全部读出来逐张比对，库里的内容是：

- `0.png` 与 `31.png` 像素完全一致（粗名 + 细名都一样）；
- `1.png` ~ `12.png` **12 张一模一样**；
- 其余大量是**别的玩家**：`小反。`、`小熊不爱吃糖`、`春雨画虹`、`合照`、
  `我不是桃桃酱`、`青柠可可颂`、`雪兔可可颂`、`苦梦`、`千秋月落`、
  `芒果味橘子`、`诗与江南同在`、`狂水一華`、`夜航船记事`、`墨佛`、`s洛sy`、`zzzi`。

这些都不是队友的名字，说明「搜索出来的人」被当成队友存了下来。

### 根因链
1. `CopyInviteeName()` 三击队友窗口 `(152, 44)` 选中名字后按 `Ctrl+C`。
   **复制前没有清空剪贴板**——三击没选中、或窗口没焦点导致 `Ctrl+C` 不生效时，
   读到的是**剪贴板上一次残留的文本**（本次就是 `vac`）。
2. `PasteInviteeName()` 的校验是「粘进搜索框的内容 == 复制到的内容」。
   两边都是同一个残留串，校验**通过**——程序以为拿到队友名了。
3. 拿 `vac` 去搜索，搜到某个路人，`CatchLightName()` 从搜索结果里截下**那个路人**的名字，
   `SaveRoleName()` 当成队友存进库。
4. `SaveRoleName()` 是「找一个没被占用的编号就新增」，**永不覆盖** →
   同一个号能堆出十几份，库里混进一堆路人。
5. `EnterLevel()` 的库匹配 `for (int i = 0; i < roleNameNum; i++)` 从头开始找，
   命中的是**最老**的那份——可能早就错了。

### 改动（6 处）
文件：`轨道执行器\轨道执行器.cpp`（46928 行 → 47055 行，含自测）

1. 新增 `SetClipboardProbe(const char *text)`：`OpenClipboard` + `EmptyClipboard` +
   写入指定文本，最多重试 3 次，返回是否写成功。
2. 新增 `DumpNameCatchText(tag, task, account, text)`：把复制到/粘上的**实际文本**
   记进 `用户参数\文本\名字截取调试.txt`。
3. `CopyInviteeName()`：复制前写入占位串 `__P113O_COPY_PROBE__`；
   之后读到的若是这个占位串，直接判失败（`Ctrl+C` 没生效），不再误读残留；
   另外拒绝含控制字符（`< 0x20`）和长度 > 24 的文本。
4. `PasteInviteeName()`：把实粘内容记进日志（复制失败和粘贴失败要能分开看）。
5. `SaveRoleName()`：先遍历 `roleName[]`，粗角色名完全一致就**覆盖**该条目的细名图并落盘，
   只有找不到才新增编号。
6. `EnterLevel()`：库匹配改成 `for (int i = roleNameNum - 1; i >= 0; ...)`，从最新往最旧找。

### 自测
`--p113otest` 写 `p113otest.log`：
- ok1：写入占位串后读回，必须正好是占位串；
- ok2：再写一段内容读回，必须一致（占位机制可反复使用，不会吃掉正常内容）；
- ok3：含 `\x01` 的文本必须被判为非法角色名。

实测 `ok1=1 ok2=1 ok3=1`。

### 教训
**「两个地方读到同一个错误值」不构成校验**。
`PasteInviteeName` 比对的 `expect` 和 `actual` 都来自同一次失败的复制，
它们当然相等；这种「自证」式校验在源头出错时完全失效。
校验必须对上一个**独立的**事实——这里的正确做法是：
先确认剪贴板里确实是刚从队友窗口复制出来的东西（占位串法），再去比对。

## 5.81 P113p：营地子任务 1P/2P 轨道被对调

### 现象
营地配置里写的是 `1P=4+.txt、2P=4.txt`，执行时变成 `1P=4.txt、2P=4+.txt`，卡组同样对调。

### 根因
`InsertCampMission()` 插入营地子任务后有一段交换：

```cpp
// 【P81】该行是 2P 单人参与时，交换 1P/2P 轨道与卡组
if (advance.host == 1)
{
  SwapStr(advance.track[0], advance.track[1]);
  Swap(&advance.deck[0], &advance.deck[1]);
}
```

注释写的是「2P **单人**参与时」，代码却只判断 `advance.host == 1`（2P 当房主），
没有判断 1P 到底参不参与。于是两个号都上的时候也会交换，
把用户在营地配置里写的顺序整个翻过来。

交换本身是有理由的：单人只开一个号时，游戏里那个号占的是 1P 位置，
所以要把 2P 的轨道挪到 `track[0]` 才能对上。错的是「双人也交换」。

### 改法
把判断抽成独立函数（放在 `InsertCampMission()` 之前）：

```cpp
static bool ShouldSwapCampTrack(const Advance &advance, const int *isInvolved)
{
  return advance.host == 1 && isInvolved[0] == 0;
}
```

调用点改为 `if (ShouldSwapCampTrack(advance, work[task].isInvolved))`，
并在 `InsertCampMission()` 开头加 `const int task = GetTask(list);`。
`work[task].isInvolved[]` 由 `TaskReady()` 在任务启动前算好，此时一定可用。

### 自测
`--p113ptest` 写 `p113ptest.log`：

| 项 | 场景 | 期望 |
| --- | --- | --- |
| ok1 | 双人参与 + 2P 房主 | 不交换 |
| ok2 | 只有 2P 参与 + 2P 房主 | 交换 |
| ok3 | 只有 1P 参与 + 1P 房主 | 不交换 |
| ok4 | 双人参与 + 1P 房主 | 不交换 |

实测 `ok1=1 ok2=1 ok3=1 ok4=1`。

### 教训
注释里写的条件，代码里必须真有——这段注释挂在那里很久，没人发现代码少了一半。
另外：**用户配置的字段是数据，不是默认值**。程序自己改语义（交换）时必须把适用条件写全，
否则就是在用户不知情的情况下重写他的配置。

## 5.82 P113q 秒杀把 2P 游戏进程写崩（原字节未知时仍设了 originalLen）

**现象**：用户报「又提示游戏窗口已关闭，应该是秒杀崩溃了」。`任务日志.txt` 里
`[10/30 00:47:25] 第1局：[2P]游戏窗口已关闭，无法截图`，2P 的游戏进程消失、
退回 3366 游戏大厅；`ID_第1次中断_2P.png` 拍到的正是 3366 小号窗口。

**取证：时间线对齐（又是秒杀日志救的）**
```
00:46:35.773  秒杀队列 pid=24236,pid=3372
00:46:35.972  [1P 24236] 结构匹配命中 2 处 → 采用 0x54AE6D18，定位 0x54AE6D1A（74 6C）✅
00:46:36.331  [2P 3372]  结构匹配命中 2 处 → 采用 0x38C3B2C4，定位 0x38C3B2C6
00:46:36.331  [2P 3372]  目标已是补丁字节且原字节未知，不记录原字节
00:46:36.552  [1P]        脉冲关 → 恢复 74 6C ✅
00:46:37.945  [2P 3372]  补丁点不是条件跳转（当前=00 00），拒绝NOP
00:47:25                  任务日志：[2P]游戏窗口已关闭，无法截图
```
关键在这个 `00 00`：1.6 秒前那里是 `90 90`，`00 00` **不是游戏原本的字节，是我们自己写进去的**。

**根因三步**
1. `KillLocateStructural` 在 2P 进程里误命中：骨架 `85 C9 / 74 xx / C7 45 xx imm32`
   在数据区有巧合副本，按「`imm32` 最接近 `0x187`」挑中的 `0x38C3B2C4` 不是真指令。
2. `KillPatch` 的 `alreadyNop` 放行：`alreadyNop = (current[0] == 0x90 && current[1] == 0x90)`
   本来只该认「我们自己打的补丁」，但没校验本轮是否真的记过原字节，
   于是内存里恰好是 `90 90` 的假地址通过了校验。
3. **致命**：`memcmp(current, patch) == 0` 分支里有一句无条件
   `rt.originalLen = st.jumpLen;`，而 `rt.original` 是零初始化数组。
   `KillRestoreHold` 的唯一护栏是 `originalLen > 0`，于是脉冲到点就把
   `original`（= `00 00`）写进游戏内存。
   `00 00` = `add [eax], al` → 游戏执行到那里就崩。

顺带发现：那个分支里原有一个 `if (memcmp(current, patch, st.jumpLen) != 0)`，
外层已经是 `== 0`，**内层恒假**，等于每次都只走 `else` 记日志、`original` 从未被记录。

**四处改动**（`D:\Deep Learning\guidaoplus\FvmTrack-main\轨道执行器\轨道执行器.cpp`，47088 → 47195 行，纯 LF + UTF-8 BOM）
| # | 位置 | 改法 |
|---|---|---|
| 1 | `KillPatch` `:39131` | `alreadyNop` 追加前提 `&& rt.originalLen == st.jumpLen`：没记过原字节时，首次见到 `90 90` 一律拒绝 |
| 2 | `KillPatch` `:39180` | 删掉恒假的内层判断，引入 `bool originalKnown = (rt.originalLen == st.jumpLen);`，`rt.originalLen = originalKnown ? st.jumpLen : 0;` |
| 3 | `KillRestore` `:39234` | 新增护栏：`original` 全 0 时记日志并清状态、拒绝写回 |
| 4 | `KillRestoreHold` `:39289` | 同上，10 秒节流一条日志，直接 `return` 不写内存 |

**自测 `--p113qtest`**（`轨道执行器.cpp:47040` 起，插在锚点
`  // ================= 【P17b】隐藏自测：勾选多行时的批量同步 =================` 之前；
用 `VirtualAlloc` 分配一块 RWX 内存当假目标，`cwd` 是 `轨道执行器\`，日志 `p113qtest.log`）
| 项 | 场景 | 期望 | 实测 |
|---|---|---|---|
| ok1 | 假地址 `90 90` + `originalLen=0` | `KillPatch` 拒绝、内存不变、`originalLen` 仍 0 | 1 |
| ok2 | 记过原字节（`74 6C`）后再遇 `90 90` | 认可「已是补丁」、`originalLen` 保持 2 | 1 |
| ok3 | `originalLen=2` 但 `original` 全 0 | `KillRestoreHold` 一个字节都不写 | 1 |
| ok4 | 有可信原字节 `74 6C` | 正常还原成 `74 6C` | 1 |

**教训**
- 「长度字段有效」不等于「内容可用」。`originalLen > 0` 只是说「有 2 个字节要写」，
  没保证这 2 个字节是**从游戏里读来的**。零初始化数组在这里就是一颗地雷：
  护栏只检查长度，写出去的就是 0。
- **恒假的内层判断是 bug 的温床**：`if (memcmp(current, patch) != 0)` 写在
  `if (memcmp(current, patch) == 0)` 里面，读代码的人会以为「记原字节」那条路真的走过。
- 又一次验证：`游戏窗口已关闭` 这类现象，先对 `秒杀日志.txt` 的时间戳，
  比读十遍调用链快。§5.64（P110）已经写过这句话，这次仍然适用。
- 内存补丁的三道防线缺一不可：**定位要校验**（alreadyNop 收紧）、
  **写回要知道写什么**（originalKnown）、**写回前再确认一次**（全零护栏）。
## 5.83 P113r：公会任务资源迁移与死代码清理

**背景**：`1` 目录（2025-02-28 那套老运行目录）里的公会任务配置与轨道要并入当前包；
同时清掉从未被调用过的生成/改名函数，以及随包发布的冗余轨道目录。

**执行**（用户在 A/B/C 三案中选 A「一步到位」）

| 步骤 | 动作 |
|---|---|
| 1 | 备份 `dist\...\预制轨道`（866 文件）与 `预制列表\公会任务.txt`（7412B）到 `FvmTrack-main\_bak_p113r\` |
| 2 | 用 `1\预制轨道\`（509 文件）整体替换 → `公会任务\`(106)、`默认轨道`(209) 两个目录随之消失 |
| 3 | 用 `1\预制列表\公会任务.txt`（7134B，16 列）与 `公会任务.txt.kill`（672B）覆盖 |
| 4 | 删除 5 个死函数（`轨道执行器.cpp:45193-45290` 连续 98 行） |
| 5 | `python docs/_rebuild.py` → `build ok`（47200 → 47102 行） |

**删除的死函数**（grep 全仓确认 0 调用，`track.h` 无声明，其它三个项目不引用）

| 函数 | 原行号 | 说明 |
|---|---|---|
| `void LoadGuildNameFromList(int list, char(&guildName)[maxAdvanceNum][100])` | `:45194` | 仅被 `RenameWithGuildName` 调用 |
| `int LoadGuildName(char(&guildName)[maxAdvanceNum][100])` | `:45204` | 仅被 `MakeGuildSequence` / `RenameWithGuildName` 调用 |
| `void MakeGuildSequence(int list)` | `:45217` | 生成 `公会任务顺序表.txt`，0 调用 |
| `void MakeLoverSequence(int list)` | `:45237` | 生成 `情侣任务顺序表.txt`，0 调用 |
| `int RenameWithGuildName(int list, int nameList)` | `:45253` | 把轨道复制并改名到 `预制轨道\公会任务\<任务名>.txt`，0 调用 |

**为什么这两个目录「没用」**

- `预制轨道\默认轨道\`：`默认轨道\承载` 与 `预制轨道\承载轨道` 的 207 个文件**文件名与 MD5 全部一致**，
  外加 `常用卡片.txt`、`说明.txt` 两个说明文件；源码里搜 `默认轨道` **零引用**。
- `预制轨道\公会任务\`：106 个 `<编号>_<任务名>1P.txt` / `2P+.txt`，本应由 `RenameWithGuildName` 生成，
  但该函数 0 调用 —— 说明这些是随包发的，不是运行时产物。旧列表里有 4 条引用它
  （`53_SSS通关四级…`、`54_SSS通关五级…`、`77_…`、`78_…`），随步骤 3 换回老列表后引用自然消失。

**迁移后的 `预制轨道\` 结构**（6 目录 + 1 文件，509 个轨道）
`三岛`(7)、`专用轨道`(26)、`承载轨道`(207)、`美食大赛`(54)、`营地任务`(18)、`通用轨道`(196)、`说明.txt`。

**已知遗留**（老列表自带，非本次引入）
`1` 版列表引用的 98 条轨道里，有 2 条两边都没有：
`预制轨道\专用轨道\1_咖啡之水.txt`、`预制轨道\专用轨道\2_茁壮成长的虫子.txt`；
另有 4 条是裸名 `k1p.txt`。

**教训**
- 「有引用」不等于「引用有效」：`公会任务\` 那 4 条引用指向的是死函数本该生成、实际随包发布的名字，
  删之前必须先确认**谁在写**、**谁在读**，否则会误判成「有人在用所以不能删」。
- 替换资源目录要用「整体替换」而不是「逐个删」：目录里的文件是成套的，
  逐个判断哪个该留哪个该删，成本远高于整目录换掉。
- **改 `轨道执行器.cpp` 只用 Python 脚本（`utf-8-sig` 读写 + `newline=''`）**，
  `edit` 工具会抹掉 UTF-8 BOM，导致 MSVC 按 GBK 解析中文注释而报 `C2131`/`C1003`。
## 5.84 P113s：公会任务列表「秒杀」列整列变 0（.kill 找错目录）

**现象**：迁移完公会任务资源后，打开 `预制列表\公会任务.txt`，表格最右边的「秒杀」列
80 行全是 `0`；`.kill` 文件确实存在（672 字节，`1=3000`、`2=3000`、`3=-1`…）。

**根因链**

1. `LoadListFrom(int list, char *path, ...)` `:25354-25360` 会把传进来的相对路径解析成**绝对路径**：
   ```cpp
   if (!IsAbsolutePath(path))
   {
     ConfigReadPath(path, configList);
     if (strcmp(configList, path) != 0)
       path = configList;      // ← path 从「预制列表\公会任务.txt」变成「D:\...\1\预制列表\公会任务.txt」
   }
   ```
2. `ConfigReadPath` 是「标签目录优先」，而 `dist\1\预制列表\公会任务.txt` 有一份 **7492 字节的旧副本**
   （用户以前编辑公会列表时被 `ConfigWritePath` 写进标签目录的），于是列表读的是标签目录那份。
3. `MergeKillFile(advance, advanceNum, path)` `:25528` 拿到的就是这个绝对路径，
   `.kill` 于是被拼成 `dist\1\预制列表\公会任务.txt.kill` —— **那里没有**（`.kill` 在公共目录）。
4. `MergeKillFile` `:25020-25021` 里 `fopen_s` 失败直接 `return`，不打日志、不报错，
   所有 `advance[i].killInterval` 保持 `memset` 后的 0。
5. 界面 `KillRowValue()` `:39493` 读的就是这个内存值 → 整列 0。

**为什么标签目录会冒出副本**（`ConfigWritePath` `:962-1001`）

```cpp
sprintf_s(direct, "%s%s", g_configDir, rel);   // dist\1\预制列表\公会任务.txt
strcpy_s(parent, direct);                      // dist\1\预制列表
...
if (parentExists)                              // 只要这个目录存在
{
  sprintf_s(out, "%s", direct);                // 就写进标签目录
  EnsureDirForFile(out);
  return;
}
```
`dist\1\预制列表\` 目录一直存在（里面有 `营地任务.txt.kill`），所以**每次保存公会任务列表都会被写进标签目录**，
下次加载就又把 `.kill` 带到标签目录去找 —— 删掉副本只会好一阵，一编辑就复发。

**改法（`轨道执行器.cpp`，47102 → 47107 行）**

`LoadListFrom` 在解析绝对路径**之前**把原始相对路径存一份，只给 `MergeKillFile` 用：

```cpp
  // 【P113s】.kill 必须按「解析成绝对路径之前」的原始路径去找：
  // 列表可能被判给标签目录（差异层），而 .kill 只存在于公共目录，
  // 用绝对路径找就会漏读，界面上秒杀列整列变 0。
  char killPath[maxPath] = {};
  if (path != nullptr)
    strcpy_s(killPath, path);
...
  MergeKillFile(advance, advanceNum, killPath[0] != 0 ? killPath : path);
```

这样 `.kill` 仍然按 `ConfigReadPath` 的「标签优先、公共兜底」规则查找：
标签目录里有就用标签的（保留每标签独立配置的能力），没有就回落公共，不会再错位。

**配套清理**（dist 里删、备份到 `FvmTrack-main\_bak_guild\`）

| 文件 | 大小 |
|---|---|
| `dist\1\预制列表\公会任务.txt` | 7492 B（引用已删除的 `预制轨道\公会任务\`，旧副本） |
| `dist\1\公会任务.txt` | 7415 B（平铺旧副本） |
| `dist\1\公会任务.txt.kill` | 672 B |
| `dist\2\公会任务.txt` | 7134 B（平铺旧副本） |
| `dist\2\公会任务.txt.kill` | 674 B |

清理后 `预制列表\公会任务.txt`(7134 B) 与 `.kill`(672 B) 都只剩公共一份。

**没删的**：`附加程序\文本\公会任务顺序表.txt`(3441 B) —— 虽然生成它的 `MakeGuildSequence` 已被 §5.83 删掉，
但 `:22645 LoadSequence("附加程序\\文本\\公会任务顺序表.txt", guildSequence, guildSequenceSize);` 还在读它，
删了会影响大赛逻辑，保留。

**教训**
- **静默失败最贵**：`MergeKillFile` 读不到 `.kill` 就悄悄 `return`，界面上表现为「全是 0」，
  看起来像「文件没复制」，实际是**找错目录**。凡是「读不到就跳过」的地方，最好至少留一条日志。
- 「路径解析」和「文件存在性判断」用的应该是**同一个基准**。`LoadListFrom` 把 `path` 改成绝对路径给自己用没错，
  但顺手让 `MergeKillFile` 也吃这个绝对路径，就让 `.kill` 失去了「标签优先、公共兜底」的能力。
- 差异层（标签目录）的设计会把「看似公共的文件」悄悄变成两份；
  一旦有「甲文件 + 甲文件.kill」这种成对约定，两个文件必须用同一套查找规则，否则必然错位。

## 5.85 P113t 自定卡槽：公共目录里新截的图读不到

**现象**：在「综合截图工具」里新截一张 `海星_3.png`，执行器 2P 识别不到，仍然用标签目录里 10-09 的旧图。

**根因链**：

1. 综合截图工具在 `main()` 里把工作目录切到 `<exe>\用户参数`，之后用裸目录名 `自定卡槽\海星_3.png` 保存 —— 文件落在**公共**目录 `用户参数\自定卡槽\`。
2. `LoadUserShot()` 合并标签目录与公共目录时按文件名判重：公共目录里存在与标签目录同名的文件就 `continue` 跳过。
3. 于是公共目录那份新图**连内存都没进**，运行时只有标签目录的旧图，而且没有任何日志。

**改法**（`轨道执行器.cpp`）：

- 合并循环（原 `:629-643`）不再判重：标签目录的图追加在前、公共目录的追加在后。识别时按数组顺序逐张比对，天然就是「先试标签目录的，全都对不上再试公共目录的」。
- 粗排序（原 `qsort` + 「排序后按文件名找回来源目录」）换成稳定插入排序，同时搬运 `customList` 和 `srcDir`。理由有二：`qsort` 不稳定会打乱「标签在前、公共在后」的次序；旧写法在同名重复时会让两份都指回标签目录，公共图仍然读不到。
- 精排序（同优先级按 `priority` 选择排序）在相等时不交换，天然稳定，未改。

**自测** `--p113ttest`：建一个标签目录和一个公共目录，各放一张同名 `a_1.png`（内容不同），断言两份都进内存、名字都解析成 `a`、两张图内容不同 —— `ok1=1 ok2=1 ok3=1 ok4=1`。

**教训**：判重不能只看文件名。两处同名文件代表两条不同的来源，丢掉一条等于丢掉一条回退路径。

## 5.86 P138 打卡任务：读「今日挑战」第 1 关并自动进关

**需求**：活动面板「今日挑战」第一条写「SS通关美味岛的深渊岛」，希望自动识别并跳关。
此前全库只有 `轨道执行器.cpp:14153` 的 `ReleaseVerify` 里「勾不再提醒 + 关掉福利打卡弹窗」，
任务体系里根本没有打卡。用户拍板：用**单字模板**（不改 `Picture` 结构体），接入写成「事件-打卡」。

**为什么是单字**：`struct Picture { COLORREF color[20][20]; ... }`（`:13432-13438`）单张模板上限 20×20，
而「深渊岛」三字连排约 36px 宽；`BitmapToColor`（`track.h:940-970`）按位图实际尺寸直接写 `color[y][x]`，
**不校验尺寸**，超宽会越界写坏后面的 `picture[]`。

**做法**：

1. **模板**：`附加程序\图片\界面\(149,383)打卡_深.png`、`(161,383)打卡_渊.png`、`(173,383)打卡_岛.png`，
   各 12×11；坐标是 950×596 客户区坐标 = 截图坐标 − (48,13)。三行追加进 `附加程序\图片目录.txt`（GBK）。
   用户模式不会重建这个目录文件（`MakePictureList` 只在 `developerMode` 下于启动时调用，`:47252-47256`），必须手工加。
2. **识别**：`ReadClockLevel` 只判 `打卡_渊` 一张模板，命中即认定第 1 关是美味-深渊（关卡编号 15）。
   定点找图是 `IsBitmapEqual` 零容差逐像素比对，所以面板位置必须固定（窗口 950×596）。
3. **进关**：`ClockPrepare(task)` 放在 `StartTask` 的 `LoadTrackAndBindGame` 之后、`EnterLevel` 之前
   （`轨道执行器.cpp:33366-33368`）：先点 (924,113) 关面板，再把 `playingAdvance->type/level` 改成 美味(6)/15，
   并补读 1P/2P 轨道（`LoadTrack`）——`LoadTrackAndBindGame` 执行时它还是事件任务，被 `IsNoTrack` 跳过、没载轨。
   之后 `EnterLevel` 自己走 `EnterNormal(task, 0, 15)` 建房，选卡/刷图全是普通关卡的老逻辑；
   `FinishTask` 开头 `ClockRestoreAdvance` 还原类型，否则任务表里那一行会永久变成「美味-深渊」。
   （第一版把进关塞在 `EnterEvent` 分支里再 `return 1` 跳过收尾，局数、选卡、轨道都要自己补，太脆，已废弃。）
4. **面板保护**：读面板期间置 `g_clockBusy`，`ReleaseVerify` 见到就直接 `return`
   —— 不然「关闭福利打卡」那段（`:14153`）会把刚打开的面板当弹窗关掉。
5. **UI**：`event[]` 追加「打卡」（索引 16，`EVENT_CLOCK`），`levelNum[18]` 由 8 改 17，
   否则任务编辑框只建 8 个事件按钮，选不到打卡（跨服 56 关已有 12 行，4 行不会撑破布局）。

**已知限制**：没有主界面「打卡图标」模板，`Clock` 不会去点活动图标开面板；
启动前必须让活动面板处于打开状态，否则报「未找到打卡面板」。第 2 天以后关卡不同，需要按天补模板/映射表。另外进房后要按普通关卡那样打，打卡任务必须像普通任务一样配好 1P/2P 轨道（深渊），空轨道会卡在选卡界面。

**教训**：事件任务一律在 `EnterEvent` 末尾 `FinishTask`。想在事件里「打架」，别在 `EnterEvent` 里硬进——
把改写 `type/level` 提前到 `StartTask`（绑定窗口之后、`EnterLevel` 之前），之后载轨、选卡、刷图、局数判定
全部复用普通关卡的老代码，只在收尾处还原类型。少了任何一环（例如忘了补读轨道）都会在选卡界面卡死。

## 5.87 P138b 打卡任务：四关一份列表、打完回面板盖章领奖、不再勾「不再提醒」

**需求**（用户 2026-11-05）：① 主界面「福利打卡」图标要能自己点开，刷完图回面板领奖；
② 做过任务后「领取」会变蓝，要点；「盖章打卡」也要点（点完变「已打卡」）；③ 没有二次弹窗；
④ 右键打卡行进一个特殊列表，固定四个关卡（神殿 / 深渊 / 芝士城堡 / 玛奇朵港），
每个自己配轨道，运行时识别到哪个就执行哪个；每个任务行各配一份。

**做法**：
1. `ReleaseVerify` 去掉 `noTip = {682,564}` 的点击，只保留检测「福利打卡」+ 点 `(924,113)` 关闭。
   勾上「活动期间不再提醒」后面板再也不弹，打卡任务就回不去领奖，所以这个自动勾选停用。
2. 打卡关卡列表：`OpenClockPreset()`（右键打卡行 1P 轨道格）→ 首次进入时给这一行生成
   `预制列表\打卡关卡N.txt`（取第一个没被占用的编号，路径写回该行 `advancedPath`），
   文件里预置四行：神殿(美味 7)、深渊(美味 15)、芝士城堡(火山 5)、玛奇朵港(火山 10)，
   1P/2P 轨道路径留空由用户右键填。通过 `OpenPresetList(list, 5, nullptr, order)` 切进子列表
   编辑（沿用 `g_subListKind` 那套，返回走 `BackToMainList`）。
3. 运行时 `ClockPrepare()`：点主界面图标 `(539,82)` 开面板 → 用「活动期间不再提醒」复选框模板
   判断面板是否已开（最多 5 秒）→ `ReadClockLevel()` 逐张单字模板匹配（缺模板的条目跳过）→
   点 `(924,113)` 关面板 → `LoadClockTrack()` 从子列表 txt 里取出该关的 1P/2P 轨道路径 →
   改写 `type/level` 后 `LoadTrack`，后面载轨/选卡/刷图全走普通关卡老逻辑。
4. 收尾 `ClockClaim()`（`FinishTask` 第一行，必须在 `ClockRestoreAdvance` 之前）：
   再点图标开面板 → 取色判断按钮是不是蓝的（`GetBValue>230 && GetRValue<180`）→
   蓝就点「盖章打卡」`(892,170)`、再点「领取」`(219,555)`，每步 0.8 秒后重新截图 →
   最后点 `(924,113)` 关面板。日志分别记「已盖章」「已领取挑战奖励」；面板没开就记一条跳过。

**为什么入口图标不做模板**：主界面活动条的礼盒图标带扫光动画，三张截图同一位置 20×20 窗口
逐像素比对最小也有 51 的差（多数上百），零容差定点匹配必失败，所以改固定点点击、
用面板里的复选框模板（静态）判断结果。

**已知限制**：
- 目前只有「深渊岛」的三个单字模板（`(149,383)打卡_深` / `(161,383)打卡_渊` / `(173,383)打卡_岛`），
  另外三关模板待出；没有模板的关卡会被跳过，永远认不出。
- 子列表四行没有硬锁，用户在编辑器里仍可改类型/关卡；改了就不参与匹配，会报「没有这一行」。
- 打卡面板必须能从世界地图主界面点开（战斗中 / 过场里点不到）。

**教训**：`FinishTask` 会先还原 `type/level`，领奖这类还需要按打卡态做的事必须排在还原之前；
按钮状态用取色判断比找图稳（只有蓝/灰两态，且蓝色 RGB 差异极大）。

## 5.88 P139 骏卡日氪：事件任务里直接扣骏卡充 10 元档

**需求**（用户 m01056–m01080）：日氪现在只能充 1 元；另有一批 4399 骏卡，想按「每天每号充 N 次」自动扣卡充值。
卡池、台账、每天只充一轮的开关都要落成文件，界面上能改；充值失败要换卡，网络/结果不明要停手。

**做法**
1. 事件表加第 18 项「骏卡日氪」（`EVENT_JUNKA = 17`），`levelNum[18]` 17 → 18；
   `EnterEvent` 里 `level == EVENT_JUNKA` 时调 `JunkaDailyCharge(task, 0)`，仍由末尾 `FinishTask` 收尾。
2. 三个文件（都在 `附加程序\文本\`）：
   - `骏卡池.txt`：`A = 卡号,卡密,余额 ; 卡号,卡密,余额`（余额单位元，没写按 100）。
   - `骏卡日氪.txt`：`账号|池代码|20261105,10*5,2;20261106,10*3,0`，每段 `日期,单笔*次数,已充`。
   - `全局状态.txt`：`JUNKA_DAILY_RECHARGED=20261106|0`，读到今天已是 `|1` 就一张卡都不碰。
3. `JunkaClaimDailyOnce()`：读到不是今天/不是 1 → 立刻写 `20261106|1` 抢锁，再往下充；
   其它窗口读到 1 只领奖励。**这张锁保证了「同一张卡今天不会被两个窗口各扣一次」**。
4. `JunkaChargeOne()` 挑卡：`余额 <= 0` 或 `余额 < 单笔` 直接跳过（面值 0 的卡不试）；
   同一笔最多换 3 张卡；成功才 `余额 -= 单笔`、`进度 +1` 并立刻落盘；
   退出码 3/4（网络异常 / 结果未确认）立刻停，不写任何文件、不换卡重试。
5. 调 `junka_pay.exe`：`Execute("\"exe\" \"账号|卡号|卡密|金额|1\" --out \"<exe目录>junka_last.json\"", true, true)`，
   退出码取结果，`reason` 从 JSON 里抠出来并做 UTF-8 → GBK 转换（junka 输出是 UTF-8）。
6. 收尾 `ClaimDailyCharge()`：复用原日氪的「每日必充 → 领取 → 关面板」，
   对 `param[task].deck[account]` 里填了卡组的账号各领一次。
7. 右键该任务行的 1P 轨道格 → `EditJunkaConfig()`：模态配置窗，左边卡池（新建/删除）、
   中间该池的卡（增删改，含余额）、右边台账（账号/池/今日金额*次数/已充，可增删改、进度清零）。
   保存时先 `.bak` 再写回两个 txt。

**为什么用全局状态文件而不是内存**：同时开多个窗口跑这个任务时，内存各算各的，
一张卡就被扣第二次；文件锁是唯一跨进程可行的「只充一轮」。
约定 `JUNKA_DAILY_RECHARGED=日期|0/1`：日期不是今天就当 0 并写回，所以跨天自动重置。

**已知限制**
- 区服固定 `1`（junka 第 5 段），不符会得到「区服不符」并按被拒换卡处理。
- 结果未确认（退出码 4）只会报错停下，具体订单要去 4399 后台核对；程序不会自动复核。
- 卡密在命令行里是明文，能被执行器所在机器上的任何进程看到（junka 接口本身如此）。

**教训**：`ConfigWritePath("xxx.json")` 传没有目录的相对名时，`EnsureDirForFile` 会把它当成
目录建出来，后面 junka 写同名文件就静默失败——给外部程序传输出路径要用绝对路径，
并且别用 `ConfigWritePath` 拼。

## 5.89 P139b 骏卡配置窗：加「日期」、缩小卡池区

**需求**（用户 m01455）：卡池占的地方太大；「金额单位」那行提示删掉；台账里没有日期——要能手动指定充哪一天。

**做法**
1. 窗口 880×620 → 820×560：卡池列表 230×400 → 170×280，中间卡列表下移贴紧凑，
   底部「金额单位…」提示整行删除，保存/取消下移到底部居中。
2. 台账区最上面加「日期」输入框（控件 5055），打开时默认 `JunkaToday()` 的今天；
   改完按 EN_KILLFOCUS 生效——8 位才认，不是 8 位就弹提示并还原。
3. 日期不再是隐式的「今天」：`JunkaParseToday`/`JunkaStoreToday` 拆出
   `JunkaParseDate(row, date)` / `JunkaStoreDate(row, date)`，配置窗一律按
   `g_junkaCfgDate` 读写，执行期仍按今天；台账列表每行显示 `日期 金额*次数 进度 x/y`。
4. 保存时写回的是「该日期那一段」，所以可以补昨天的账、也可以预先登记明天的。

**为什么日期要可改**：程序只按今天算「今天充没充」，但用户可能今天补昨天的次数，
或者提前录明天的指标；写死今天会让这两种情况没法做，也会把手滑填错的日期悄悄覆盖掉。
**已知限制**：日期不做合法性校验（只认 8 位数字），填 `20261340` 这种会原样写进台账。

## 5.90 P139c 骏卡配置窗：卡池/日期/金额都改成下拉

**需求**（用户 m01565 + m01569）：「已充」没用；池代码改成卡池下拉；日期改成年月日选择；
金额改成 5/10/15/30/50/100/200/300/500 下拉；「进度清零」不要了——删掉这条重新写一条就行。

**做法**
1. 「已充」输入框和「进度清零」按钮一起删掉。`progress` 仍由程序在执行时累加并写回台账，
   台账列表里照样显示 `进度 1/3`，只是不再让人手改；要重来就删掉该行重新加。
2. 池代码 EDIT → 「卡池」下拉（CBS_DROPDOWNLIST），列出所有池；新建/删除池后同步刷新。
   台账行里的「卡池」也是下拉，选中某行时自动带出它的池。
3. 日期 → 年/月/日 三个下拉（2025–2030 / 01–12 / 01–31），换任一个就重算
   `g_junkaCfgDate` 并按那天刷新台账；`JunkaCfgDaysInMonth` 会按月份把日夹紧（2 月 28/29）。
4. 金额 → 可编辑下拉，预置 5/10/15/30/50/100/200/300/500，默认 10；仍可手打其它值。
5. 更新台账行时不再读「已充」，但**保留该日期原有的进度**（`JunkaParseDate` 先读旧值再写回），
   免得改个次数把今天已充的几次抹掉。

**已知限制**：日期只能选 2025–2030；跨年要改代码里的循环范围。
**修正（用户 m01652 反馈）**：左下「卡池」下拉最初写成 `CBS_DROPDOWNLIST`（只读），导致「新建池」没法输入新代码——已改成 `CBS_DROPDOWN | WS_VSCROLL`（可编辑），选已有池和手打新池代码两种用法都保留。
**补充（用户 m01682）**：列表里允许同一个账号出现多条（方便按天录入），但点「保存」时按账号合并成一行——新增 `JunkaMergeHistory(dst, src, preferDate)`，把重复条目的历史并进第一条：非当前日期的段只补缺，当前编辑日期的段以最后一条为准。

**同时修掉一个老 bug**：`JunkaSaveAccounts` / `JunkaSavePools` / `JunkaWriteState` 用文本模式 `fopen(..., "w")` 配 `fprintf("...
")`，CRT 会把 `
` 再翻译一次，落盘变成 `

`；改成 `"wb"` 二进制写。（`CreateClockListFile` 写的是 `
`，文本模式翻译正好，不用改。）
**再改（用户 m01802）**：台账每一行自己记住日期（`JunkaAccountRow` 新增 `char date[16]`），所以换日期下拉**不再重画列表**——已录入的条目原样显示、不会跟着变。日期下拉的含义收窄为「新增/更新时把这一条记到哪天」；载入文件时每行取自己历史里最后一段的日期显示。保存时先按各行自己的日期落盘（`JunkaStoreDate(row, row.date)`），再按账号合并成一行。
**再改（用户 m01855）**：①「添加」现在也读右侧的金额/次数——填了就直接算这一条的指标（以前只有「更新」吃这两个框，用户填完点添加就只得到一条空记录）；②列表里不再显示「无指标」三个字，没有指标的条目只显示 `账号 | 池 | 日期`。
**再改（用户 m01978）**：配置窗里所有**错误**提示不再弹 `MessageBox`，改成窗口内 5070 那行状态文本（`WM_CTLCOLORSTATIC` 里按 `g_junkaCfgStatusError` 着色：错误 `RGB(200,0,0)`、成功 `RGB(0,110,0)`；每次点按钮先清空）。保存成功也改成绿字并且**不再自动关窗**；「确定删除这个卡池？/确定删除这一行台账？」这类确认框保持原样（不是错误）。顺带解决了自动化测试时 `MessageBox` 挡住消息循环、被 `--junkadlg` 的 WM_CLOSE 打断导致进程退出的问题。
**再改（用户 m02050）**：① 台账列表改成**按日期升序**显示——`JunkaCfgFillAccounts()` 先插排出一份 `g_junkaCfgRowOrder[]`（同一天保持录入顺序），`JunkaCfgSelectedAccount()` 再把列表行号映射回记录下标，否则增删改会错行；② 日期不允许早于今天——年份下拉从今年开始（今年…今年+5），`JunkaCfgReadDate()` 拼出 YYYYMMDD 后和 `JunkaToday()` 比，小于今天就夹回今天；另加 `g_junkaCfgDateBusy` 防止「填下拉 → CBN_SELCHANGE → 再填下拉」递归。
**再改（用户 m02082）**：删除池/删除台账行的确认框全部去掉（点一下就直接删，窗口内绿字提示「已删除…（点保存后写入文件）」）；误删只能靠「取消」不保存来挽回，这是用户明确要求的取舍。
**再改（用户 m02130）**：① 卡池列表缩到 90×150（原来 170×280 太占地方），骏卡列表 180×146、卡号/卡密/余额和三个按钮整体左移；② 台账拆成两个并排的列表框——左边 5003 只显示账号、右边 5004 显示「日期 卡池 金额*次数 进度 x/y」，两边选中用 `LB_SETCURSEL` 互相同步，`JunkaCfgSelectedAccount()` 先读 5003 再退回 5004，排序仍走 `g_junkaCfgRowOrder`；③ 新增 5071「复制账号」、5072「复制这行」，用 `OpenClipboard/GlobalAlloc/SetClipboardData(CF_TEXT)` 写剪贴板（GBK 文本，粘贴到记事本/浏览器中文正常）。

## 5.91 P139d 骏卡配置窗改用鼠标操作：Ctrl+点击复制 / 右键删除 / 双击改名 / 自动保存 / 撤销

**需求（用户 m02191、m02197）**

- 「复制」= 在列表里就地新增一条一模一样的记录，不再写剪贴板。
  - 左列（账号列）Ctrl+点击 → 账号加 `-副本`，日期不变。
  - 右列（条目列）Ctrl+点击 → 账号不变，日期顺延一天。
- 去掉「删除」「复制账号」「复制这行」「保存」四个按钮。
  - 右键任意一行 → 删除。
  - 双击任意一行 → 就地改名（回车提交，ESC 取消）。
  - 每处改动立即写盘，不再需要保存。
- 新增「撤销上一步」，连续可退 10 步。
- 三个列表（卡池 / 骏卡 / 台账）全部生效。

**做法**

1. `JunkaCfgPushUndo()` / `JunkaCfgUndoOnce()`：深拷贝 `junkaPools` 与 `junkaAccounts` 存进 `g_junkaUndo[10]` 环形栈，撤销时整块回填再重填三个列表；撤销本身也写盘。
2. `JunkaCfgCopyPoolAt` / `JunkaCfgCopyCardAt` / `JunkaCfgCopyAccountAt(index, shiftDate)`：统一「压快照 → 改数据 → 刷列表 → 自动保存 → 状态提示」。
   - 账号复制与条目复制的区别只有两处：`shiftDate=false` 时账号加 `-副本`，`true` 时用 `JunkaCfgNextDate()` 把日期 +1 天（跨月/闰年按 `JunkaCfgDaysInMonth` 夹紧）。
3. 右键删除在 `WM_CONTEXTMENU` 里处理：`LB_ITEMFROMPOINT` 取光标下的行（点在空白处则退回当前选中行），再调 `JunkaCfgDeleteXxxAt`。
4. Ctrl+点击用 `GetKeyState(VK_CONTROL) < 0` 判断，挂在 `LBN_SELCHANGE` 分支最前面；命中后直接 `return 0`，不覆盖右侧编辑框。
5. 双击改名用「就地 EDIT + 子类化」：`JunkaCfgBeginRename()` 按 `LB_GETITEMRECT` 把输入框盖在该行上，`JunkaCfgRenameProc` 处理 `WM_KEYDOWN`（回车/ESC）与 `WM_KILLFOCUS`（失焦即提交）。
6. 状态行复用 5070 红/绿文本，所有提示改成「已…并自动保存」或「已删除…（可以点撤销）」。

**为什么要内置快照而不是只靠 .bak**

`JunkaBackup()` 每次写盘都会把上一版复制成 `.bak`，自动保存下它只等于「上一次改动」，右键误删后往往已经被覆盖；而 10 步内存快照不依赖磁盘、撤销立即生效。

**已知限制**

- 撤销栈只在本次窗口内有效，关掉窗口就没了。
- 改名不做唯一性校验：把两个账号改成同一个名字，保存时仍会按账号合并历史。
- 撤销栈存的是全量快照（20 池 × 100 卡 + 200 账号），内存占用可忽略。

**教训**

- `LPSTR` 直接喂给 `SendMessageA(WM_SETTEXT)` 在 32 位程序 + 64 位 PowerShell 之间不会编组，跨进程自动化写不进去；写这类自测要么同位数进程，要么用 UI Automation。

## 5.92 P139e 骏卡配置窗：表内改名、账号/条目分离添加、窗口压矮

**需求**（用户 2026-11-06）：
1. 「双击无法重命名」，随后明确「不要弹出框，直接在表内修改」；
2. 「添加时账号和条目应该分离添加」；
3. 「底下空白太多」。

**做法**
1. 改名改成「行内 EDIT」：`JunkaCfgBeginRename` 用 `LB_GETITEMRECT` 取行矩形、
   `MapWindowPoints` 换算到窗口坐标，把一个 `WS_EX_CLIENTEDGE` 的 EDIT 盖在那一行上，
   `SetWindowLongPtrA(GWLP_WNDPROC)` 子类化处理回车（提交）、ESC（取消）、失焦（提交）。
2. `g_junkaRenameReady` + `PostMessageA(g_junkaCfgWnd, WM_APP + 9, 0, 0)`：EDIT 刚创建时
   会立刻收到一次假的 `WM_KILLFOCUS`，不设这个标志就会自己把自己销毁掉。
3. 添加拆成两个按钮：`5050`「添加账号」只建一条账号行（不读金额/次数）；
   新增 `5090`「添加条目」读账号/卡池/金额/次数并写入当天的指标。
4. 窗口 820×560 → 820×410，状态行挪到 (10,344,440,22)，撤销/取消挪到 y=330。

5. `5090`「添加条目」不再建账号：只给**左边选中的那一行**追加/覆盖「日期下拉那天」的条目
   （账号/卡池由「添加账号」「更新」负责），两件事彻底分开；没选行就红字提示「先在左边选中一个账号」。

6. **台账改成主从两张表**（用户反馈「复制一次条目就变两条」）：左列 5003 只列账号（带「(n 条)」），
   右列 5004 列**选中账号的全部日期条目**；账号不再一行一条日期。
   - `JunkaCfgFillAccounts` 按账号名去重建 `g_junkaCfgAccountRows[]`，`JunkaCfgFillEntries` 用
     `JunkaCountDates` 展开 history 里每一天；`JunkaCfgSelectedAccount` 返回账号代表行，
     `JunkaCfgSelectedEntry` 返回右列行号。
   - 复制账号（Ctrl+点左列 / 旧 5071）= 新账号 `名字-副本`，用 `JunkaMergeHistory` 把同名账号所有日期并过去；
     复制条目（Ctrl+点右列 / 旧 5072）= 同一账号再加一天，日期顺延，那天已有就报错不覆盖。
   - 右键：左列删账号（整组）、右列删某一天（`JunkaRemoveDate`，删到空就删行）。
   - `JunkaCfgAutoSave` 先跑 `JunkaMergeDuplicateAccounts`，把老文件里被拆成多行的同名账号合并回一行。
   - 踩坑：`JunkaMergeHistory(dst, src, nullptr)` 会和 `strcmp` 空指针崩，改成传 `""` 并在函数里判空。

**踩过的坑**
- `LB_GETITEMRECT` 失败返回 FALSE(0)，不是 `LB_ERR`；按 `== LB_ERR` 判断会让 `RECT` 保持脏值，
  输入框被画到窗口外面，看起来像「双击没反应」。
- `LB_GETITEMRECT` 的下标是**列表行号**，不是台账记录下标；两者靠 `g_junkaCfgRowOrder[]` 映射。
- 枚举子窗口时 EDIT 的类名是 `Edit`（不是全大写 `EDIT`），比较要不区分大小写。
- 用 PowerShell 往 32 位程序的子窗口 `WM_SETTEXT` 不生效（跨位数不编组消息），
  改成发 `WM_CHAR` 才验证成功；`EnumChildWindows` 找控件按类名 + `GetDlgCtrlID` 才可靠。

## 5.93 P139f 骏卡配置窗：条目行带卡池、点条目整行回填、立即充值

**需求**（m02755 / m02768）：右列条目要把卡池代号显示回来；点到哪一条，下面账号/卡池/金额/次数/日期都跟着变；
另加「立即充值」按钮，只充值不领取，并把全局标记写成「今天已充值」，让轨道任务那天只走领取。

**做法**

1. `JunkaCfgFillEntries` 行文本改成 `日期  卡池  金额*次数  进度 x/y`（无指标时只显示 `日期  卡池`）。
2. `5004 LBN_SELCHANGE` 里补 `SetDlgItemTextA(5040/5042/5043)`、`JunkaCfgSetPoolCombo(row.pool)`
   （5041 是 `CBS_DROPDOWNLIST`，必须 `CB_FINDSTRINGEXACT` + `CB_SETCURSEL`，`SetDlgItemText` 对只读组合框无效）、
   `JunkaCfgSetDateCombos(date)`（用 `CB_SETCURSEL` 拨三个日期下拉，期间 `g_junkaCfgDateBusy = true` 防止重入刷新）。
3. 新增「立即充值」按钮 5091（`578,228,100,24`）→ `JunkaChargeLedgerNow()`：
   读池读台账 → 逐账号 `while (progress < times)` 调 `JunkaChargeOne` → 成功计数；
   最后无条件 `JunkaWriteState("JUNKA_DAILY_RECHARGED", "今天|1")`，状态栏显示「成功 n 笔 / 失败 m 笔」。
   不调用 `ClaimDailyCharge`，不碰游戏窗口。

**为什么手动充值也要写标记**：自动任务的语义是「今天没人充过才充，否则只领取」；人工充完若不写标记，
下一个窗口还会再充一遍（卡会被重复扣），所以手动充完必须显式置 1。

**限制**：手动充值同步阻塞 UI（网络请求 2–5 秒/笔），中途不能取消；失败不重试，换下一张卡最多 3 张（沿用 `JunkaChargeOne`）。

## 5.94 P139g 每日必充领取：不等待、循环点多个「领取」

**需求**（m02839 / m02858）：充值在另一个板块已经做完，轮到这个任务时界面就是「可领取」，不需要等待和轮询；
但可能有多个「领取」按钮。

**做法**

1. 复制一张不带坐标前缀的模板 `附加程序\图片\界面\日氪领取_全屏.png`（内容与 `(232,436)日氪领取.png` 相同），
   在 `附加程序\图片目录.txt` 里追加一行 → 运行时 `picture[].x/y == -1`，走**全屏找图**，几个位置的按钮都能命中。
2. `ClaimDailyCharge` 重写：开面板 → 等「每日必充」→ 睡 1.5s →
   已有「日氪已领取」就关面板返回；否则 `for (i < 6)`：`FindPictureInMap(全屏模板)` 命中就点 `(x+1, y+2)`、睡 0.8s，
   直到找不到为止；最后关面板，日志记「领取了 N 个奖励」或「没有找到可领取的按钮」。
3. 全程不用 `WaitPictures`（它在超时会 `ReportError` 中断任务），最坏情况只是没领到、记一条日志。
4. 兼容：`GetPictureCode("日氪领取_全屏") < 0` 时自动退回老的定点模板名，老图片目录也能跑。

**为什么不再等**：充值由 `junka_pay.exe` 在游戏外完成，任务执行到领取时已经到账；再叠一层等待只会拖时间并放大超时报错的风险。

**限制**：最多点 6 次（防止某个按钮点不动时死循环）；全屏找 20×20 的图只在「每日必充」面板开着时做，误匹配风险很低。

### 5.94 修订：领取流程按最终形态定稿

`ClaimDailyCharge` 最终就是这四步，不再做「已领取」提前返回：

```
点「每日充值图标」→ 等「每日必充」→ 睡 1.5 秒
  └─ 最多 6 次：全屏找「日氪领取」→ 点 (x+1, y+2) → 睡 0.8 秒 → 再找
关面板 (745,140) → 等「每日必充」消失
```

原因：充值已经由别的板块做完，面板打开就是可领取状态；保留 `WaitPicture("每日必充")` 是为了**确认面板真的开出来**（顺带把截图刷新到面板画面），
但不需要判断「已领取」，因为没领过才会出现「领取」按钮，找不到按钮直接退出循环即可。

日志仍分两种：「领取了 N 个奖励」/「没有找到可领取的按钮」。

## 5.95 修复：执行线程读不到标签目录里的骏卡/打卡配置

**现象**（m02938 日志）：`第1局：[1P]附加程序\文本\骏卡日氪.txt 不存在或者为空`。

**根因**：`g_configDir` 是 `__declspec(thread)`（`:860`），**每个线程一份**；UI 线程按当前标签设好了
（文件实际落在 `<exe目录>\附加程序\文本\骏卡日氪.txt`），但任务执行线程的副本是空的，
`ConfigReadPath` 于是按公共目录解析 → 找不到 → 台账条数 0 → 报「不存在或者为空」。
保存却没问题，因为配置窗跑在 UI 线程。

**做法**：照 `LoadAdvancedSubList`（`:39488`）的先例，在进入任务前用 `ConfigDirScope` 临时切到该列表的标签目录：

- `EnterEvent` 的 `level == EVENT_JUNKA` 分支包一层 `ConfigDirScope scope(list + 1);`
- `StartTask` 里 `ClockPrepare(task)` 同样包一层 `ConfigDirScope scope(GetList(task) + 1);`（打卡的
  `预制列表\打卡关卡N.txt` 有完全一样的问题，只是还没被触发）

**教训**：凡是「UI 线程写、任务线程读」的配置文件，任务线程都必须先 `ConfigDirScope`；否则标签目录的文件永远读不到，
而且报错信息只会说「不存在或者为空」，看不出是路径问题。

### 5.96 P139i 骏卡三件套改存公共目录（不跟个人配置标签走）

**需求**：用户发现任务报 `附加程序\文本\骏卡日氪.txt 不存在或者为空`。根因是 `g_configDir` 为
`__declspec(thread)`（每线程一份）：UI 线程按当前标签目录（如 `1\`）写盘，任务线程那份为空，
`ConfigReadPath` 于是落到公共目录，读不到。

**做法**：
1. 新增 `JunkaPublicPath(rel, out)`：始终拼成 `<exe>\附加程序\文本\<rel>`，完全不看 `g_configDir`。
2. 新增 `JunkaMigrateToPublic(rel)`：公共文件不存在时，先按 `ConfigReadPath` 从当前标签目录复制；
   再兜底扫 `<exe>\*\` 下同相对路径，用 `CompareFileTime` 取最近修改的一份复制过去。老用户数据不丢。
3. 骏卡池 / 骏卡日氪 / 全局状态三个文件的读写全部换成上面两个函数；`.bak` 跟随新路径。
4. 打卡的 `预制列表\打卡关卡N.txt` 仍走标签目录，`ConfigDirScope` 保留。

**为什么**：这三个文件是"整台机器共用一份"的账本（卡池余额、当天是否已充），按标签分会话各写一份，
必然出现「A 标签充过、B 标签又充一遍」的重复扣卡。

**限制**：迁移只在公共文件还不存在时做一次；之后以公共目录为准，`1\` 下的旧文件不再更新，可删。
### 5.97 P139j 打卡单字模板改「定点 + 容忍度」识别，补神殿字模

**触发**：活动换期，今日挑战第 1 条变成「SS通关美味岛的神殿」。`clockLevelInfo[]`（`轨道执行器.cpp:34521`）
里本来就写了 `{ "打卡_神", basicTypeNum + 0, 7, "神殿" }` 这一项，但 `附加程序\图片\界面\` 里从来没放过
`(149,383)打卡_神.png`。`ReadClockLevel()`（`:34557`）第一步就是 `GetPictureCode(name) < 0` 则 `continue`，
于是四关一个都认不出，报「没认出今日挑战第 1 关」。**不是代码没写，是资源缺一张图。**

**坐标复用**：两期文本前缀都是 `1.SS通关美味岛的`，字符 12 px 步进。逐列扫描本期截图
（亮度 <120 定位字模）得到：通 78..87、关 90..99、美 102..111、味 114..123、岛 126..135、的 138..147、
神 150..159、殿 161..171。走 12 px 网格对齐后，「神」和「深」落在同一格 `(149,383)`，
所以新模板直接按 `深` 的坐标裁 12×11。

**为什么必须 12×11**：`struct Picture`（`:13435`）里是 `COLORREF color[20][20]`，而 `BitmapToColor()`
（`track.h:940`）用 GDI+ 读图时既不校验尺寸也不检查 `LockBits` 失败。裁超过 20×20 会越界写坏 `picture[]`，
裁小了 `IsBitmapEqual` 的循环上界又对不上。12×11 是既有三张打卡模板的尺寸，保持一致。

**容忍度从哪来**：`track.h:1277` 的 `IsBitmapEqual_Tolerance()` 一直躺着没人调用——判据是
`counter > tolerance` 才算不等（`counter` 是逐像素不同的个数），命中后还会把实际差值记进全局 `maxTolerance`。
新增 `FindPictureInMapTolerance()`（`:13607`，紧跟 `GetPictureCode()` 之后）：

```cpp
int FindPictureInMapTolerance(int task, const char *pictureName, int tolerance, int *px = nullptr, int *py = nullptr)
```

只支持带 `(x,y)` 前缀的定点模板（不做全图搜索），模板缺失返回 0 而不是报错。
`ReadClockLevel()` 改调它，`clockTextTolerance = 15`（`:34530`）。

**为什么是 15**：12×11 = 132 个像素，15 约 11%。实测「神」模板摆在自己位置差 **0** 个像素，
摆到相邻的「殿」位置差 **128**、摆到「的」位置差 **119**；而「深」模板摆到「神」的位置差 123。
也就是说 15 离「同字」的 0 和「异字」的 119 都有巨大余量，纯粹的保险丝，只用来吸收活动换期时的
重绘差异与抗锯齿抖动。定点找图不搜索，不存在滑窗误命中，所以不需要更复杂的相似率方案。

**自测**：`轨道执行器.exe --pictest` 原本只探 5 项，扩到 9 项（补四张打卡模板），并在收尾处加了一段
现场复核——对每张打卡模板打印 `picture[code]` 的 name/size/x/y，再现场 `BitmapToColor` 重读一次尺寸。
四行结果：

```
clock 打卡_神 code=15 name=打卡_神 size=12x11 at 149,383 live=12x11
clock 打卡_深 code=13 name=打卡_深 size=12x11 at 149,383 live=12x11
clock 打卡_渊 code=21 name=打卡_渊 size=12x11 at 161,383 live=12x11
clock 打卡_岛 code=25 name=打卡_岛 size=12x11 at 173,383 live=12x11
```

**副作用与限制**：
1. `图片目录.txt` 在开发者模式下会被 `MakePictureList()`（`:13447`）按目录枚举**整份重写**，手工往里插行
   只对用户模式有意义；开发者模式启动一次就自动补上 `(149,383)打卡_神.png`。
2. 15 像素的容忍度只能吸收重绘与抗锯齿。若哪天活动面板整体换皮、文字位置变化，仍然要重新裁字模，
   这次改动救不了。
3. 自测里暴露一个**改动前就存在**的小异常：`pictureNum = 253`，但 `图片目录.txt` 有 267 有效行、目录里
   266~267 个 png，且 `last=` 打印为空。与本次改动无关，未修，留待后续单独排查。

### 5.98 P139k 事件任务里 7 个没实现的按钮不再显示

**触发**：用户反馈「选择关卡」窗口在「事件」类型下多出一堆从来没做过的功能——情报岛、加好友、交易场等，
选了没有任何反应。截图里是 5 列 4 行、共 18 个按钮。

**根因链**：
1. 按钮数量来自 `levelNum[basicTypeNum + islandTypeNum] = 18`（`轨道执行器.cpp:161`），
   `LevelProc()` → `CreateLevelButton()`（`:7686`）照 `event[]`（`:135`）**整份画出来**，不做能力检查。
2. 执行入口只有 `EnterEvent(int task, int level)`（`:31459`），全库仅 `StartTask` 调一次。
   if/else 链只覆盖 level 0~7、15（检查）、17（骏卡日氪）；16 打卡由 `ClockPrepare()` 在 `StartTask` 里
   改写任务类型接管，不经过 `EnterEvent`。
3. **8~14 一个分支都没有**：寄物品、寄卡片、兑换、情报岛、交易场、加好友、镶嵌。
   配套的 `ViewInfo()` `:31313`、`ViewMarket()` `:31337`、`AddFriend()` `:31355`、`EmbedJewel()` `:31388`、
   `Convert(task, account)` `:30352` 全是只有定义、零调用点；`IsMailProp`/`IsMailCard`/`IsTrade`
   只被界面用来画轨道路径，不执行任务。
4. 这是原版就有的坑：`docs/_backup_p12.cpp:124` 是同一个 `event[]`、同样顺序，同样只画不接。

**为什么保留而不删**：这些是原版留下的占位。删 `event[]` 元素会让后面所有 level 下标整体前移，
老配置里存的「检查=15 / 打卡=16 / 骏卡日氪=17」全部错位。所以选择「保留名字与下标，只是不画」。

**做法**：
1. `:140` 新增 `eventLevelShown[]`（18 项，8~14 为 `false`）与 `eventLevelShownNum`，紧跟在 `event[]` 之后，
   注释写明「下标必须与 event[] 一一对应，不许增删重排」。
2. `CreateLevelButton()` `:7686` 里，事件类型下遇到 `false` 项 `continue`；行列号改用独立计数器 `shown`，
   隐藏项不占格位，后面的按钮自动补位（紧凑重排，不是留空洞）。
3. 第三个循环（给已创建按钮套样式）条件加 `hButton[level] &&` 判空——隐藏项根本没建窗口，不判空会拿空句柄取样式。

**效果**：4 行 18 个 → 3 行 11 个：
签到 / 施肥 / 清包 / 送花 / 双倍卡、买魔塔 / 发任务 / 日氪 / 检查 / 打卡、骏卡日氪。

**验证**：静态模拟——临时脚本从源码正则取 `event[]` 与 `eventLevelShown[]`，按 `shown` 复算行列，
输出与上面 11 项逐一吻合。实机截图没做成：`轨道执行器.exe` 在本机 `subprocess.Popen` 起来就
`0xC0000005`（3221225477），拿 P139j 已打好的旧 exe 试也一样崩——是启动环境问题，不是这次改动引入的。

**教训**：加事件要成对——`event[]` 加名字、`levelNum` 加数量、`EnterEvent` 加分支，三处缺一处，
界面上就是一个点了没反应的哑按钮。反过来，不确定要不要做的功能，先别往 `event[]` 里塞名字。

### 5.99 P139l 打卡关卡的子列表只认自己生成的文件名

**触发**：用户右键打卡任务行最左边的 1P 轨道格，弹出的是 `1\跨服.txt` 的内容，不是「打卡关卡」列表。

**根因链**：

1. `1\1-主程序.txt` 里这一行是
   `0 18 16 1 2 2 0 0 1 0 255 415 0 2063 0 0 -1 - 9999 0 跨服.txt B20:00 - - 2`：
   type=18（事件）、level=16（打卡）都对，但第 21 字段 `advancedPath` 是 `跨服.txt`，
   第 19 字段 `advancedLoopCount=9999`、第 22 字段 `advancedTimeRange=B20:00` 也都是高级列表的值。
2. `advancedPath` 有两个主人：高级列表任务（type=20）用它存子列表，打卡任务（P138b）复用它存
   `预制列表\打卡关卡N.txt`。这一行原先被当高级列表设过，后来改成打卡任务时 `LevelProc()`
   只 `memset(advance.track, 0, ...)`，**没清高级列表那几个字段**，脏值就这么留下来了。
3. `OpenClockPreset()` 的判据是 `if (adv.advancedPath[0] == 0)`——「非空 = 已经配过」，于是跳过分配，
   直接 `OpenPresetList(list, 5, nullptr, order)`；里面 `rel = plot[list].advance[clockOrder].advancedPath`
   拿到 `跨服.txt`，`ConfigReadPath` 在 `1\跨服.txt` 找到那个 335 字节的**轨道文件**，
   `LoadList` 就把它当列表读进去了。

**为什么不从源头清**：在 `LevelProc()` 里切换任务类型时顺手清高级列表字段更彻底，但那是所有任务类型
共用的分支，一动就牵连全部类型的新建与切换。这次选择在识别侧兜底：打卡只认自己的文件名，脏值当空重建。

**做法**：

1. 新增 `bool IsClockListPath(const char *path)`（`:34551`，紧跟 `IsClockTask` 之后）：
   `static const char prefix[] = "预制列表\\打卡关卡";`
   `return path != nullptr && strncmp(path, prefix, sizeof(prefix) - 1) == 0;`
   中文字面量由 MSVC 按执行字符集转成 GBK 字节，与磁盘上的 GBK 路径可比。
2. `OpenClockPreset()`（`:39926`）判据换成 `if (!IsClockListPath(adv.advancedPath))`，脏值走分配分支，
   结尾的 `strcpy_s(adv.advancedPath, rel)` 顺带把残留值覆盖成 `预制列表\打卡关卡N.txt`。
3. `LoadClockTrack()`（`:34589`）的 `if (rel[0] == 0)` 换成 `if (!IsClockListPath(rel))`——
   执行任务时同样不认脏路径，报「打卡未配置」而不是乱读一个文件。
4. `OpenPresetList(kind=5)`（`:39812`）加兜底：路径不对就 `PopMessage` 提示
   「这一行的打卡关卡列表路径不对（可能残留了高级列表的设置），请重新右键 1P 轨道格。」并 return，
   不让 `LoadList` 去读轨道文件。

**验证**：`_verify_p139l.py` 复刻 `IsClockListPath` 六个用例（两个 `打卡关卡N.txt` 判真，
`跨服.txt` / `预制列表\公会任务.txt` / 空串 / `B20:00` 判假），并按 `LoadList` 的 25 字段规则回读
`CreateClockListFile` 的输出，四关 (18,7)(18,15)(19,5)(19,10) 齐全、字段数与写入一致。
`python docs/_rebuild.py` exit 0、`build ok`，源码 51,139 → 51,153 行。

**教训**：一个字段被两种任务复用，就是脏值的温床。以后 `Advance` 加复用字段，要么切换类型时清干净，
要么每个使用方都自带格式校验——最好是两头都做。

### 5.100 P139m 打卡面板认不出：复选框被勾了、健康弹框挡着

**触发**：打卡任务日志报 `[1P] 打不开福利打卡面板，请确认`，可游戏里的活动面板明明就开着。

**根因一（判据认死）**：`OpenClockPanel()` 判「面板已开」只认 `(672,556)福利打卡.png`。
这张 20×20 的模板其实是面板底部「活动期间不再提醒」**复选框的未勾选状态**——用户一旦勾上
（勾变成绿色对勾），逐像素比对必然失败。P138b 当初特意不帮用户勾这个框，可用户自己勾了，判据就废了。
又因为 `OpenClockPanel()` 返回 false，`ClockPrepare()` 直接报「打不开面板」，连面板里的关卡都没去读。

**根因二（弹框挡路）**：1P 窗口上挂着一个「系统提示」健康弹框（抵制不良游戏、拒绝盗版游戏那一整套），
它是**模态**的，点在它外面的福利打卡图标一律无效。而负责关这类弹框的 `ReleaseVerify()`
只在 `UpdateMap()` 的 `if (IsAdvance(task))` 分支里被调用（`轨道执行器.cpp:14356`），
打卡任务是事件任务、不是高级列表任务，**根本走不到**那条分支。

**做法**：

1. `OpenClockPanel()`（`:34579`）的判据改成两个任一成立：
   `FindPictureInMap(task, "福利打卡")`（未勾选时仍然有效）或者 `ReadClockLevel(task, account) >= 0`
   （勾没勾都能读出今日挑战第 1 关，字模本身还有 `clockTextTolerance = 15` 的容忍度）。
   命中就先返回，不再点图标，免得点到卡片上的按钮。
2. `ClockPrepare()`（`:34648`）在 `g_clockBusy = true` **之前**先调一次 `ReleaseVerify(task, account)`，
   把挡在主界面上的健康提示 / 精彩活动 / 假期特惠清掉。
3. 为让 `ReleaseVerify` 能编译在前面，把 `ReadClockLevel()`（`:34564`）挪到了 `OpenClockPanel()` 之前。

**为什么不直接重裁模板**：本来想裁一条「今日挑战」标签（实测 92×36，在三张不同时刻的截图里
0 像素差异、非常稳）当判据，但 `struct Picture` 的 `COLORREF color[20][20]`（`:13449`）只放得下
20×20，超过就**越界写内存**。宁可复用现成的字模判据，也不动公共结构。

**验证**：`python docs/_rebuild.py` exit 0、`build ok`，源码 51,153 → 51,163 行。
实测取证：2P 窗口（hwnd 3480096）面板开着，`(672,556)福利打卡.png` 在该处差 213/400 像素
（模板是空框、画面是绿勾）；1P 窗口（hwnd 1185438）上确实挂着一个「系统提示」模态框，
`(452,201)健康提示.png` 在该处 0/400 匹配，但 `ReleaseVerify` 走不到。

**教训**：拿「复选框未勾选」当界面标志，等于把检测能力绑在用户的点击习惯上。要判断「某个界面开着」，
得挑那个界面上**与用户操作无关**的固定元素。


### 5.101 P139n 打卡改成「识别行 + 临时子任务」，不再改写任务行

**触发**：跑一次打卡后，列表里那一行从「事件 打卡」变成了「美味 神殿」——类型列变成「美味」、
关卡列变成「神殿」，关卡状态「打卡未识别」，任务进度「1/1（已中断）」，1P 还跑到了跨服远征界面。

**根因**：`ClockPrepare()` 认出关卡后，直接写 `adv.type` / `adv.level`，把持久数组
`plot[list].advance[]` 里那一行**原地改成普通关卡任务**，等 `FinishTask()` 里调
`ClockRestoreAdvance()` 再改回来。问题在于 `ExitTask()`（`:11908`）才是统一出口，
它里面没有还原动作——进关失败、超时、手动停止，任何一条异常路径都会把那一行永久写坏，
`SaveList()` 再一落盘就改不回来了。这次是 `EnterLevel` 的 `inviteType == 2` 分支
（换区建房再回本区邀请）卡住，直接坐实了这个洞。

**做法**（照公会/大赛早就有的「识别行 + 临时子任务」，`InsertTower` 是范本）：

1. 新增 `const int CLOCK = 6;`（`:64`），避开 `ReturnMission()` 清理的 missionStyle 1~5。
2. `ClockPrepare()`（`:34654`）只做识别：`clockLevelIndex[task] = -1;` 起步，对 1P/2P
   **各**走一遍 `ReleaseVerify` → `OpenClockPanel` → `ReadClockLevel` → 必关面板，
   结果记进 `clockLevelIndex[]`（`:24039`）。**任务行一个字段都不碰。**
3. 两边都得认出来、且认出的关卡必须相同才继续；任一失败或两边不一致就记日志、这条打卡任务
   直接算跑完，主循环照常往下（`FinishTask(task, true)` 静默结束，不弹「普通任务N完成」）。
4. 主循环 `StartListCore`（`:40489`）在 `IsMission` 分派前加打卡分支：识别行跑完调
   `InsertClock()`（`:37818`）往它后面插一条临时子任务（`missionStyle = CLOCK`），
   卡组/局数/双人轨道由新拆的 `LoadClockConfig()`（`:34593`）从 `预制列表\打卡关卡N.txt` 读。
5. `ClockClaim()`（`:34730`）判据从 `clockBackupValid` 改成 `playingAdvance->missionStyle == CLOCK`。
6. `StopAdvance()`（`:36915`）在 `SaveList()` **之前**调 `RemoveClockTempRows()`（`:36299`）
   把带 CLOCK 标记的行全删掉——和 P128 处理高级列表临时行同一个道理，不删会被当成用户自己的任务
   写进列表文件。

**顺手修的两处**：`FinishTask()` 加 `quiet` 参数；`StartTask` 里 `ClockPrepare(task);` 的返回值
以前被丢掉，现在包进打卡分支里，识别失败就当场收尾，不会带着半截状态继续跑。
旧机制 `clockBackupValid/clockBackupType/clockBackupLevel` 与 `ClockRestoreAdvance()` 已整体删除。

**验证**：`python docs/_rebuild.py` exit 0、`build ok`，源码 51,163 → 51,260 行。
`_verify_p139n.py` 静态检查 20 项全通过（用「函数签名 + 换行 + 左花括号」精确匹配函数体，
避开前向声明）。另外把被写坏的 `dist/FvmTrack-v6.7.2-x64/1/1-主程序.txt` 第 80 行从
`1\t6\t7\t...` 改回 `0\t18\t16\t...预制列表\打卡关卡1.txt...`。

**教训**：需要「临时改变某个任务的行为」时，不要改那行任务本身再指望事后还原——
只要出口不止一条，还原就一定会漏。往列表里插一条带标记的临时行、收尾时整批删掉，
才是能兜住所有出口的写法。

### 5.102 P139o 打卡图标改用「区域找图」，不再写死固定坐标

**现象**：打卡任务跑起来后，1P 点开的是「龙渊陈厄」活动界面，不是福利打卡面板。

**根因**：`clockEntry = { 539, 82 }` 是 P138b 时按当时的顶部活动条定的死坐标。活动条上的图标会随活动增减整体横向漂移 —— 实测现在「福利打卡」在 484 附近，539 已经落到隔壁「龙渊陈厄」头上。而且这块图标有扫光动画，逐像素全等比不了（跨帧实测差 9/400 像素），P138b 当初正是因为这个才退而求其次用死坐标。

**做法**：
1. 裁 20×20 图标特征块 `附加程序\图片\界面\福利打卡图标.png`（文件名不带 `(x,y)` 前缀 → `LoadPicture()` 把 `x/y` 置 -1，走找图模式），取礼盒蝴蝶结＋盒身那一块，全图唯一。
2. 新增 `FindPictureInMapAreaTolerance(task, pictureName, tolerance, x0, y0, x1, y1, px, py)`：矩形范围内滑动模板、按 `IsBitmapEqual_Tolerance` 比较，第一个命中即返回；`x1 <= 0 || y1 <= 0` 时退化成全屏。
3. `OpenClockPanel()` 点击前先在 `clockIconArea = { 330, 40, 900, 130 }` 里认图标，命中就点 `(iconX + 10, iconY + 10)`（模板中心）；认不出才退回 `clockEntry`（顺手改成 484, 82）兜底。
4. 容忍度 `clockIconTolerance = 60`（60/400 像素）：扫光动画跨帧差异实测 9，相邻图标差异远大于 60。

**验证**：
- `_rebuild.py` exit 0、`build ok`，源码 51,260 → 51,303 行。
- `--pictest`：`福利打卡图标 -> 234 (20x20 at -1,-1)`，四张打卡字模仍 12×11。
- 离线复刻同一套搜索逻辑：现网截图唯一命中 (474,64) 差 0；更早的 `shot_p1.png` 唯一命中 (469,67) 差 9；面板开着时 0 命中（面板挡住活动条）。

**限制**：图标一旦整体换皮（不是挪位置而是换图案），特征块失效 → 退回 484,82 兜底坐标，届时需要重新裁一张。

### 5.103 P139p 打卡子任务被「同步」房主带偏，两个号各建一个房（2026-11-06）

**触发**：打卡任务跑到进关那一步，1P 和 2P 同时各自建了一个房，互相看不见。用户最初描述是「两个号同时创建房间了，应该改为正常逻辑，1p创房间2p进」。

**排查过程**：先按「扫描匹配后立马建房」的猜测逐层看代码——`EnterLevel()` 里 type=6（岛屿类）落 `inviteType = 2` 分支、`EnterNormal()` 只用 `work[task].host`、`CreatePasswordRoom()` 只操作传进来的那一个 account，整条链路上没有任何「两个号一起建房」的写法。又核对了 `1-主程序.txt` 第 80 行，`host` 字段是 0，怎么看都不像同步任务。最后是加临时日志（`DumpClockDebugText()` 写 `用户参数\文本\打卡调试.txt`，5 个 tag：`ClockPrepare`/`InsertClock`/`EnterLevel`/`EnterNormal`/`CreatePasswordRoom`）跑了一次才抓到：

```
[05:15:26][InsertClock] task=5 account=0 插子任务 type=6 level=7 dual=0 rawHost=2 host=0 deck=11 hWnd0=...4120EA hWnd1=...251616
[05:15:28][EnterLevel] task=5 account=0 分派 type=6 level=7 inviteType=2 host=0 dual=0
[05:15:30][CreatePasswordRoom] task=5 account=0 建房 host=0 involved=11 playingStyle=6
```

**根因**：`rawHost=2`。打卡识别行在界面上被设成了「同步」，内存里 `plot[list].advance[order].host == 2`；`InsertClock()` 原样照抄，子任务就成了同步任务。`IsDual1P()`/`IsDual2P()`（按 task 号奇偶拆分，`轨道执行器.cpp:6192`/`:6197`）把一轮任务拆成两个号各自进关、各自建房。

**为什么从配置文件查不出来**：`SaveListTo()` 对「非战斗任务」把房主字段强制写 0 存盘（`轨道执行器.cpp:25719-25722`），所以磁盘上打卡行第 7 字段永远是 0。内存与磁盘在这里是**不一致**的，只看文件会得出「不是同步」的错误结论——第一次排查就栽在这里。

**做法**（`轨道执行器.cpp` `InsertClock()` `:37868-37875`，5 行）：

```cpp
/*【P139p】打卡是「1P 建房、2P 进房」的双人任务。识别行要是被设成同步（host = 2），
  子任务照抄就会变成两个号各建一个房、互相看不见；这里把同步折算成 1P 当房主。
  1P 没绑游戏而 2P 在时，才退一步让 2P 建房。*/
int host = plot[list].advance[clockOrder].host;
if (host == 2)
  host = 0;
if (host == 0 && work[task].hWnd[0] == nullptr && work[task].hWnd[1] != nullptr)
  host = 1;
```

**验证**：日志里 `CreatePasswordRoom` 只剩 `task=5 account=0` 一次（account 全是 0），用户复测确认「这次正常了，不分别创建房间了」。确认后把日志代码整段撤除，源码从 51,380 行回到 51,310 行重新编译（`_rebuild.py` exit 0、`build ok`），并删掉 `dist\FvmTrack-v6.7.2-x64\用户参数\文本\打卡调试.txt`。

**副作用**：`host == 2` 一律折算成 0，等于「打卡任务不支持真同步」——这是有意的，打卡本来就是 1P 建房、2P 通过邀请进房。真要两个号都当房主，得先在界面上取消同步。

**教训**：`SaveListTo()` 会对非战斗任务改写房主字段，凡是「内存里读、磁盘上查」的任务属性都不能靠看配置文件推断，要么打日志，要么直接读内存。

### 5.104 P139q 活动条被翻页后，打卡找不到「福利打卡」图标（2026-11-06）

**触发**：先跑大富翁，再跑打卡，打卡报「打不开福利打卡面板」。用户最初以为跟跨服有关，核对后确认无关——是活动条被翻页了。

**根因**：`ClickActivity(int task, int account, char *name, bool onlyOne = true)`（`轨道执行器.cpp:22224`）的实现是：

```cpp
int switchActivityX = 787, switchActivityY = 35; // 切换活动
while (!TryWaitPicture(APPEAR, task, account, name, 500, &x, &y))
{
  counter++;
  if (counter > 5) { if (onlyOne) WaitPicture(APPEAR, ...); else return false; }
  Click(task, account, switchActivityX, switchActivityY); // 点一下箭头
  CheckSleep(task, 500);
}
Click(task, account, x + 5, y + 5);
```

也就是说：**500ms 没在活动条上看到目标图标，就点一下右箭头 (787,35) 把活动条翻一页**，最多翻 5 次。`Monopoly()`（`:26214`）调它时传的是 `onlyOne = false`，翻满 5 次直接 `return false` 走人。活动条被翻到别的页之后**函数返回前不会翻回原位**，而 `OpenClockPanel()` 只在 (330,40)-(900,130) 里找一次「福利打卡图标」、自己不翻页——于是必然找不到。

`Monopoly()` 里另外两处 `WaitPicture(APPEAR/DISAPPEAR, ..., "大富翁")` 用的还是定点模板 `(893,53)大富翁.png`，活动条一翻页这个位置就不是大富翁了，两句话基本等于空等超时——这让「大富翁跑完状态乱」的现象更明显。

**做法**（`OpenClockPanel()` `:34613`，新增常量 `clockSwitchActivity`）：

1. 新增 `const POINT clockSwitchActivity = { 787, 35 };`，与 `ClickActivity()` 里的 `switchActivity` 坐标保持一致，紧跟 `clockIconArea` 之后。
2. 点图标之前先翻页找，最多 5 轮：`FindPictureInMapAreaTolerance()` 找到就点它的中心并跳出；没找到就 `Click(clockSwitchActivity)`，`CheckSleep(500)` 后 `ForcedUpdateMapOnce()` 刷新再找。第 5 轮只找不翻，避免白点。
3. 翻遍 5 页仍然没有，退回 `clockEntry = {484,82}` 兜底点一次——与改动前行为一致，不会因为找不到就完全不动。

**验证**：`C:/Users/yahxg/AppData/Local/Temp/_verify_p139q.py` 14 项全过——`clockSwitchActivity` 存在且是 787,35、循环 5 次、循环内先找后翻、最后一页不翻、翻页后 `CheckSleep` + `ForcedUpdateMapOnce`、兜底 `clockEntry` 还在、最终只点一次、判定顺序未变（先 `ReadClockLevel` 再循环）、`ClickActivity()` 里的 787,35 未被改动。`_rebuild.py` exit 0、`build ok`，源码 51,310 → 51,326 行。

**为什么不动 `ClickActivity()`**：它被悬赏、塔罗寻宝、法老宝藏、月卡、龙渊除厄、每日充值、假期特惠等十几个功能共用。在里面加「翻页后翻回原页」会改变所有这些功能的时序（它们有的正是靠翻页状态接着翻下一项），风险远大于收益。代价是活动条翻页状态会残留，所以每个「自己找活动图标」的功能都得能自己翻页——这条以后新增活动功能时要照做。

**没做的**：`Monopoly()` 里那两处定点 `WaitPicture("大富翁")` 没换成找图（用户只批了 A）。它现在的表现是翻页后等超时，不影响功能正确性，只是慢。

**教训**：`ClickActivity()` 是有副作用的「找图 + 点开」封装，调用方拿到 false 时**活动条已经不是原来的样子了**。凡是要复用它的翻页行为，就得自己承担状态残留的后果。

### 5.105 P139q 复盘：`--pictest` 与加载线程并发，`福利打卡图标 -> MISSING` 是自测假象

- **现象**：P139q 打完后跑 `轨道执行器.exe --pictest`，日志写 `pictureNum=265`、`福利打卡图标 -> MISSING`，看起来 P139o/P139q 依赖的模板根本没加载到。
- **排除**：清单 `附加程序\图片目录.txt` 268 行、目录 268 个 png，两边一致；`track.h` 的 `fgets()` 模板里 `IsUtf8()` 对这批 GBK 文件名全部判 ANSI（状态机在首字节就失败），不会误转；`maxPictureNum=500` 也不会溢出。
- **真相**：`--pictest` 在主线程手动 `LoadPicture()`，而 `LoadAndUpdate()` 里 `CreateThread(..., LoadImageAndText, ...)` 起的加载线程这段时间也在跑 `LoadPicture()`。两边同时执行 `pictureNum = 0`（`轨道执行器.cpp:13519`）和 `pictureNum++`（`:13513`），把 `picture[]` 写成互相覆盖的交错状态：`pictureNum` 每次跑都不一样（254 / 265 / 279），`Picture::width/height` 张冠李戴（`打卡_深 20x20`、`日氪领取_档位 0x0`），`name` 出现空串。并发下 `GetPictureCode("福利打卡图标")` 自然找不到。
- **修法**：`--pictest` 分支里先 `Sleep(6000)` 等加载线程跑完，再重新 `LoadPicture()`。
- **验证**：`pictureNum=268`、`last=龙渊除厄图标`、四张打卡字模全部 `12x11`、`福利打卡图标 -> 259 (20x20 at -1,-1)`，`clock 打卡_神/深/渊/岛` 现场复核 `live=12x11` 全对。
- **教训**：自测日志里的 `MISSING` 和尺寸错乱，先怀疑自测本身的并发与共享状态，不要顺着假象去改业务代码。模板本身一直是好的。

### 5.106 P139r 骏卡充值单独做成 exe：抽公共模块，原版窗口一行不改

**需求**：「骏卡日氪的充值模块单独做成可执行文件」。

**为什么不是「写个新界面」**：骏卡配置窗本来就是纯 Win32 控件（`EditJunkaConfig()` 里一串 `CreateWindowExA`），调度层也不碰游戏窗口。真正的障碍是它俩都长在 `轨道执行器.cpp` 这个 5 万行的文件里，并且顺手用了执行器的 `g_configRoot`、`ConfigReadPath()`、`Execute()`。所以问题不是「界面怎么写」，而是「怎么把它从执行器里切出来」。

**切法**（先问用户要「走什么路子」，用户选 A：抽公共模块 + 新建第 5 个工程，两边互不影响）：

1. `轨道执行器\junka_charge.h` / `.cpp` —— 调度层。把原 `轨道执行器.cpp:26465-27219` 那 755 行整体搬过来，只做符号改名：
   `ConfigReadPath(` → `JunkaReadPath(`、`ConfigExists(` → `JunkaExists(`、`EnsureConfigRoot()` → `JunkaEnsureRoot()`、`IsAbsolutePath(` → `JunkaIsAbsolutePath(`、`EnsureDirForFile(` → `JunkaEnsureDirForFile(`、`g_configRoot` → `g_junkaRoot`、`Execute(` → `JunkaExecute(`、`maxPath` → `junkaMaxPath`。
   平台层自己实现：`JunkaRoot()` 用 `GetModuleFileNameA` 取 exe 目录，`JunkaExecute()` 用 `CreateProcessA` + `WaitForSingleObject` + `GetExitCodeProcess`，`JunkaEnsureDirForFile()` 用 `_mkdir` 逐级建。
   **绝不能 include `track.h`**：它第 20 行 `#include <graphics.h>`，等于逼着独立程序也链 EasyX。
2. `轨道执行器\junka_config.h` / `.cpp` —— 配置窗。`EditJunkaConfig(HWND)` 加它那几十个辅助函数**原样搬**，控件 ID（5001/5002/5003/5004/5020~5023/5030/5031/5040~5043/5050/5051/5056~5058/5061/5070/5080/5090/5091）、坐标、文案、撤销快照、重命名交互一个字没改。只把 `g_junkaCfgWnd`、`g_junkaCfgAutoClose` 用 `extern` 暴露给执行器的自测分支。
3. `骏卡充值\main.cpp` 就一句 `EditJunkaConfig(nullptr);`。`骏卡充值.vcxproj` 作为第 5 个工程进 `轨道编辑器.sln`（只出 Debug/Release x64，不碰 EasyX 的 `IncludePath`/`LibraryPath`）。
4. 执行器这边删掉那两段，改成两个 `#include`。源码 51,330 → **49,205 行**。

**数据不变**：三个文件仍在 `<exe>\附加程序\文本\`（`骏卡池.txt` / `骏卡日氪.txt` / `全局状态.txt`），两个 exe 读同一份。`JunkaPublicPath()` 用 exe 目录拼路径，所以只要两个 exe 放在同一层就共享；`JunkaMigrateToPublic()` 保留（老数据在标签目录里时会拷过来一次）。

**留下的东西**：`ClaimDailyCharge(task, account)`（点「每日充值图标」领 `日氪领取`/`日氪领取_档位` 再关面板）要游戏窗口，留在执行器里；`JunkaDailyCharge(task, 0)` 也留在执行器，它只是「先调调度层扣卡、再调 ClaimDailyCharge 领奖」。

**验证**：
- `python docs/_rebuild.py` exit 0 `build ok`，执行器 49,205 行。
- `MSBuild 骏卡充值.vcxproj -p:Configuration=Release -p:Platform=x64` exit 0，**零警告**。
- 把 `骏卡充值.exe` 放进 `dist\FvmTrack-v6.7.2-x64\` 启动：窗口 820×410，卡池 A、该池骏卡 2609251542618532 余额 3、台账 3 个账号（wanqi19up 6 条 / yahxxg 7 条 / 3385925307 6 条）、右边条目「20261106 A 10*1 进度 1/1」等，和原版窗口截图逐项一致。

**踩的坑**：
1. **独立程序必须和执行器同层**。先在 `骏卡充值\x64\Release\` 里直接跑，界面全空——`JunkaRoot()` 是 exe 目录，那里没有 `附加程序\文本`。挪到 dist 根目录立刻正常。这个坑值一条：任何「资源按 exe 目录找」的独立 exe，都要和主程序放一起。
2. **双 BOM**。生成脚本里既在字符串开头写了 `'\ufeff'`、又用 `encoding="utf-8-sig"` 写，结果写出两个 BOM，整个 `junka_charge.cpp` 报一片 C2027/未定义类型。只留一个。
3. **抽段的起始行要跳过常量与结构体定义**。从 `26465` 整段搬会把 `maxJunkaPools`、`JunkaPool` 等再定义一遍（C2374/C2011），改成只取「注释块 + 全局数组 + 函数」三段。
4. **`JunkaExecute` 必须保留三参签名** `(cmd, hide, wait)`，否则原调用 `Execute(command, true, true)` 编译不过。
5. **头文件漏声明内部工具函数** → 执行器报 C3861。`JunkaTodaySegment/JunkaParseDate/JunkaStoreDate/JunkaMergeHistory/JunkaStoreToday/JunkaParseToday/JunkaAppend/JunkaSaveAccountLine` 全部要写进 `junka_charge.h`。
6. **`sprintf_s(candidate, "%s%s\%s", ...)` 的 `\%` 是非法转义**（MSVC C4129），会把路径分隔符吞掉——原代码就有，抽出来顺带修成 `\\%`。
7. **`.sln` 是纯 LF + BOM**，别按 CRLF 处理（`assert "\r\n" in s` 会炸）。
8. **bash heredoc 会吃掉反斜杠**：`fprintf(f, "...\r\n")` 经 heredoc 变成真换行，编译器报 C2001「字符串字面量中的换行符」。凡含 `\` 的补丁脚本一律用 write 工具落盘再执行。

### 5.107 P139s 强化加「垫卡」分支：新开一页、复制一份代码、原模块一行不改（2026-11-07）

**需求**：强化任务下再开一个和「卡片强化」「宝石强化」同级的「垫卡」。指定主卡、副卡以及它们的星级，边强化边统计，出现「连续 N 次失败」就停、任务结束。缺卡要自己制卡。

**关键约束（用户两次强调）**：
1. 星级不要另开一套配置，直接用原来「上N」那套——`上N` 的 N 是**目标星级**，主卡是 `N-1`，副卡是 `上N` 里填的数字。所以 `上5=3` 就是「5 星主卡 + 1 张 3 星副卡」。
2. 不要改造原函数，**复制一份再改**。`Upgrade()`、`CardSynthesis()`、`FindAllSide()`、`SynthesisPlanProc()` 一个字符没动。

**做法**：
- 新对话框 `IDD_PAD_PLAN`（`resource.h` 里 144 号；`IDD_JEWEL_CORE` 已占 143，现有最大小 ID 是 143），299×126 DLU，控件 ID 用空闲的 27000 段连续 31 个。
- `struct PadPlan padPlan0`：`code[2]`（0=主卡 1=副卡）、`codeNum`、`lockMode`、`targetStar`、`side[3]`、`clover`、`failLimit`、`maxTimes`、`makeMainNum`、`makeSideNum`。
- 方案文件 `用户参数\垫卡方案\<名字>.txt`，键 `垫卡方案版本号=`、`使用卡片=`（两张）、`强化模式=`、`上=`、`副卡1/2/3=`（`无`/`0-`/`0--`/数字）、`四叶草=`、`连续失败=`、`最大次数=`、`主卡制造数量=`、`副卡制造数量=`。**注意 `LoadPadPlan` 里的 `s+9`/`s+13` 是按 GBK 字节数写死的，因为项目是 MultiByte 字符集。**
- 复制出来的函数：`PadPlanProc`、`PadToDialog`、`DialogToPad`、`InitPadDialog`、`RefreshPadSideOption`、`LoadPadPlanList`、`EnablePadItem`、`SetDefaultPad`、`SelectPadPlan`、`LoadPadPlan`、`SavePadPlan`、`PadSynthesis`、`PadUpgradeOnce`、`PadFindAllSide`、`PadMake`、`CountCodeStock`。
- `PadUpgradeOnce` 是 `Upgrade()` 的整段复制，唯一差别：`FindAllSide(task, account, mainStar, upgradeCore, sideOrder, pageInfo)` 换成 `PadFindAllSide(task, account, mainStar, sideOrder, pageInfo)`；返回值从 `return true` 改成 `return result == 1`，好让外层统计连续失败。
- `PadFindAllSide` 按 `padPlan0.code[0]`/`code[1]` 找主卡和副卡，品质传 `-1`（不限），靠 `FindSide` 新增的 `onlyCode` 参数限定种类。
- `PadMake`：主卡造 `makeMainNum` 张 `targetStar-1` 星，副卡按 `side[]` 里出现的每个星级各造 `makeSideNum` 张（`0-`/`0--` 走 quality 1/2、star 0）。
- 任务接法：`levelNum[19]` 2→3、`IsPadSynthesis()` 判 `level == 2`、`EnterSynthesis()` 加 `else if (level == 2)` 分支；`synthesisPageNum` 5→6、页索引改 `PLAN=0, PAD=1, CALC=2, SIMU=3, STAT=4, DATA=5`、tab 标题在「强化设置」和「强化计算」之间插「垫卡设置」。

**唯一改到的老函数**：`FindSide()` 末尾加可选参 `int onlyCode = -1`，条件里 `&& (onlyCode < 0 || side.code == onlyCode)`。三个原调用点不传这个参数，行为完全不变。

**踩坑**：
1. 补丁脚本里写 `fprintf(f, "...\n")`，Python 三引号会把 `\n` 变成真换行，MSVC 报 `C2001: 字符串中有换行`，一口气报二十多条语法错。必须写 `\\n`，或者写完再修一遍。
2. 修的时候别过度——我第一次把裸换行替换成 `\n`（两个字符），源码里就成了 `\\n` 字面量，运行时输出的是反斜杠加 n 而不是换行。正确的是源码里只有 `\n`（一个反斜杠 + n）。
3. `resource.h` 是 GBK 无 BOM、`轨道执行器.rc` 是 UTF-16LE 带 BOM（`\xff\xfe`），两者读写方式完全不同，写脚本时要分开处理。

**验证**：`_rebuild.py` exit 0 `build ok`（50,412 行）；31 项静态检查全通过（`levelNum[19]==3`、6 个 tab、`IDD_PAD_PLAN` 进 rc 且没有「卡片制作」行、`PadUpgradeOnce` 调 `PadFindAllSide`、`FindSide` 传 `onlyCode`、原 `Upgrade` 仍调 `FindAllSide`、花括号 6720/6720 平衡）；新 exe 冷启动 4 秒不崩（PID 起来、占 149 MB）。

**没做的**：垫卡运行时只在真机上跑过冒烟，没有完整跑完一轮「造卡 → 强化 → 连续失败 10 次」的实机验证。

### 5.108 垫卡「新建方案」建到强化目录、方案解析偏移错两位（2026-11-08）

**现象**：强化任务 →「垫卡设置」页 → 直接点「新建方案」，弹「方案文件无效。」；建出来的文件不在 `用户参数\垫卡方案\`，而是跑到 `用户参数\强化方案\123.txt`，内容还是强化方案的文件头。

**根因**：
1. `PadPlanProc` 的新建、重命名分支调用的是卡片强化的 `AddPlanProc`，那个函数把目录写死成 `用户参数\强化方案\`、内容写死成 `Plan` + `SetDefaultPlan`/`SavePlan`。结果垫卡方案被建成强化方案；随后 `SelectPadPlan` 去 `用户参数\垫卡方案\` 找不到文件，`LoadPadPlan` 返回 -1，弹「方案文件无效。」并把整个页面禁用。
2. `EnsureWritableFolders()` 的目录清单里没有 `用户参数\垫卡方案`，全新解压的包里根本没有这个目录。
3. `LoadPadPlan` 里 `副卡1/2/3=` 取 `s + 5`、`副卡制造数量=` 取 `s + 15`，与 GBK 字节数对不上（正确是 6 和 13）。读回来三张副卡星级全是 0、副卡制造数量恒为 0。
4. `strcpy_s(padPlanList[padPlanNum], planName)` 没判上限，方案数量到 200 时会越界。

**做法**：
- 新增 `AddPadPlanProc`（`轨道执行器.cpp:9607` 起，`AddPlanProc` 的复制件）：新建写 `用户参数\垫卡方案\%s.txt`，内容用 `PadPlan plan = {}; SetDefaultPad(plan); SavePadPlan(newPath, plan);`；重命名改的也是垫卡目录里的文件。
- `PadPlanProc` 的新建、重命名分支改调 `AddPadPlanProc`，并在建之前加 `if (padPlanNum >= maxPadPlanNum) { PopMessage(hDlg, "方案数量已达上限。"); return TRUE; }`。
- `EnsureWritableFolders()`（`轨道执行器.cpp:6145`）加 `"用户参数\\垫卡方案",`。
- 修 `LoadPadPlan` 两处偏移：`s + 5` → `s + 6`（副卡 1/2/3 共三处）、`s + 15` → `s + 13`（副卡制造数量）。

**验证**：
- `_rebuild.py` 输出 `build ok`，新 exe 1822208 字节，已覆盖到 `dist`。
- 静态自检 14 项全过：`AddPadPlanProc` 定义 1 处、调用 2 处、老 `AddPlanProc` 调用仍 2 处、函数体内无 `用户参数\强化方案`、可写目录含垫卡方案、越界判断在 `DialogBoxParamA` 之前、花括号平衡。
- 实机：`--single` 单任务测试列表，点任务 1 的 1P 轨道格能进「卡片强化」对话框，且直接停在「垫卡设置」页（`firstPage = PAD = 1`）。
- 离线解析：`docs\_verify_padplan_parse.py` 先从源码里抠出各键的真实偏移，再逐字节模拟 `track.h` 的 `fgets` 与 `LoadPadPlan`，对 `用户参数\垫卡方案\123.txt`（153 字节、12 行）的 11 个字段全部读对，输出 `PASS`。

**踩坑/经验**：
1. `PostMessage` 发的客户区 y 坐标到窗口过程会被减 33（标题栏高度），点表格行要按 `y-33` 折算；`GetArea` 里的 `ratio` 实测是 0.8750，不是界面显示的 70%。
2. 任务表 `area` 编码是 `(order+1)*10000 + 块*100 + item`，1P 轨道格 `item = 6`（`TRACK_0`），第一行就是 `10106`。
3. 不要在 `if / else if` 链中间插独立语句打调试日志，会报 `error C2181: 没有匹配 if 的非法 else`；日志必须塞进分支的花括号内部。
4. 对话框里的按钮是子窗口，给对话框发 `WM_LBUTTONDOWN` 不会转发给按钮；要 `EnumChildWindows` 找到按钮再 `BM_CLICK`。同一对话框里有两套「新建方案」按钮（强化页 2525、垫卡页 27003），只能点当前页那套。

**没做**：`SavePadPlan` 在目录不存在时 `fopen` 失败会静默返回（正常由 `EnsureWritableFolders` 保证目录存在）；垫卡方案目前只有对话框读写，运行期还没接执行逻辑。

### 5.109 垫卡跑起来就报「好卡配方耗尽」：方案从没写进 `work[task]`（2026-11-08）

**现象**：总控台跑垫卡任务（1P 轨道 `123.txt`，主卡瓜皮护罩、副卡钢丝球），一进任务就红字「好卡配方耗尽」，进度 0/1，累计用时 00:04。

**根因**：
1. `GetRecipeInfo`（`轨道执行器.cpp:29215`）决定一条配方能不能用的唯一依据，是它的编号在不在 `work[task].coreCode` 或 `work[task].code[]` 里；不在名单里的一律 `recipe.code = -1`。`SelectRecipe`（`:30419`）第一关就是 `recipe.code != -1`，于是背包里真真切切有的配方全被筛掉，`bestOrder == -1`、`quality == 0`，`ReportError(..., "好卡配方耗尽", ...)`（`:30465`）。
2. 那么为什么卡片强化不会、垫卡会？因为任务检查阶段（`:36038` 起）只有 `if (IsCardSynthesis) LoadPlan(...)` 和 `else if (IsJewelSynthesis) LoadJewelPlan(...)`，**没有 `IsPadSynthesis` 分支**。垫卡任务只检查了「轨道路径非空」就 `continue`，方案文件从未被读进 `work[task]`，`codeNum` 一直是 0。
3. 顺带三个同源的「没映射」：`work[task].doMake` 没设 → `ScanSpice`（`:30646`）第一行 `if (!work[task].doMake) return;` 直接退出，香料一个都读不到；`lackMaterial[account]` 没清零、`pureBad[account]` 没算（`CardSynthesis` 里两个都有），会继承上一个任务的残值。
4. `padPlan0`（`:1444`）是**全局单例**，`PadSynthesis` 运行期直接读它，不按 `advance[order].track[account]` 重新加载；多任务、多实例时会串方案，没开过对话框直接跑就是空方案。

**做法**：
- `PadSynthesis` 开头（`failLimit` 校验之后、写 `synthesis` 之前）插入映射：把 `padPlan0.code[]` 拷进 `work[task].code[]`（受 `maxSelectedSupplyNum` 限制）、`work[task].codeNum = padPlan0.codeNum`、`coreCode = -1`、`lockMode = padPlan0.lockMode`、`doMake = false`（刻意不置 true，否则 `ScanSpice` 每次要白翻二十页）、`memset(work[task].make, 0, ...)`、`memset(work[task].lackMaterial[account], 0, ...)`、`pureBad[account]` 先置 `true` 再按 `supply[code[i]].quality == 0` 清成 `false`。
- 任务检查处（`:36073`）新增 `else if (IsPadSynthesis(advance[order]))`：`ConfigReadf(path, "用户参数\垫卡方案\%s", advance[order].track[account]);` + `LoadPadPlan(path, padPlan0, info);`，失败就把 `info` 抄进 `checkInfo` 并 `return order`，列表里直接红字报出来。
- `LoadPadPlan` 解析 `使用卡片=` 时，卡名在 `supply[]` 里找不到就 `WriteInfo(..., "找不到卡片：%s", item)` 返回错误行号，不再静默跳过——否则「瓜皮护罩,紫金沙」会悄悄变成只认一张卡。

**验证**：
- `_rebuild.py` 输出 `build ok`，新 exe 1822720 字节，已覆盖到 `dist\FvmTrack-v6.7.2-x64\`。
- `docs\_verify_padwork.py` 21 项全过：映射块在 `PadSynthesis` 内且在 `synthesis` 赋值之前、`codeNum`/`coreCode`/`lockMode`/`doMake`/`make`/`lackMaterial`/`pureBad` 七处都在、任务检查新分支在 `IsJewelSynthesis` 之后、`LoadPadPlan` 新分支存在。

**踩坑/经验**：
1. 这类「外面看起来是素材不够，其实是程序压根没去读方案」的 bug，先查 `work[task]` 的字段是谁写的、写没写，比查背包和截图快得多。
2. 同一个方案文件，卡片强化走 `LoadPlan`、宝石强化走 `LoadJewelPlan`、垫卡走 `LoadPadPlan`，三条路必须各自在任务检查里挂上；漏挂的后果不是报「没读方案」，而是运行期用默认值跑出别处的错误。
3. `ReportError` 最终 `ExitTask` 会 `ExitThread(0)` 直接杀线程，一次运行只会显示第一条错误——所以「第二条错误才是真因」这种猜测可以排除。

### 5.110 垫卡造完卡报「未找到可用卡片」：`maxMain` 恒为 0，且绑定模式把造出的卡筛掉（2026-11-08）

**现象**：5.109 修好后，垫卡能正常认出配方、按方案造出 6 星主卡和 3 星副卡，可一到「准备强化」就红字「未找到可用卡片」，任务停在那里。

**根因**：
1. `GetFirstRow`（`轨道执行器.cpp:31633`）挑「定位参考卡」的条件是 `side.code != -1 && side.star <= work[task].maxMain && IsLockLegal(task, side.locked)`。`maxMain` 的语义是「本次强化的最高主卡等级」，卡片强化里它是被 `LoadPlan(path, *(Plan *)work[task].code, info)` 整体强转顺带写进去的——`Plan` 和 `Work` 的「方案设置」段是同一套布局（`code[16]` / `codeNum` / `lockMode` / `coreCode` / `make[10]` / `doMake` / `doUpgrade` / `minMain` / `maxMain` / `targetNum` / `synthesis[16]`），一行强转就把整段填满了。垫卡没有这条路径，5.109 的映射块只手工补了 `code[]`、`codeNum`、`coreCode`、`lockMode`、`doMake`、`make`、`lackMaterial`、`pureBad`，**漏了 `minMain` / `maxMain`**：全局 `Work work[maxTaskNum]` 零初始化，`maxMain` 就是 0，`side.star <= 0` 把 3 星副卡（`star = 2`）和 6 星主卡（`star = 5`）全筛掉，`firstOrder` 恒为 -1。
2. 就算 `maxMain` 对了，方案的「强化模式」还会再筛一遍：`IsLockLegal`（`:30572`）在 `work[task].lockMode == 1`（纯绑定）时只认 `locked == true` 的卡，而造卡产出的卡默认是**不绑**的，于是刚造好的主副卡一张都用不了。

**做法**：
- `PadSynthesis` 映射块补上 `work[task].minMain = mainStar;`、`work[task].maxMain = mainStar;`、`work[task].targetNum = 0;`、`work[task].doUpgrade = true;`、`work[task].pCurRecipe[account] = nullptr;`（后三个同样是靠强转顺带填的，残留会误判「最近制作的卡」）。
- `work[task].lockMode` 不再照抄方案，固定写 `2`（混合）。理由：垫卡的目的是消耗卡冲连续失败，卡绑不绑对结果没有影响；照抄「绑定」只会把刚造出来的不绑卡全部拒之门外。对话框里的「强化模式」对垫卡不再起作用。

**验证**：
- `_rebuild.py` → `build ok`，新 exe 1823232 字节，已覆盖 `dist\FvmTrack-v6.7.2-x64\`。
- `docs\_verify_padwork.py` 增加 7 项检查（`lockMode = 2` 且旧赋值已删、`minMain`/`maxMain`/`targetNum`/`doUpgrade`/`pCurRecipe` 各一处），连同原有 21 项全部 PASS；`_verify_p139s_fix.py` 仍 PASS。

**踩坑/经验**：
1. 这种「靠结构体强转顺带填字段」的写法，复制一条新路径时最容易被漏掉的就是**没有出现在新路径代码里**的那些字段。判断标准：新路径有没有 `LoadPlan` 那一行；没有，就得把 `Plan` 里「方案设置」段的字段逐个对一遍。
2. `maxMain` 这类字段被误当成「统计用」的时候，忘了它同时是**过滤条件**，报出来的错会和真实原因（卡不够 / 星级不对）完全不像。

### 5.111 垫卡副卡按品质分档：每个星级都拆成「好卡/中卡/差卡」（2026-11-08）

**现象**：垫卡方案里主卡选好卡（`A0瓜皮护罩`）、副卡选差卡（`C0钢丝球`），运行到「准备强化」报「未找到[2星]副卡1」，可背包里明明有 2 星钢丝球。

**根因**：
1. `PadFindAllSide`（`轨道执行器.cpp:32215` 起）给副卡算品质是**按星级硬编码**的：`sideStar == -2 → quality = 2`、`-1 → 1`、`>= 0 → 0`。也就是「非负星级一律要求好卡」，差卡只认 `0--` 那一种写法。钢丝球是 `C` 类差卡，`QualityMatch(2, 0)` 不成立，直接找不到。
2. 而同一次循环里判断「副卡够不够」的 `CountCodeStock`（`:31523`）只比 `side.code` 和 `side.star`，**不看品质**——于是出现「库存判定说够、找卡说没有」这种自相矛盾的两套标准。
3. 根源在数据结构：`PadPlan.side[3]` 一个 int 既表示星级又用 `-1/-2` 兼职表示「0 星中卡/差卡」，无法表达「2 星差卡」。

**需求（用户口径）**：每个星级都要能选好卡、中卡、差卡，下拉里就是 `2`、`2-`、`2--`；`3`、`3-`、`3--`，以此类推，原有的低 1 星、低 2 星档保留。

**做法**：
- `PadPlan` 增加 `int sideQuality[3]`（0=好卡、1=中卡、2=差卡），`side[]` 只表示星级，`noSide = -3` 仍表示不使用。成功率那边 `GetSideStyle` 只看 `synthesis.side[]` 的星级差，完全不用动。
- 垫卡不再复用卡片强化那张 `sideOption[16][3][4]`（值就是星级或 `-1/-2`，改它会波及老功能），新增 `padSideOption[16][3][10]` / `padSideOptionNum[16][3]`，编码 `star * 4 + quality`，`InitPadSideOption()` 里按 `for (sideStar = star; sideStar >= star - 2; sideStar--)` 的星级循环，每个星级再展开三档品质。
- `RefreshPadSideOption` 改读新表，签名加一个 `keepQuality`，显示规则：`quality 0 → "N"`、`1 → "N-"`、`2 → "N--"`，`noSide → "无"`。
- `DialogToPad` 把编码拆回 `side[]` + `sideQuality[]`，排序改成「星级优先、同星级好卡在前」，两个数组一起 `Swap`。
- 文件格式扩展成通用写法：`ParsePadSide(const char *text, int &quality)` 按结尾的 `-` / `--` 判品质（`0-`、`0--` 自然兼容成 0 星中/差卡，老方案文件不用改），`FormatPadSide(int star, int quality, char(&text)[10])` 对称输出。
- `CountCodeStock` 加 `int quality` 参数（`< 0` 表示不限），`PadFindAllSide` 用 `padPlan0.sideQuality[order]`，`PadSynthesis` 的补货循环也传品质——两边的口径终于统一。
- `PadMake` 造副卡时品质仍取 `supply[sideCode].quality`：造出来的就是方案指定的那个卡种，品质由卡种本身决定，不跟下拉里的档位走。

**验证**：
- `_rebuild.py` → `build ok`，新 exe 1824256 字节，已覆盖 `dist\FvmTrack-v6.7.2-x64\`。
- `docs\_verify_padside.py` 26 项静态检查全过；`_verify_padwork.py`、`_verify_p139s_fix.py` 仍 PASS。
- `docs\_verify_padside_logic.py` 用 Python 照抄三处逻辑做离线验证：`star=2` 的选项正好是 `2,2-,2--,1,1-,1--,0,0-,0--`，`star=0` 是 `0,0-,0--`，第 2/3 张末尾有「无」；`ParsePadSide`/`FormatPadSide` 对 `3`/`2-`/`2--`/`0-`/`0--`/`无` 全部往返一致；现场 `123.txt`（`上=5`、`副卡1=2`）解析出的编码能落在主卡 5 星的选项表里。

**踩坑/经验**：
1. **`edit` 工具改这个 .cpp 会丢掉 UTF-8 BOM**。丢了 BOM，MSVC 按本地代码页（GBK）解析 UTF-8 中文注释，一次报出几十条 `error C2001: 字符串中有换行` 和 `C3872: U+2033 在标识符中不能使用`，看起来像文件被写坏了，其实只是 BOM 没了。改这个文件一律走补丁脚本（`io.open(..., encoding="utf-8-sig")`），事后用 `head -c 3 | xxd` 确认 `efbb bf`。
2. 一个 int 字段兼职两种语义（星级 + 品质），扩展需求时必然卡住；尽早拆成两个字段，比在 `-1/-2` 上继续打补丁便宜。
3. 同一个流程里「够不够」和「选不选得到」用的过滤条件必须一致，否则现场表现是「素材明明有却说没有」，排查方向会被带偏。

### 5.112 垫卡补货：缺主卡却把副卡也造了（2026-11-08）

**现象**：垫卡任务缺主卡时，程序除了造主卡，还按方案把每种副卡的星级各造一批；缺副卡时反过来又把主卡造了一遍。两种材料都富余，香料和时间白花。

**根因**：`PadMake`（`轨道执行器.cpp:32145`）本来就是「一次造两批」的写法——先 `if (mainNum > 0) MakeSide(...)` 造主卡，再遍历 `plan.side[i]` 按星级造副卡。而 `PadSynthesis` 的两个补货点（4.1 主卡不足、4.2 副卡不足）都直接调它，谁缺都触发整包造卡。

**做法**：
- `PadMake` 签名末尾加 `bool makeMain, bool makeSide`；造主卡那段改成 `if (makeMain && mainNum > 0)`，造副卡那段用 `if (makeSide) { ... }` 包住整个 `for`（`made[star]` 去重、按星级分批、切界面重扫背包的逻辑一行没动）。
- 4.1 传 `true, false`，4.2 传 `false, true`。
- `CardSynthesis` 那条老路径不经 `PadMake`，不受影响。

**验证**：
- `_rebuild.py` → `build ok`，新 exe 1824768 字节，已覆盖 `dist\FvmTrack-v6.7.2-x64\`。
- `docs\_verify_padside.py` 增加 5 项（签名带两个 bool、主卡/副卡各有门、两个调用点分别是 `true,false` 和 `false,true`），连同原有 26 项全部 PASS；`_verify_padwork.py`、`_verify_p139s_fix.py` 仍 PASS。

**踩坑/经验**：
1. 「一个函数干了两种活」时，调用点翻倍就会暴露：补货这种本该按需的动作，被写成整包执行后，多造的那批不会报错，只会悄悄拖慢任务、浪费材料——不看 `MakeSide` 的调用次数根本发现不了。
2. 改这种函数优先加开关参数而不是拆成两个函数：`PadMake` 里切界面、重扫背包、`made[]` 去重都是共用的，拆开会有两份重复逻辑。

### 5.113 垫卡日志页：流式监控垫卡进度（2026-11-08）

**需求**：垫卡任务是「故意连续失败」，跑起来只有最后一句「连续失败N次，任务结束」，中间每次是炸了还是成了、炸到第几次，界面上看不见。要求在「历史数据」右边加一个 tab，实时刷出每次垫卡的结果，并且同步落一份 txt。

**做法**：
- 资源：`轨道执行器.rc` 新增 `IDD_SYN_LOG`（299×223，与 `IDD_SYN_PLAN` 同尺寸，否则 `AdjustMainDlgSize` 算出的主窗口尺寸会对不上），里面只有一个 `EDITTEXT idPadLogText`，样式 `ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL | WS_TABSTOP`。`resource.h` 加 `IDD_SYN_LOG 145`、`idPadLogText 27031`。
- 页数：`synthesisPageNum` 6→7，常量表加 `LOG = 6`，`SynthesisProc` 里补 `TabCtrl_InsertItem(hTab, 6, ...)` 与 `CreateDialogParamA(IDD_SYN_LOG, ..., SynthesisLogProc, ...)`。
- 缓冲：`char padLogBuffer[500][200]` 环形数组 + `padLogHead`/`padLogCount`；`hMutexPadLog` 互斥量保护（多任务线程会同时写）。窗口只留最近 500 行，`PadLogFillEdit` 每次整体重填并 `EM_SCROLLCARET` 滚到底。
- 落盘：`work[task].logDirectory\垫卡日志.txt`，和任务日志同目录、一次任务一个文件，`fopen(..., "a")` 每行即时写入，**不设行数上限**；`logDirectory` 为空时退回程序根目录。文件是第一次真的写日志时才创建，非垫卡任务不会生成。
- 挂钩：`PadSynthesis` 三处——4.1 主卡补货成功、4.2 副卡补货成功、4.4 统计结果之后。
- 行首 `PadLogPrefix` 生成「星级+卡名」，如 `5瓜皮护罩+3钢丝球`：主卡 `mainStar + 1` + `supply[padPlan0.code[0]].name`，每张副卡 `side[i] + 1` + `supply[padPlan0.code[1]].name`，`noSide` 跳过。

**格式**：
```
2026-11-08 15:20:11 [1P] 5瓜皮护罩+3钢丝球，炸1/14
2026-11-08 15:20:29 [1P] 5瓜皮护罩+3钢丝球，缺副，做卡并重新垫卡
2026-11-08 15:20:41 [1P] 5瓜皮护罩+3钢丝球，成，重新垫卡
```

**验证**：
- `_rebuild.py` → `build ok`，exe 1826816 字节。
- `docs\_verify_padlog.py` 35 项全 OK，输出 `PASS`；`_verify_padside.py`、`_verify_padwork.py`、`_verify_p139s_fix.py` 仍 PASS。
- 在 exe 里用 UTF-16 搜到 1 处「垫卡日志」，确认对话框资源已编进二进制，不是只改了 .rc。

**踩坑/经验**：
1. `.rc` 是 **UTF-16 LE**（带 BOM），`edit`/`write` 工具会把它写成 UTF-8 直接毁掉资源文件，必须用 Python 按 `utf-16` 解码、`utf-16-le` + BOM 写回，且只做字符串替换、不要 `splitlines()` 重组（会改掉所有行尾）。
2. `resource.h` 是 GBK，同理不能用默认 UTF-8 读写。
3. 新页尺寸必须与被 `AdjustMainDlgSize` 参照的 `IDD_SYN_PLAN` 一致，否则切页时主窗口会跳一下。
4. 窗口用环形缓冲 + 全量重填，比逐行 `Edit_ReplaceSel` 简单可靠；500 行 × 200 字节 ≈ 100 KB，每次垫卡刷新一次，开销可以忽略。

### 5.114 修正垫卡日志的挂载位置：不再每轮误报「缺主/缺副」（2026-11-08）

**现象**（用户 m01508 截图）：垫卡跑起来日志每轮都出现两行：
```
11/08 15:53:43 [1P] 5瓜皮护罩+3钢丝球，缺主，做卡并重新垫卡
11/08 15:53:43 [1P] 5瓜皮护罩+3钢丝球，缺副，做卡并重新垫卡
11/08 15:53:45 [1P] 5瓜皮护罩+3钢丝球，成，重新垫卡
11/08 15:53:45 [1P] 5瓜皮护罩+3钢丝球，缺主，做卡并重新垫卡     ← 同一秒又来一遍
```
看起来像「明明有卡却报缺卡」。

**原因**：5.113 挂钩时把日志块写在了 `if` 语句**后面**，而不是里面：
```cpp
    if (CountCodeStock(...) <= 0)
    {
      PadMake(...);
      if (CountCodeStock(...) <= 0) ReportError(...);
    }                                   // ← if 到这里结束
    // 【P139s】主卡补货完成，记一行日志
    {                                   // ← 独立块，无条件执行
      ...
      PadLogAppend(task, account, logContent);
    }
```
`CountCodeStock` 和 `PadMake` 本身都没问题，是日志每轮无条件打了一行。副卡那段（4.2）写法一样。

时间也能反证：43 秒「缺主」、45 秒「成」，只隔 2 秒——真造 10 张主卡 + 50 张副卡不可能这么快。

**做法**：把两个日志块移进各自的 `if` 内部，紧跟 `PadMake(...)` 之后、二次检查之前。放在二次检查之前，是为了「造了卡但仍然凑不齐、随后 `ReportError` 中止」这种情况也能留下记录（`ReportError` 会 `ExitThread`，之后的语句不执行）。

**验证**：
- `_fix_padlogpos.py`（`1573954 -> 1574028 chars`，BOM 保持），脚本内含位置断言 `造卡调用 < 日志 < 二次检查报错`。
- `_verify_padlog.py` 新增两项位置断言（缺主/缺副日志夹在造卡与二次检查之间），35→37 项全 OK。
- `_rebuild.py` → `build ok`，exe 1826816 字节；`_verify_padside.py`、`_verify_padwork.py`、`_verify_p139s_fix.py` 仍 PASS。

**经验**：给「只在条件成立时发生的动作」挂日志，一定要把日志写进条件块里；写成独立的 `{}` 块虽然能编译、缩进看着也对，但语义完全变了。这类 bug 只能靠日志内容与时间戳互相反证才会被发现。

### 5.115 垫卡日志行首的星级不再多加 1（2026-11-08）

**现象**（用户 m01569）：方案里是 `上=5`（4 星主卡）、`副卡1=2--`（2 星差卡），日志却打成「5瓜皮护罩+3钢丝球」。

**原因**：`PadLogPrefix` 又把星级 +1 了。`mainStar = targetStar - 1` 本身就是主卡星级（4），`padPlan0.side[order]` 本身就是副卡星级（2），不需要再换算：
```cpp
  sprintf_s(prefix, "%d%s", mainStar, supply[padPlan0.code[0]].name);   // 原来是 mainStar + 1
  sprintf_s(side, "+%d%s", sideStar, supply[padPlan0.code[1]].name);    // 原来是 sideStar + 1
```

**容易混的点**：界面「上」下拉显示的是 `star + 1`（1~16，即目标星级），选「5」对应 4 星主卡。日志跟卡片星级走，所以显示 4 才对——和用户在游戏里说的「4 星」对得上。

**验证**：`_fix_padlogstar.py`（`1574028 -> 1574078 chars`，BOM 保持，内含 `assert "mainStar + 1, supply" not in s`）；`_verify_padlog.py` 的「前缀用主卡名/副卡名」两项改成无 +1，并新增「日志星级不再+1」检查，全 PASS；`_rebuild.py` → `build ok`，exe 1826816 字节；`_verify_padside.py`、`_verify_padwork.py`、`_verify_p139s_fix.py` 仍 PASS。


### 5.116 骏卡台账：设的 30 元被充成 10 元（2026-11-09）

**现象**（用户 m02357）：11-09 那天在台账里设的是 30 元，点「立即充值」之后只充了 10 元，台账里 11-09 那段也从 30 变成了 10。

**根因**：`JunkaLoadAccounts` 拿 history 的**最后一段**当今天的额度：

```cpp
    // 记下最后一段的日期，列表按它显示（不要用今天的日期去套历史）
    char *lastSeg = strrchr(row.history, ';');
    lastSeg = (lastSeg == nullptr) ? row.history : lastSeg + 1;
    ... strcpy_s(row.date, dateBuf);
    JunkaParseDate(row, row.date);      // ← hasToday / amount / times / progress 全是最后一段的
```

用户习惯提前把未来几天也录进台账，最后一段往往是未来那天（`10*1`）。于是：

1. `JunkaChargeLedgerNow` 看到的 `amount` 是未来那天的 10，`need = 10` → 实充 10 元；
2. [`JunkaChargeOne`](FvmTrack-main/轨道执行器/junka_charge.cpp#L729) 成功后 `progress++` + `JunkaStoreToday(row)`，用同一个 `row.amount`（10）**覆盖 11-09 那段**，30 永久丢失。

**做法**：分段使用——`row.date` 仍然记最后一段的日期（列表显示用），但充值和进度改用今天那一段：

```cpp
    JunkaParseDate(row, row.date);
    /*【P140】上面按「最后一段」解析只用来给列表显示日期（row.date）。
      充值和进度必须看今天那一段……2026-11-09 设的 30 元被充成 10 元，就是这里读错了段。*/
    JunkaParseToday(row);
```

顺带修了三处同源问题：

- `JunkaStoreDate` 追加前把末尾连续的 `;` 全清掉（旧版本重复追加留下过 `;;;` 空段，`wanqi19up` 那行就有）；
- `JunkaTodaySegment` 加 `today == nullptr || today[0] == 0` 保护（空串时 `strncmp` 长度 0 恒相等，会把第 0 段误判成今天）；
- 配置窗选中一个没有记录的日期时，金额/次数显示 `0/0` 而不是 `10/1`（原来一点「更新」就把 10 写进台账）。

**验证**：补丁 [`_fix_junka_today.py`](FvmTrack-main/docs/_fix_junka_today.py)（`junka_charge.cpp` `21738 -> 22229`、`junka_config.cpp` `42325 -> 42404`，两个文件 UTF-8 BOM 均保持）；自检 [`_verify_junka_today.py`](FvmTrack-main/docs/_verify_junka_today.py) **10 项全 PASS**（今天解析在 `JunkaParseDate` 之后、`JunkaParseToday` 定义在前、末尾分号清理、空日期保护、配置窗 0/0、充值判断未变、花括号平衡）；`_rebuild.py` → `build ok`，exe 1827840 字节。

**没做**：11-09 那段已经写成 `20261109,10*1,1` 了，实际也只充了 10 元。要不要把它改回 `30*1,1`（记计划）或者补差 20 元，属于台账数据的选择，留给用户定。

### 5.117 秒杀定位：结构匹配优先，特征码退居兜底（2026-11-10）

**现象**：1 号 1P 窗口的普通秒杀不生效，2P 正常；换个时间只开 1P，还是不秒。

**取证**：秒杀日志原来不带 pid，分不清哪条属于哪个进程。先加了三样诊断：

- `KillLog` 统一在行首打 `pid=%u `（全局 `static DWORD killLogPid`，`KillService` 每轮进入某个进程时设置、退出时清零，队列/槽位这类全局日志不带）；
- 特征码扫描从「命中第一处就 break」改成「本块扫完，把同一块内的命中地址全记下来」，日志打印 `特征码命中 N 处：0x... ,0x...`；
- `定位成功` 日志成对打印特征码地址和补丁点；`KillPatch` 写完 `ReadProcessMemory` 回读，不一致会报 `补丁写入后回读不一致`。

装上诊断后拿到两组对照：

```
[12:43:05] 站点=普通秒杀 在可执行内存区命中（共扫 34548 KB）
[12:43:05] 站点=普通秒杀 定位成功 地址=0x514A9A05
[12:43:05] 站点=普通秒杀 立即秒杀(常驻)已打上 地址=0x514A9A05 当前字节=74 5E → 90 90
（打上了，怪物不秒）

[12:48:11] pid=33244 站点=普通秒杀 未找到特征码，3 秒后重试
[12:48:23] pid=33244 站点=普通秒杀 结构匹配命中 2 处：0x514CBEF2(0x17B),0x514CBF5E(0x187)；采用 0x514CBF5E
[12:48:23] pid=33244 站点=普通秒杀 定位成功 特征码=0x514CBF5E 补丁点=0x514CBF60
[12:48:23] pid=33244 站点=普通秒杀 立即秒杀(常驻)已打上 地址=0x514CBF60 当前字节=74 6A → 90 90
（秒杀生效）
```

**根因**：两个 exe 只差日志输出，行为一致，差别只在打的位置。Flash 把同一个 ActionScript 函数 JIT 成多份实例，18 字节特征码连同里面的常量一起重复出现；[`KillLocate`](FvmTrack-main/轨道执行器/轨道执行器.cpp#L42538) 原来「扫到第一处就 break」，抓到的那份 `74 5E` 不是战斗逻辑真正执行的那份，补丁打上去自然没用。结构匹配认的是骨架 `85 C9 74 ?? C7 45 ?? (0x160~0x1C0)` 加配对的 `C7 45 ??`，反而精准落在秒杀判定点上（`74 6A`）。1P/2P 表现不一致，是因为谁先命中、命中在哪份副本取决于那台进程的 JIT 布局。

**做法**：开了 `structural` 的站点（目前只有普通秒杀）把结构匹配提到最前面，特征码退居兜底：

```cpp
    if (st.structural)
    {
      DWORD_PTR structural = KillLocateStructural(hProcess, st);
      if (structural != 0)
        return structural;
      KillLog("站点=%s 结构匹配没找到，退回特征码扫描", st.name);
    }
```

放在缓存校验之后、主模块扫描之前。结构匹配只扫 ≤ 8 MB 可执行区，比全内存 35 MB 还快，顺带省 CPU。末尾原来那句「特征码没中再走结构匹配」删掉，避免重复扫。

**验证**：补丁 [`_fix_killlogpid.py`](FvmTrack-main/docs/_fix_killlogpid.py)（`1574078 -> 1574232`）、[`_fix_killhitcount.py`](FvmTrack-main/docs/_fix_killhitcount.py)（`1574232 -> 1575438`）、[`_fix_killstructuralfirst.py`](FvmTrack-main/docs/_fix_killstructuralfirst.py)（`1575438 -> 1575766`），三个文件 BOM 均保持；自检 [`_verify_killstructural.py`](FvmTrack-main/docs/_verify_killstructural.py) **7 项 PASS**（结构匹配在 KillLocate 内、早于主模块扫描、早于内存扫描、失败有退回日志、末尾无重复调用、受 `st.structural` 控制、普通秒杀站点 `structural=1`）；`_rebuild.py` → `build ok`。

**没做 / 留坑**：

- `浮空BOSS秒杀` 的 `structural` 保持 0 是有意的：它的特征码要等 boss 出现后才生成在内存里，没 boss 时扫不到属正常（日志里 `23:08:49` 才首次定位成功，就是等到 boss 刷出来），给它套常驻结构骨架反而可能命中别的副本；
- 结构匹配要求 `imm1` 落在 `[0x160, 0x1C0]`，游戏再大改版把常量挪出这个窗口就会 0 命中，退回特征码——而特征码大概率也是错的，等于回到今天这个状态，那时得按日志里的候选地址重新调窗口。

### 5.118 秒杀改成翻转条件：1 字节翻 opcode，对齐第三方做法（2026-11-10）

**现象**：P141 把结构匹配提到最前面之后，普通秒杀在 1P 上能定位到 `74 6A` 那一份并 NOP 成 `90 90`，仍然不秒；用户提供了第三方「挂机小助手」的原理分析文档。

**第三方怎么做**（文档里 2026-11-10 的活体抓取）：

- 对 `0x51464E81`、`0x51465145`、`0x514CBF60` 三处 `WriteProcessMemory`，**size=1**，把 `74`（JE）改成 `75`（JNE），停手时改回；
- 其中 `0x514CBF60` 每 240 ms 重刷一次（同一字节连续写 29 次）；
- 地址不硬编码，从 `0x401000` 起逐段 `ReadProcessMemory` 全内存扫描。

`0x514CBF60` 正是我们 12:48:23 结构匹配命中的 `0x514CBF5E` + 2 的补丁点，原字节 `74` 也对得上——第三方用另一条路验证了 P141 找的点是对的。

**为什么翻条件比 NOP 好**：

- 只动 1 个字节，指令长度、跳转偏移、后面的常量加载全不变；`90 90` 是把 `74 xx` 整条指令抹掉，落点行为依赖「不跳之后顺手执行到哪」；
- 原字节好认：看到 `74` 或 `75` 就知道是这条判定，`90 90` 和别的填充字节分不出来；
- JIT 回收重编译后重新校验时，翻转的判定点更稳。

**坑：翻转是自反的**。`74 ^ 1 = 75`、`75 ^ 1 = 74`，如果每轮都无条件翻，补丁会 74/75/74/75 来回拉锯。所以加了幂等保护：

```cpp
bool alreadyFlipped = rt.active && rt.originalLen == st.jumpLen &&
                      current[0] == (rt.original[0] ^ 1);
patch[0] = alreadyFlipped ? current[0] : (current[0] ^ 1);
```

`rt.original` 记的是第一次打补丁前的原字节，当前字节已经是「原字节 ^ 1」就说明是自己的活儿，直接写回不翻。

**做法**：

- `patchMode` 新增取值 2 = 翻转条件，`KillModeName` 统一出「翻转条件 / NOP直落 / JMP跳过」；
- 内置四个站点全改 2：普通秒杀（短跳 `74 xx`）、浮空BOSS（短跳）、特殊BOSS A/B（近跳 `0F 8x rel32`）；
- 短跳校验 `0x70~0x7F`、近跳校验 `0F 80~0F 8F`，不满足就拒绝并记日志，不乱改；
- 站点文件第 5 段仍认 `flip`，`fall`/`nop`/`jmp` 保留，想切回旧做法改一行就行；
- `FixHistoricPatch` 遇到翻转模式下奇数 opcode 只记日志、不猜原字节。

**验证**：补丁 [`_fix_killflip.py`](FvmTrack-main/docs/_fix_killflip.py)（`1575766 -> 1577992`）、[`_fix_killfliptest.py`](FvmTrack-main/docs/_fix_killfliptest.py)（`1577992 -> 1580070`），BOM 均保持；自检 [`_verify_killflip.py`](FvmTrack-main/docs/_verify_killflip.py) **18 项 PASS**；隐藏自测 `--p142test` 在进程内 `VirtualAlloc` 一块 RWX 内存跑四个场景（`74 6A`→`75 6A`、重复打不翻回、`0F 84`→`0F 85`、非跳转字节拒绝），`p142test.log` 记 `ok1=1 ok2=1 ok3=1 ok4=1`；`_rebuild.py` → `build ok`，exe 1829376 字节。

**没做 / 留坑**：

- `浮空BOSS秒杀` 的 `structural` 保持 0：特征码随 boss 出现才生成，没 boss 时「未找到特征码」是正常现象，不需要补结构骨架；
- 翻转只在补丁点本来就是条件跳转时才成立，游戏改版换了判定写法（比如改成 `sete`）就得重新做特征码。

### 5.119 垫卡跑完不再自动退出合成屋（2026-11-11）

**现象**：垫卡任务跑完，游戏自动把合成屋关掉、退回主界面。用户希望跑完留在合成屋界面，方便直接看结果或接着手动点。

**位置**：[`PadSynthesis`](FvmTrack-main/轨道执行器/轨道执行器.cpp#L33110) 收尾，

```cpp
  Click(task, account, closeWorkshop);   // {910, 42}
  CheckSleep(task, 500);
```

整个函数里只有这一处关屋，循环体（`while (times < padPlan0.maxTimes)`）内部不关，所以只有「垫卡整体结束」才退。

**做法**：函数顶部加开关 `const bool padKeepWorkshop = true;`，收尾改成

```cpp
  if (!padKeepWorkshop)
  {
    Click(task, account, closeWorkshop);
    CheckSleep(task, 500);
  }
```

`closeWorkshop` 的声明保留，想恢复「跑完自动退出」把开关改 `false` 即可。

**为什么只改垫卡**：`CardSynthesis`（:33051）和 `JewelSynthesis` 里也各有关屋，但那是卡片强化 / 宝石强化自己每轮重进合成屋的节奏（`restartUpgradeTimes = 100`），垫卡不共用这条路，不能一起改。

**影响面**：

- 1P 垫完接着 2P：合成屋已经开着，2P 还会再点一次 `{686,561}`，游戏要么忽略要么重开，`WaitPictures(APPEAR, ..., "合成屋")` 都能正常通过；
- 垫卡结束后游戏停在合成屋界面，不回主界面；后续任务要别的界面时自己会点开，不受影响。

**验证**：补丁 [`_fix_padkeepworkshop.py`](FvmTrack-main/docs/_fix_padkeepworkshop.py)（`1580070 -> 1580259`，BOM 保持）；自检 [`_verify_padkeepworkshop.py`](FvmTrack-main/docs/_verify_padkeepworkshop.py) **9 项 PASS**（开关存在、`if (!padKeepWorkshop)` 包住关屋、关屋动作保留、函数内只出现一次、位置在循环之后、打开合成屋的点击未被波及、花括号平衡、`CardSynthesis` 与 `JewelSynthesis` 仍关屋）；`_rebuild.py` → `build ok`，exe 1829376 字节。

### 5.120 导入配置改成原生对话框（2026-11-11）

**现象**：总控台点「导入配置」，弹出来的是画在 EasyX 画布上的一块自绘面板（深灰底、手画方框、手画「√」），和软件里其它弹窗（选择关卡、卡片强化、骏卡台账…）完全两个风格；高分屏下整块按 `ratio` 缩放，字是糊的。

**原因**：这块面板根本没做成对话框。`OpenImportPanel()`（`轨道执行器.cpp:46080`）只把 `g_importPanelOpen` 置 true，然后靠 `DrawImportPanel()`（`:46336`）用 `solidrectangle` + `outtextxy` 一笔一笔画，点击靠 `GetImportPanelCode()`（`:46249`）按坐标反推、`HandleImportPanelClickLogical()`（`:46297`）分发。所以它天然没有 Tab 键、没有回车/ESC、没有焦点，也没有真正的标题栏。

**做法**：换成 `.rc` 里的模态对话框 `IDD_IMPORT`（`DIALOGEX 0, 0, 260, 168`），样式和其它弹窗一字不差：

```rc
STYLE DS_SETFONT | DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU
FONT 10, "Microsoft YaHei UI", 400, 0, 0x1
```

内容：来源编辑框 + 「浏览…」（接已有的 `NewInputBox`）、目标标签一行（运行时按 `listNum` 动态建 `BS_AUTORADIOBUTTON | BS_PUSHLIKE` 按钮，仿「选择关卡」`CreateLevelButton` 的做法，用 `MapDialogRect` 把 DLU 换成像素，最多 16 个）、5 个勾选框、确定/取消用标准 `IDOK` / `IDCANCEL`。

`ImportProc` 里 `WM_INITDIALOG` 第一行 `CenterDialog(hDlg)`；确定时把来源、勾选、目标标签写回 `g_importSource` / `g_importPick[5]` / `g_importTag`，再 `EndDialog(hDlg, IDOK)`；`OpenImportPanel()` 变成

```cpp
  if (listNum <= 0) { PopMessage(hWndActuator, "没有可导入的标签。"); return; }
  ApplyImport(); // 【P44】
  if (DialogBoxParamA(GetModuleHandle(NULL), MAKEINTRESOURCE(IDD_IMPORT), hWndActuator, ImportProc, 0) == IDOK)
    ApplyImport();
```

旧的 `DrawImportPanel` / `GetImportPanelCode` / `HandleImportPanelClickLogical` / `HandleImportPanelClick` / `GetImportPanelRect` 和 `g_importPanelOpen` / `g_importIgnore` 全部删掉，三处「面板独占点击」拦截（`:45119`、`:46801`、`:47932`）与 `:47056` 的绘制调用一并去掉。

**没动的东西**：`ImportCore()`（`:46122`）一行没改——复制规则、目录清单（自定卡槽/自定图像/目标卡片/QQ头像/清理背包/兑换物品/角色名/邮寄卡片/邮寄物品/强化方案/宝石方案/自定卡片/截图教程）、返回值 -1/-2/-3 全保持原样，这次只换皮。`--importtest` 隐藏自测也保留。

**新资源 ID**：`IDD_IMPORT 146`；控件 `idImportSrcTitle 27032`、`idImportSource 27033`、`idImportBrowse 27034`、`idImportTagTitle 27035`、`idImportPickTitle 27036`、`idImportTag0 27040` + `idImportTag1..15 27041–27055`、`idImportPick0 27056` + `idImportPick1..4 27057–27060`。

**踩坑（重要）**：`.rc` 模板里 `CONTROL "...",idImportPick1,...` 用的是**宏名**，rc 不做算术，`idImportPick0 + i` 只存在于 C++ 代码里。第一次编译只加了 `idImportPick0` 的 `#define`，rc.exe 直接 `exit 1`，MSBuild 报 `error MSB6006: "rc.exe"已退出，代码为 1`，而输出里只有一个早就存在的无关警告 `resource.h(816): warning RC4005: 'IDC_ADVLP_T4' : redefinition`，完全看不出是哪里的问题。补上 `idImportPick1..4`（和 `idImportTag1..15`，虽然模板没直接用，但避免以后再踩）后一次通过。**以后往 .rc 里加控件，先确认每个 `id` 都有 `#define`。**

**验证**：补丁 [`_fix_importrc.py`](FvmTrack-main/docs/_fix_importrc.py)、[`_fix_importdlg.py`](FvmTrack-main/docs/_fix_importdlg.py)；自检 [`_verify_importdlg.py`](FvmTrack-main/docs/_verify_importdlg.py) **31 项全部 OK**（模板尺寸/样式/字体、IDOK/IDCANCEL、5 个勾选框、AFX layout、resource.h 必需 ID、`IDD_IMPORT = 146`、`ImportProc` 定义、`DialogBoxParamA(..., MAKEINTRESOURCE(IDD_IMPORT), ...)`、`CenterDialog(hDlg)`、`CreateWindowExA(0, "BUTTON"`、`MapDialogRect`、`strcpy_s(g_importSource, src)`、`IsDlgButtonChecked(hDlg, idImportPick0 + i)`、`EndDialog(hDlg, IDCANCEL)`、`NewInputBox`、六个旧符号已全部移除、`ImportCore`/`ApplyImport`/`--importtest` 仍在、花括号 6791 vs 6791 平衡）；`_rebuild.py` → `build ok`，exe **1830912** 字节。


### 5.121 总控台：删除 / 复制 / 导入 / 新增不再被无关列表的运行动作连坐（2026-11-11）

**现象**：A 列表在跑的时候，删掉一个空闲的 B 列表会弹「有列表正在运行，先全部停止再删除」；Ctrl+点空闲列表复制也一样；当前标签跑着时点「导入配置」被「任务运行时不允许导入配置」挡住。导出配置只往文件夹写文件，不该受运行状态影响。

**为什么连坐**：`CloseList`（`轨道执行器.cpp:45710`）和 `DuplicateList`（`:45574`）里是 `for (i = 0; i < listNum; i++) if (plot[i].isAdvanceStarted)` 全表扫描；`OpenImportPanel()` 查的是 `plot[curList].isAdvanceStarted_Confirm`。

**为什么不能只删检查**：任务线程 `StartList`（`:39744`）把 `(int)vpList` 直接当 `plot` 的下标，`LoadListFrom`（`:26307`）进来就 `memset(advance, ...)`；而 `CloseList` / `AddList` 都会调 `ReloadAllLists()`（`:45803`）把 0..listNum 全量重载。删除会让后面的标签整体前移一位，新增可能把新数字插到运行中标签前面——下标一变，跑着的任务就在读写别的标签的数据。所以「只拦被操作的那个」还不够，还要保证它的下标不动。

**改法（5 处，全部带【P153】注释）**：

1. `ReloadAllLists()`：循环里 `if (plot[list].isAdvanceStarted || plot[list].isAdvanceStarted_Confirm) continue;`，运行中的标签保留内存数据，只重载其余列表。
2. `CloseList()`：先查被删的那个 →「这个列表正在运行，先停止再删除」；再查 `list + 1` 之后的 →「后面有列表正在运行，删掉这个会让它的序号变化，先停止它」。
3. `DuplicateList()`：只查源列表 →「这个列表正在运行，先停止再复制」。复制前用 `struct RunRecord { int index; char name[64]; };` 记下运行中列表的（下标, 文件夹名），`ScanConfigFolders()` 之后逐个核对，变了就 `RemoveFolderRecursive(dstFolder)` 撤掉副本、重扫、弹「有列表正在运行，复制会打乱它的序号，先停止再复制」。数字标签的副本名是「1副本1」，排在所有数字之后，本来就不会挤动人；这条是给 extra（中文名）标签的副本兜底。
4. `OpenImportPanel()`：删掉 `isAdvanceStarted_Confirm` 拦截。导入只写文件，不动内存，下次启动才生效。
5. `AddList()`（取号之后）：有运行中标签时，新号若会插到它前面（运行中是数字且 `number < atoi(name)`，或运行中不是纯数字文件夹）→「有列表正在运行，新增会让它的序号变化，先停止它再加」。

**效果**：

| 场景 | 之前 | 现在 |
| --- | --- | --- |
| A 空闲、跑着的 B 在 A 后面，删 A | 拒绝（全体连坐） | 允许（B 下标不变） |
| 跑着的就是 A，删 A | 拒绝 | 拒绝「这个列表正在运行」 |
| 跑着的 B 在 A 前面，删 A | 拒绝 | 拒绝「后面有列表正在运行」 |
| 另有 A 在跑，Ctrl+点空闲 B 复制 | 拒绝（全体连坐） | 允许 |
| Ctrl+点跑着的 A 复制 | 拒绝 | 拒绝「这个列表正在运行」 |
| 当前标签跑着时点「导入配置」 | 拒绝 | 允许 |
| 跑着的数字标签是 2，新增 1 | 允许，但重载会让它错位 | 拒绝「新增会让它的序号变化」 |
| 跑着的数字标签是 1，新增 2 | 允许 | 允许（新号在后面） |

**没动**：行内「关闭」按钮（`DisableList` 本来就只查自己）；右键重启 / 移除 / 改名；`docs/DASHBOARD.md` 是早期设计稿，与现状不符，这次不追。

**验证**：MSBuild Release|x64 通过；自检 [`_verify_p153.py`](FvmTrack-main/docs/_verify_p153.py) **15 PASS / 0 FAIL**（BOM、四类提示词、RunRecord、下标核对、撤副本、导入拦截已删、重载 continue、括号平衡）；冒烟启动 `x64\Release\轨道执行器.exe` 正常出主窗口（标题「轨道执行器v6.7.2 ... 工作文件夹：Release」），exe **1831936** 字节。

### 5.122 导入配置：按标签文件夹名写主程序，修「导入没生效 / 冒出已删除的列表」（2026-11-11）

**现象**：用「导入配置」把一套配置导入某个标签后，① 重启或重扫后标签栏多出一个已经被删掉的列表；② 目标标签的列表内容没变，导入实际没生效。

**根因**：`ImportCore`（`轨道执行器.cpp:46168`）用对话框序号直接拼目录 `sprintf_s(targetDir, "%s%d", g_configRoot, list)`（原 `:46176`）。P70 之后主列表文件是 `<根>\<标签文件夹名>\<标签文件夹名>-主程序.txt`，而标签可以删：删掉标签 2 后，剩下的标签 1、3、4 在对话框里的序号是 1、2、3，序号 2 实际指向文件夹 `3`。按序号拼的结果是：
- 写进 `<根>\2` 这种空洞号目录，目标标签收不到 → **没导入**；
- `ScanConfigFolders`（`:5617`）把数字目录当标签，重启后空洞号冒出来 → **已删除的列表复活**。

另外三处加重了问题：
- `pick[0]` 列表文件写的是公共根 `用户参数\自制列表\高级任务<list-1>.txt`（原 `:46184`），但 `ResolveAdvancePath`（`:45748`）优先认 `<标签名>-主程序.txt`，公共根旧文件永远读不到；来源也只认 `source\用户参数\自制列表\高级任务0.txt`。
- `ApplyImport` 重载的是 `LoadList(curList)`（原 `:46286`）而不是导入目标，且没恢复 `SetConfigDir`——导入到别的标签后，当前标签会用目标标签的配置目录。
- 对话框按钮只显示序号（原 `:46323`），按名字选会选错。

**改法（全部带【P154】）**：

1. `ImportCore`：`const char *targetFolder = GetConfigFolderName(list);`，`targetDir = <根>\<targetFolder>`。
2. `pick[0]`：源先找 `<来源>\*-主程序.txt`，找不到回退 `用户参数\自制列表\高级任务0.txt`；目标写 `<targetDir>\<targetFolder>-主程序.txt`（连 `.kill` 一起）。
3. `pick[4]` 复制根目录散落 txt 时跳过 `*-主程序.txt`，避免把来源的主程序按原名再复制一份。
4. `ApplyImport`：`targetIndex = list - 1`；目标在跑就只写文件并提示「文件已写入，重新启动后生效」；不在跑就 `ResolveAdvancePath(targetIndex)`（仅 pick[0]）+ 目标等于当前标签才 `LoadList` / `LoadData`；随后 `SetConfigDir(curList + 1)` 恢复当前标签配置目录（原来漏了）；目标不是当前标签只提示「已导入到标签「X」，切过去查看」，不切标签。成功提示只弹一次、统一用文件夹名；旧文案「任务N」是 0 基序号，和文件夹名对不上（同一操作会同时冒「任务4」和「标签5」），已删。
5. `CreateImportTagButton` 按钮文本改成 `GetConfigFolderName(i + 1)`。

**效果**：

| 场景 | 之前 | 现在 |
| --- | --- | --- |
| 删掉标签 2 后，把配置导入现在的第 2 个标签（文件夹 3） | 写进 `<根>\2`，标签 3 没变，重启多出标签 2 | 写进 `<根>\3\3-主程序.txt`，标签 3 生效 |
| 导入来源是 P70 之后的标签文件夹（含 `1-主程序.txt`） | 只读公共根旧文件，读不到主程序 | 先读 `*-主程序.txt` |
| 导入目标不是当前标签 | 重载当前标签，且配置目录被切走 | 只提示「切过去查看」，配置目录恢复 |
| 导入目标正在运行 | 可能 memset 掉运行中列表 | 只写文件，提示重启生效 |
| 对话框选目标 | 只显示序号 1、2、3 | 显示真实文件夹名 |

**没动**：P153 的删除/复制保护；`docs/DASHBOARD.md` 不追。

**验证**：MSBuild Release|x64 通过（只有既有 warning）；自检 [`_verify_p154.py`](FvmTrack-main/docs/_verify_p154.py) **20 PASS / 0 FAIL**（含「旧任务N文案已删、导入只弹一次、提示统一用文件夹名」）。

### 5.123 秒杀：同一判定点在 JIT 里有多份副本，结构匹配把候选全部打上（2026-11-11）

**现象**：2026-11-11 23:07 两个号都显示「定位成功 / 立即秒杀已打上」，字节也确实写了 `74 5E→75 5E`、`74 60→75 60`，但游戏里怪打不死（根本不秒）。

**根因**：4399 的 Flash 会把同一段判定逻辑 JIT 出多份副本，每份的短跳偏移不同（`74 5E` / `74 6A`）。秒杀日志那次「结构匹配命中 2 处」是 `0x3709C55D(imm=0x189)` 和 `0x3709C5C9(imm=0x196)`；旧代码只取 imm 最接近 0x187 的那份（0x189），补丁点是 `74 5E` —— 正是 P141 记过的「打上也不生效」的副本。真正的判定点 `74 6A`（imm 0x187）这次没进候选，补丁打在了不执行的那份上。同一时间 66712 一样：`0x3B6E9BF2(imm=0x189)` / `0x3B6E9C60(imm=0x196)`，打的是 `74 60`。

**改法（全部带【P155】）**：

1. `KillLocateStructural()` 增加 `DWORD_PTR *outHits, int *outNum` 输出全部候选（最多 `KILL_STRUCT_MAX_HITS = 8`），`KillLocate()` 透传；自测 `--killpatch` 也接住，日志逐条打印候选的 match / 补丁点 / 首两字节。
2. `killRuntime` 从 `[站点][槽位]` 扩成 `[站点][槽位][候选]`：候选 0 是主副本，1~7 是同一骨骼的其它副本；现有逻辑全部走 `[0]`，行为不变。
3. `KillService()` 在定位成功、主候选打上后，把其余候选也逐个 `KillPatch`；重定位前先 `KillRestore` 上一轮打过的额外副本，避免旧补丁残留在搬走的代码上；槽位清理（进程退出 / 停止任务）时把该槽位所有候选一起还原。脉冲模式（`pulseThis`）只打主候选，不扩散。
4. 结构匹配日志加 `je=0x%X,imm2=0x%X`（`detail` 从 192 加宽到 512）；下次游戏改版一眼看出哪份是 `6A`、哪份是 `5E`。
5. 槽位清理时把 `killLogPid` 设成被还原槽位的 pid —— 旧代码不设，日志前缀会沿用上一轮，出现「66712 恢复 41464 地址」的假串号。

**效果**：

| 场景 | 之前 | 现在 |
| --- | --- | --- |
| 结构匹配命中 74 5E + 74 6A 两份副本 | 只打 74 5E，游戏里不秒 | 两份都打，执行到哪份都秒 |
| JIT 重编译后代码搬家 | 只还原主副本，额外副本可能残留 | 重定位前先还原全部额外副本 |
| 停止任务 / 游戏退出 | 只还原主副本 | 该槽位所有候选一起还原 |
| 秒杀日志定位行 | 只有 imm1 | 带 je 偏移和 imm2，可区分副本形态 |
| 日志 pid 前缀 | 槽位清理后沿用上一轮 pid | 跟实际还原的槽位一致 |

**没动**：特征码路径（`74 5E` 那份）仍只打命中处——它本来就是兜底；结构站点才会多候选；脉冲模式的额外副本不扩散。

**验证**：MSBuild Release|x64 通过；自检 [`_verify_p155.py`](FvmTrack-main/docs/_verify_p155.py) **20 PASS / 0 FAIL**；exe **1836544** 字节（P154 时 1831936）。真机上用 `--killpatch:<游戏pid>` 看 `killpatch.log` 的 `cand0/cand1/...` 行确认两份副本都在，再开任务实测怪能打死。

### 5.124 打卡：先签到一次，再执行公共目录共享的 打卡.txt，最后一条跑完回面板领奖（2026-11-11）

**背景**：旧流程是每个打卡行各有一份 `预制列表\打卡关卡N.txt`（固定四关），运行时先识别「今日挑战第 1 关」，再按识别结果插一条对应关卡的子任务。用户要求改成：① 打开一次打卡任务签到并关闭；② 执行特殊列表 `打卡.txt`（所有打卡行共享，放公共目录）；③ 执行完进入打卡界面领取奖励。

**改法（全部带【P156】）**：

1. **签到**：`ClockPrepare()` 不再识别今日挑战第 1 关；每个绑定号 `ReleaseVerify` → `g_clockBusy = true` → `OpenClockPanel()` → `IsClockButtonBlue(clockStamp)` 则点 `(892,170)` 签到 → `Click(clockClose)` 关面板。按钮不蓝记「可能今天已经签过」，面板打不开记「跳过签到」，都只写日志不中断。
2. **共享列表**：`InsertClock()` 读 `<g_configRoot>预制列表\打卡.txt`（`ConfigExists` 检查，没有就跳过并记日志），复用 `LoadAdvancedSubList()` 解析；跳过未勾选行、嵌套高级列表、打卡行；按 `maxAdvanceNum` 截断；host 折算沿用 P139p（同步 2 → 1P 房主，1P 没绑而 2P 在则 2P）。
3. **标记与领奖**：插入行前 N-1 条 `missionStyle = CLOCK`，最后一条 `CLOCK_END`；`ClockClaim()` 只在 `CLOCK_END` 时回面板点 `clockClaim (219,555)` 领奖；`RemoveClockTempRows()` 同时回收两种标记。
4. **右键入口**：`OpenClockPreset()` 打开 `<g_configRoot>预制列表\打卡.txt`（不存在就建只含「列表版本号 / 锁定」两行的空列表）；`OpenPresetList()` 新增 kind=5，直接走绝对路径，不按标签目录解析。
5. **删除旧机制**：`IsClockListPath()` / `LoadClockConfig()` / `clockLevelIndex` 及每行 `打卡关卡N.txt` 的生成、读取、校验全部移除；`clockLevelInfo` 四关表保留（界面展示关卡名用）。
6. **多标签**：`打卡.txt` 全局一份，每个标签的打卡行都完整跑一遍。

**行为对比**：

| 场景 | 之前 | 现在 |
| --- | --- | --- |
| 打卡行启动 | 识别今日挑战第 1 关 → 插一条对应关卡 | 先签到一次 → 插 打卡.txt 里所有勾选行 |
| 打卡列表 | 每行一份 `预制列表\打卡关卡N.txt` | 全局一份 `预制列表\打卡.txt` |
| 领奖 | 每条 CLOCK 子任务完成都盖章 + 领奖 | 只有最后一条 CLOCK_END 完成才领奖 |
| 没有 打卡.txt | 无法执行 | 跳过并写日志「打卡：找不到 预制列表\打卡.txt，这次跳过」 |
| 多标签 | 各跑各的 | 每个标签都完整跑一遍 |

**没动**：`clockStamp` / `clockClaim` / `clockClose` 坐标；`OpenClockPanel()` 的找图标与翻页逻辑；`clockLevelInfo` 四关表；P139p 的 host 折算；识别行不改写任务行。

**验证**：MSBuild Release|x64 通过；自检 [`_verify_p156.py`](FvmTrack-main/docs/_verify_p156.py) **28 PASS / 0 FAIL**；exe **1835008** 字节（P155 时 1836544）。旧 `预制列表\打卡关卡*.txt` 残留（dist 与标签目录）已清理。真机验证待做：打卡行启动 → 日志出现「打卡：已签到」→ 依次执行 打卡.txt 的行 → 最后一条完成日志「打卡：已领取挑战奖励」。
### 5.125 打卡：共享列表路径存相对路径，显示格式与公会任务一致（2026-11-12）

**背景**：5.124 的 `OpenPresetList()` kind=5 把绝对路径直接写进 `advancePath`，`ViewTopInfo()` 就显示成「1\D:\...\预制列表\打卡.txt」——前面多一个标签前缀，后面再接绝对路径，和公会任务的「1\预制列表\公会任务.txt」不一致。用户截图指出「列表路径不对，仿照公会任务的格式修改」。

**改法（全部带【P157】）**：

1. `OpenPresetList()` kind=5 的 `rel` 改为相对路径 `"预制列表\\打卡.txt"`，`advancePath` 存的也是这个相对路径。
2. 实际打开仍固定读 `<g_configRoot>预制列表\打卡.txt`（`sprintf_s(path, "%s%s", g_configRoot, rel)`），不受标签目录里同名文件影响。
3. `InsertClock()` 不变，仍读根目录的绝对路径。

**没动**：公会 / 情侣 / 营地 / 高级列表的路径逻辑；`OpenClockPreset()` 的建目录、建文件逻辑；`clockLevelInfo` 四关表。

**验证**：MSBuild Release|x64 通过；自检 [`_verify_p157.py`](FvmTrack-main/docs/_verify_p157.py) **9 PASS / 0 FAIL**；exe **1834496** 字节。真机看顶部「列表路径」应显示为 `1\预制列表\打卡.txt`。
### 5.126 打卡：顶部列表路径不再带「标签\」前缀，直接显示公共路径（2026-11-12）

**背景**：5.125 把打卡列表路径改成相对路径后，`ViewTopInfo()` 按「标签目录名 + 列表路径」拼出来是「1\预制列表\打卡.txt」。用户指出打卡文件固定在公共目录，不该显示成「1 内」。

**改法（【P158】）**：`ViewTopInfo()` 拼 `displayPath` 时判断 `g_subListKind[list] == 5`（打卡子列表），直接显示 `plot[list].advancePath`（`预制列表\打卡.txt`）；其它子列表和主列表仍按「标签目录名\路径」显示（P54 行为不变）。

**没动**：`advancePath` 的存法（仍是相对路径）、`OpenPresetList()` kind=5 的读法、公会 / 情侣 / 营地 / 高级列表的显示。

**验证**：MSBuild Release|x64 通过；自检 [`_verify_p158.py`](FvmTrack-main/docs/_verify_p158.py) **6 PASS / 0 FAIL**；exe **1834496** 字节。真机打开打卡列表后顶部应显示「列表路径：预制列表\打卡.txt」。
### 5.127 打卡：实际读写也固定在公共目录，不再落到 1\预制列表\打卡.txt（2026-11-12）

**背景**：5.125 / 5.126 只改了显示和 `advancePath` 的存法，实际读写仍走 `ConfigReadPath` / `ConfigWritePath`，而这两个函数优先标签目录。结果是打卡列表打开、编辑、保存都落在 `1\预制列表\打卡.txt`，公共目录那份成了摆设。

**改法（【P159】）**：

1. `LoadListFrom()`：路径是相对 `预制列表\打卡.txt` 时，直接用 `<g_configRoot>预制列表\打卡.txt`，跳过 `ConfigReadPath`。
2. `SaveListTo()`：同样直接用公共绝对路径，跳过 `ConfigWritePath`。
3. 沿用营地配置（P113）的做法，只对这一个路径生效，不影响其它列表。

**没动**：`OpenPresetList()` kind=5 的打开检查；`InsertClock()` 的读法；顶部显示（P158）。

**验证**：MSBuild Release|x64 通过；自检 [`_verify_p159.py`](FvmTrack-main/docs/_verify_p159.py) **8 PASS / 0 FAIL**；exe **1835008** 字节。注意：`1\预制列表\打卡.txt` 里以前编辑的内容不会自动迁移，需要手动把任务复制到公共那份，或直接删掉旧的。

### 5.128 程序名改为「轨道修改版」，显示版本 v0.1（2026-11-12）

**背景**：用户要求把名字改为「轨道修改版」，本版本作为 v0.1。

**改动**：
1. `track.h` 第 8 行后新增 `const char appVersion[] = "v0.1";//程序显示版本`。`version` 仍是 `"v6.7.2"`——它是**列表文件格式版本**，`LoadListFrom()` 用它算 `totalVersion`，驱动 `>=480` 读 harmony、`<=634` 做 clearOption 移位的兼容分支，改成 v0.1 会让旧列表走进错误分支。
2. `轨道执行器.cpp:12` 的 `versionString` 改为 `"轨道修改版%s by -云涛晓雾- 所属文件夹：%s"`；`:49508` 拼 `wndTitle` 改用 `appVersion`。
3. `docs/package.py`：`NAME` 改 `'轨道修改版-v0.1-x64'`，README 首行改「轨道修改版 v0.1 x64」；产物目录与 zip 同名。

**没动**：exe 文件名仍叫 `轨道执行器.exe`（不动 vcxproj TargetName、快捷方式、单实例互斥）；轨道编辑器/模拟器/截图工具的窗口标题仍显示 v6.7.2。

**验证**：MSBuild Release|x64 通过；主程序窗口标题「轨道修改版v0.1 by -云涛晓雾- 所属文件夹：轨道修改版-v0.1-x64」；自检 [`_verify_p160.py`](FvmTrack-main/docs/_verify_p160.py) **11 PASS / 0 FAIL**；冒烟启动标题正确；打包产物 `dist\轨道修改版-v0.1-x64`（2047 个文件、18 MB，zip 10.8 MB）。

### 5.129 导入配置：浏览改系统文件夹选择框，自动识别原版 / 改版标签目录（2026-11-12）

**背景**：用户要求「浏览改为选择」，并且原版目录 `D:\Deep Learning\guidaoplus\1` 和改版目录 `...\FvmTrack-v6.7.2-x64\1` 都要能直接导入。

**改动**：
1. `轨道执行器.cpp` 顶部加 `#include <shlobj.h>`。
2. 新增 `PickFolder()`：用 `SHBrowseForFolderW`（`BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX`），回调里 `BFFM_SETSELECTIONW` 把当前来源设为初始目录；路径经 `MultiByteToWideChar(CP_ACP)` / `WideCharToMultiByte(CP_ACP)` 与项目 ANSI 字符串互转。
3. 新增 `NormalizeImportSource()`，识别顺序：
   - `<来源>\*-主程序.txt` → 改版标签目录（返回 1）；
   - `<来源>\用户参数\自制列表\高级任务0.txt` → 原版标签目录（返回 2）；
   - `<来源>\高级任务0.txt` → 原版标签目录（返回 3）；
   - `<来源>\轨道执行器.exe` **且** 能找到数字子目录 `1..16` → 程序根目录，自动切到第一个标签（返回 4）；
   - `<来源>\用户参数` 或 `预制轨道` → 只有配置、没有列表的标签目录（返回 1）。
4. `ImportProc` 的「浏览...」从 `NewInputBox` 改成 `PickFolder` + `NormalizeImportSource`；识别失败或自动定位都弹一次提示。
5. `OpenImportPanel()` 的默认来源、`ApplyImport()` 的手输路径也各跑一次识别。
6. `ImportCore()` 的列表文件回退顺序改为 `*-主程序.txt` → `<来源>\高级任务0.txt` → `<来源>\用户参数\自制列表\高级任务0.txt`，目标统一写成 `<目标标签名>-主程序.txt`。

**关键坑**：旧版打包的标签目录（如 `guidaoplus\1`）里也放了 `轨道执行器.exe`，如果先判「有 exe 就是程序根」会把原版标签误判成程序根；所以程序根必须同时有数字标签子目录才成立。

**验证**：MSBuild Release|x64 通过；自检 [`_verify_p161.py`](FvmTrack-main/docs/_verify_p161.py) **16 PASS / 0 FAIL**；exe `1836544` 字节、MD5 `1a37fe208c38e84b8b47232e6b7d7dc8`；重新打包 `dist\轨道修改版-v0.1-x64`（18 MB，zip 11 MB）。打包时用户正开着包内 exe，先把旧 exe 改名到 `dist\_hold_p161_轨道执行器.exe` 再复制，关掉后删这个 hold 文件即可。


### 5.130 导入配置：新增第 6 项「公共配置」，上一级 用户参数/预制列表/预制轨道 整树覆盖（2026-11-12）

**背景**：导入改版标签目录（如 `...\FvmTrack-v6.7.2-x64\1`）后，列表里引用的 `k1p.txt` / `k2p.txt` 报「轨道文件不存在」。原因是公共 txt 在**程序根**，而导入只扫了标签目录 `<来源>\*.txt`，没有扫上一级；目标标签和程序根都没有这些文件，`ConfigReadPath` 找不到就原样返回裸名，`GetWaveExist` 打开失败。

**改动**：
1. `g_importPick[5]` 扩成 `[6]`，第 6 项默认 `true`（公共配置）。
2. `resource.h` 加 `idImportPick5 27061`；`轨道执行器.rc` 的 `IDD_IMPORT` 高度 168→182，加第 6 个复选框行（y=143），确定/取消下移到 y=162。
3. `ImportCopyDir` / `ImportOneFile` 增加 `bool backup = true` 参数，递归调用和备份点都按参数走。
4. `ImportCore` 新增 `pick[5]` 分支：来源的上一级目录（`parent`）存在 `轨道执行器.exe`（即来源是标签目录）时，
   - `ImportCopyDir(parent\用户参数, 目标\用户参数, false)`；
   - `ImportCopyDir(parent\预制列表, 目标\预制列表, false)`；
   - `ImportCopyDir(parent\预制轨道, 目标\预制轨道, false)`；
   - 扫 `parent\*.txt` 复制到目标标签根，排除 `*-主程序.txt`、`使用说明.txt`、`秒杀日志.txt`。
   - 全部 `backup=false`，覆盖但不生成 `.bak-时间` 文件。
5. `ImportProc` 两个循环 5→6；`--importtest` 自测的 `pick` 数组同步成 6 项（第 6 位 `mask[5]`）。

**行为**：来源不是标签目录（直接选程序根、或没有上一级 `轨道执行器.exe`）时这一项静默跳过，不报错。

**验证**：
- MSBuild Release|x64 通过（只有既有 warning）；exe `1837568` 字节。
- 自检 [`_verify_p162.py`](../docs/_verify_p162.py) **19 PASS / 0 FAIL**。
- 功能测试：完整包副本 + `--importtest:1:000001`，`copied=609`；目标标签出现 `k1p.txt`、`用户参数\文本\公共标记.txt`、`预制列表\公共列表.txt`、`预制轨道\公共轨道.txt`；`秒杀日志.txt` 未复制；全树无 `.bak-` 文件。

**坑**：
- 用 `open(..., "w", encoding="utf-8-sig")` 写回源码时 BOM 仍丢失，MSVC 按 GBK 解析导致大量 C2017/C2001/C4819；补 `efbbbf` 后正常。
- Python `subprocess.Popen([exe, "--importtest:1:000001"])` 在中文路径下参数解析异常（target=0、mask=\Deep），改用 PowerShell `Start-Process -ArgumentList` 后正常。

### 5.131 导入配置：按源标签原本的目录结构整树镜像，空目录也一并保留（2026-11-12）

**背景**：导入改版标签后，目标标签的结构和源标签对不上：`附加程序\` 没进来，`用户参数\` 里的空目录（`清理背包`、`自制列表`、`角色名`）丢失；而且原来只有「公共配置」一个勾选框，标签层和公共层混在一起。

**改动**：
1. 对话框 `IDD_IMPORT` 改成两个勾选框：`标签目录（列表 + 用户参数 + 预制列表 + 预制轨道 + 附加程序，整树）`（`idImportPick0`，默认勾）与 `公共配置（写程序根公共层，所有标签共享）`（`idImportPick5`，默认勾）；高度 182→132。
2. `g_importPick[6] = {true, false, false, false, false, true}`。
3. 标签层 `pick[0]`：主程序 `*-主程序.txt` → `<目标名>-主程序.txt` + `.kill`；`用户参数` / `预制列表` / `预制轨道` / `附加程序` 整树递归；源标签根 `*.txt` 与 `*.txt.kill` 平铺到目标标签根。
4. 公共层 `pick[5]`：源父目录有 `轨道执行器.exe` 时公共根取父目录，否则取源本身；4 个公共目录与根 txt/kill 写到 `g_configRoot`。
5. 新增 `ImportSkipName()`：跳过 `*.bak-*`、`执行记录`、`自动备份`、`资源文件`、`使用说明.txt`、`秒杀日志.txt`。
6. **`ImportCopyDir` 在 `FindFirstFileA` 成功之后先 `ImportMkdir(dstDir)`**：源目录存在（哪怕是空目录）就先建出目标目录，保证 `清理背包`/`自制列表`/`角色名` 这类空目录也按原结构保留；源目录不存在时仍然什么也不建（旧的「预制轨道」不会被凭空造出来）。
7. `docs/package.py` 新增 `copy_common_root_files()`：打包时从 `dist\FvmTrack-v6.7.2-x64` 根带 `k1p.txt`、`k2p.txt`、`sjn.txt`、`生产信息.txt`、`防御卡背包.txt`、`junka_last.json`、`营地\`，并补一份 GBK 空 `预制列表\打卡.txt`。

**验证**：
- MSBuild Release|x64 通过（只有既有 warning）；exe `1837056` 字节、MD5 `0f4b30b33c602943e772c5e2138162f9`。
- 自检 [`_verify_p163.py`](../docs/_verify_p163.py) **20 PASS / 0 FAIL**。
- 功能测试（完整包副本 + PowerShell `--importtest`）：
  - `mask 100000`（仅标签层）`copied=82`：目标标签与旧包 `1\` 完全一致——`用户参数` 8 项（含 `地图.png` 与 3 个空目录）、`预制列表` 3 项、`附加程序` 3 项、主程序 `1-主程序.txt`；目标标签里没有 `k1p.txt`。
  - `mask 100001`（标签层 + 公共层）`copied=2292`：程序根出现 `k1p.txt`、`k2p.txt`、`营地\`、`用户参数` 22 项、`附加程序`。
- 打包：dist `21.8 MB`、zip `17.4 MB`。

**坑**：
- `--importtest` 的 mask 是 6 位字符串，第 1 位对应 `pick[0]`；`000001` 只开公共层，标签层要用 `100000`。

### 5.132 复制列表：副本的主程序改名为 <新名>-主程序.txt，旧式高级任务*.txt 一并清理（2026-11-12）

**背景**：Ctrl+点序号格复制标签后，「列表路径」显示成 `1副本1\用户参数\自制列表\高级任务0.txt`，与原件 `1\1-主程序.txt` 不一致。原因：`DuplicateList` 用 `CopyTree` 整目录复制，副本里还是 `1-主程序.txt`；`ResolveAdvancePath` 只认 `<标签名>-主程序.txt`（P70），找不到就回退到副本里从原件继承来的旧式 `用户参数\自制列表\高级任务0.txt`，保存时也会写回旧格式。

**改动**（`轨道执行器.cpp` 的 `DuplicateList`）：
1. `CopyTree` 之后把 `副本目录\<源名>-主程序.txt` 重命名为 `副本目录\<新名>-主程序.txt`，`.kill` 一起重命名。
2. 源标签是新格式时，删掉副本里残留的 `用户参数\自制列表\高级任务*.txt` 与 `.kill`，避免以后又回落旧格式。
3. 源标签本身是旧格式（没有 `-主程序.txt`）时不动，保持旧行为。

**验证**：
- MSBuild Release|x64 通过（只有既有 warning）。
- 自检 [`_verify_p164.py`](../docs/_verify_p164.py) **10 PASS / 0 FAIL**。
- 手工验证：Ctrl+点序号格复制 `1`，副本目录应生成 `1副本1-主程序.txt`，副本里不再有 `用户参数\自制列表\高级任务*.txt`，列表路径显示 `1副本1\1副本1-主程序.txt`。

### 5.133 标签改名：主程序文件与显示名同步改名；打开轨道/文件夹按当前标签定位（2026-11-12）

**背景**：改名后标签栏标题、列表路径里的主程序名都不跟着变，看起来像没改；打开其他标签的 `k1p.txt` 会跳到 `1\k1p.txt`。

**改动**（`轨道执行器.cpp`）：

1. `RenameConfigFolder` 改成返回 `bool`：源目录不存在、目标已存在、`MoveFileA` 失败都返回 `false`，失败写 `改名诊断.log` 并弹「改名失败：目标文件夹已存在或被占用」，不再静默返回后让内存和磁盘各说各话。
2. `RenameList` 在目录改名成功后，把 `<新目录>\<旧名>-主程序.txt` 改名成 `<新目录>\<新名>-主程序.txt`（`.kill` 一起）；`plot[list-1].advancePath` 里的 `<旧名>-主程序.txt` 同步替换；`g_listName` 如果还是旧文件夹名也一起更新。
3. `OpenTrack()` 与 `OpenTrackFolder()` 开头 `ConfigDirScope(curList + 1)`：按当前标签重新定位配置目录。根因是 `g_configDir` 为 `__declspec(thread)` 线程局部变量，切标签与打开轨道不在同一线程，打开轨道线程读到的是旧标签的目录。
4. 临时诊断日志只保留改名失败路径，成功路径不再写 `改名诊断.log`。

**验证**：
- MSBuild Release|x64 通过（只有既有 warning）。
- 自检 [`_verify_p165.py`](../docs/_verify_p165.py) **13 PASS / 0 FAIL**。
- 用户实测：改任意名字后主程序文件、列表路径、标签栏一起变；打开 `1副本1` 的 `k1p.txt` 不再跳到 `1\k1p.txt`。

### 5.134 2026-11-22 ～ 12-04 批次修复汇总（P167–P173b，详见 [改动总结_20261204.md](改动总结_20261204.md)）

**范围**：轨道执行器 6 项缺陷修复 + 1 项列表来源机制；综合截图工具归属复选框；运行包数据调整。

1. **P167** 根目录反复生成空 `*.txt.kill\`：`EnsureDirForFile()`（`轨道执行器.cpp:966`）对纯文件名直接返回；`ShiftKillRowsForInsert()`（`:43385`）补 `ConfigDirScope scope(list + 1);`。
2. **P168** 卡片归属改为「底层存序号、界面显示标签名」，标签改名不影响归属；新增 `PurgeBelongCards()`（`:46004`），`CloseList()` 删标签时连带删卡。工具侧 `ScanTagNames()`/`InitBelongChecks()`/`ReadBelongChecks()`（`综合截图工具.cpp:625/712/747`）动态复选框。
3. **P169** 删标签后二级密码段错位：`CloseList()` 前移 `plot[]` 并 `SaveParameter()`；**P169b** 把 `listNum = ScanConfigFolders();` 提到 `LoadParameter();` 之前。
4. **P170** 秒杀不关闭：`KillLocateStructural()`（`:42590`）导出候选时把 `best` 排到 `outHits[0]`，调用方跳过与主候选同地址的副本，避免同一地址打两次。
5. **P171** 大赛模式暂停变停止：`CheckSleep()`（`:13066`）的大赛分支区分 `PAUSE_TASK`，保持暂停。
6. **P172** 秒杀误打邻近指令导致卡尸体：只对 `imm` 与 `best` 相同的副本打补丁。
7. **P173** 列表来源标记 `@公共\` / `@私有\`：`LoadListFrom`（`:26434`）、`SaveListTo`（`:26710`）、`ViewTopInfo`（`:40603`）、`WM_DROPFILES`（`:49321`）等 8 处；**P173b** 把写死的 `listSrcMarkLen = 8` 改为 `strlen("@公共\\")`（GBK 下只有 6 字节，越界导致标记永不匹配）。

**验证**：`--listtest`、`--belongtest`、`--pictest` 三项自测通过；用户实测归属改名不丢、大赛暂停可继续、芥末日秒杀关闭、列表来源正确显示。
### 5.135 P174 QQ 机器人：输入账号自动回状态 + 远程启停（多机中心化）（2026-12-04）

**背景**：轨道部署在多台云电脑上（账号名全局唯一）。需求是在 QQ 里输入账号名就能看到该账号的轨道状态，并支持远程启动/暂停/继续/停止。一个 QQ 官方机器人（同一 AppID）只能有一个在线连接，因此不能每台机器各跑一个机器人。

**架构（一个中心 + 多个分支）**：

- 中心（HUB）= 其中一台云电脑，跑 `qqbot\main.py`（QQ 开放平台 WebSocket + HTTP 服务 :18080）。
- 分支 = 其余云电脑，只跑轨道执行器；执行器内置 WinHTTP 客户端，主动 `POST /report` 上报状态、`POST /cmd` 拉取指令、`POST /ack` 回执。无需装 Python、无需分支互通，只要能出网访问中心。

**改动（`轨道执行器.cpp`，全部为新增，未改任何已有函数签名）**：

1. `:12-13` 引入 `<winhttp.h>` 与 `winhttp.lib`。
2. `:43946` 起新增 P174 整块：`LoadQqConfig()`（读 `用户参数\文本\执行器参数.txt` 的 `QQ中心地址/QQ机器名/QQ上报令牌`，三项空则不启用）、`PublishStateSnapshot()`（UI 线程拼快照 JSON）、`QqQueueResult()`（任务线程把弹窗原文入队）、`ProcessQqCommands()`（UI 线程执行指令）、`QqLinkProc()`（后台线程收发行 HTTP）、`QqHttp()`、`StartQqLink()`/`StopQqLink()`。
3. `:36505` `StopAdvance()` 开头把结束文案交给 `QqQueueResult()`，QQ 回执与弹窗逐字一致。
4. `:49623-49624` 主循环 1 秒节拍里 `RefreshLocalStates()` 之后调 `PublishStateSnapshot()` + `ProcessQqCommands()`（不新增定时器，跟随日志链路实时更新）。
5. `:51977` 启动首帧 `RefreshLocalStates()` 之后 `StartQqLink()`；`:49687` `ExitActuator()` 里 `StopQqLink()`。
6. `QqHttp()` 用 `WINHTTP_ACCESS_TYPE_NO_PROXY`，避免云电脑系统代理劫持内网请求。

**新增目录 `qqbot\`（不进 VS 解决方案）**：`main.py`（零第三方依赖：`ThreadingHTTPServer` + 手写 WebSocket 客户端）、`config.json`、`start.bat`、`使用说明.txt`。

**配置**：

- 中心 `qqbot\config.json`：`appid`、`appsecret`、`token`（上报令牌）、`port`、`enable_qq`、白名单 `allow_user_openid`/`allow_group_openid`（空 = 允许所有人）。
- 每台 `用户参数\文本\执行器参数.txt`：`QQ中心地址=http://IP:18080`、`QQ机器名=云电脑A`、`QQ上报令牌=同一随机串`。
- 账号名 = 列表标签名（部署目录下的文件夹名，`GetListDisplayName` 返回）。

**指令**：`帮助`、`状态`/`全部`、`状态 账号`/`账号`、`启动|停止|暂停|继续 账号`、`启动|停止 全部`。

**验证**：

- MSBuild Release|x64 通过（补回源码 UTF-8 BOM 后 0 error）。
- 本机 HTTP 联调 9 项全过：上报 200、错误令牌 403、拉指令、格式化回复、下发 `1|k橘|start`、未知账号回列表、帮助、回执 200。
- `qqbot\main.py` 的 `do_POST` 先读 body 再鉴权，修复 403 时客户端 `WinError 10053`。

**已知限制**：空闲时状态不变（刻意，避免空转）；一个 AppID 只能一个 WS 连接，故只能一个中心；中心需公网可达（否则用 frp 等映射 18080）；指令为至少一次语义，`HandleCommandFor` 对重复启动幂等。

**待用户实测**：多台云电脑填中心地址后，QQ 里发 `状态` 验证；AppSecret 发布前建议在开放平台重置。
### 5.136 P175 覆盖安装包：空目录整体展开，已有目录只覆盖程序主体与公共预制（2026-12-04）

**背景**：发布一直靠整目录拷贝，原版安装包（`dist\轨道编辑器v6.8.1安装包.exe`）是全量解压覆盖，会把用户改过的列表、预制轨道、用户参数一起冲掉。这次做成「看目录状态决定行为」的安装包。

**结构**：沿用原版「PE 引导器 + 尾部直拼 zip」。引导器 `docs\installer_stub.cs` 用系统自带 csc 编译（7680 字节，.NET 4.8，零外部依赖），`docs\make_installer.py` 生成 `dist\轨道修改版-v0.11-更新包.exe`（13,385,676 字节，zip 2506 条目 / 13.4 MB）。

**行为判定（引导器）**：

1. 安装包所在目录除自身外为空 → **整体展开**（全新安装）：五个 exe、资源文件、附加程序、预制轨道、预制列表、用户参数、qqbot、使用说明。
2. 目录里已有 轨道执行器.exe / 预制列表 / 用户参数 → **覆盖升级**：只写白名单 `轨道执行器.exe`、`qqbot\{main.py,start.bat,使用说明.txt}`、`预制轨道\**`、`预制列表\**`；`qqbot\config.json` 已存在则跳过（保护 appsecret/token）；只覆盖不删除。
3. 覆盖前检测「轨道执行器」进程，在跑就弹窗要求先关闭；权限不足提示用管理员身份重跑。

**骨架来源**：exe 取 `dist\轨道修改版-v0.11`（骏卡充值 64,000 字节比 Release 的 62,976 新）；预制轨道（510）/ 预制列表（134）取 `dist\轨道修改版-v0.1-x64` 最新版；用户参数剔除 `文本\执行器参数.txt`（含二级密码）、`文本\大厅名调试.txt`（13.5 MB 调试日志）、`强化方案\记录信息.dat`、`*.kill`/`*.bak*`。

**验证**：端到端 27 项全 PASS——空目录 17 项（执行器大小、预制轨道 510 / 预制列表 134、附加程序/资源文件/用户参数、qqbot、未解出标签目录、无敏感文件、三个空目录齐全）；已有目录 10 项（执行器被覆盖、k橘 与用户参数原样、config.json 未被覆盖、旧文件保留、预制已解出、覆盖模式不展开附加程序）。

**已知**：空目录展开后没有 `执行器参数.txt`，执行器 `LoadParameter()` 走 `InitParameter()` 默认值；要用 QQ 上报需用户按 `qqbot\使用说明.txt` 自行填三行配置。

------

### 5.136b P175b 空目录事故修复（2026-12-04）

**问题**：用户把安装包放进空文件夹 `1231\` 双击后，执行器启动弹窗「缺少依赖文件（夹）：[附加程序\新文字]」。

**根因**：`zipfile` 只写文件条目、不写目录条目，而 `附加程序\新文字`、`用户参数\目标卡片`、`用户参数\自制轨道`、`用户参数\邮寄卡片`、`用户参数\邮寄物品` 都是 0 文件的空目录，全量解压后目录不存在，执行器依赖检查失败（路径见 `轨道执行器\轨道执行器.cpp:23493`，弹窗文案见 `轨道编辑器\轨道编辑器.cpp:8671`）。

**修复**：

1. `docs\make_installer.py` 改为目录感知：`add_tree()` 先写目录条目，`build_zip()` 对目录条目用 `ZipInfo(arcname)` + `external_attr = 0o40775 << 16 | 0x10` 写空目录；`verify()` 断言 `附加程序/新文字/`、`用户参数/目标卡片/`、`用户参数/自制轨道/` 必须在 zip 内。
2. `docs\installer_stub.cs` 的 `CopyTree()` 开头补缺失的空目录（只补 `Directory.GetFileSystemEntries(dir).Length == 0` 的目录），覆盖模式重跑也能补齐 `附加程序\新文字`。

**验证**：A 空目录 17 项、B 覆盖 10 项全 PASS；安装包 13,385,676 字节、2506 条目、预制轨道 510 / 预制列表 134。

**教训**：`zipfile` 不写空目录；凡依赖「目录存在」的程序，打包时必须显式写目录条目。

*（2026-12-04）*

------

### 5.136c P175c 标签 1 预置实体目录（2026-12-04）

**问题**：用户把安装包解到空目录后打开执行器，标签显示「1」，但目录里没有 `1\` 文件夹。

**根因**：`轨道执行器.cpp:5628` 的 `ScanConfigFolders()` 在 `用户参数\` 下找不到任何配置文件夹时，只把 `g_configFolders[0]` 兜底设成 `"1"`（`:5694`），**这个兜底只负责显示，不创建目录**；数据走 `ResolveAdvancePath()`（`:46613`）的旧回退分支，写进 `用户参数\自制列表\高级任务N.txt`。原版 v6.8.1 实测同样如此（空目录跑一次也没有 `1\`），所以不是安装包引入的回归。

**真正的问题**：安装包骨架取自 `dist\轨道修改版-v0.1-x64`，其 `用户参数\自制列表\` 里留着 5 个旧文件，其中 `高级任务0.txt`（1802 字节）是**带 14 个 openid 的真实旧列表**，被一起打进了安装包。原版安装包里该目录是空的。

**修复**（`docs\make_installer.py`）：

1. 预置 `1/1-主程序.txt`，模板取自 `用户参数\自制列表\高级任务1.txt`（672 字节空模板），让标签 1 解压后就有实体目录，`ResolveAdvancePath` 命中 `mainProbe`，数据落在 `1\`。
2. `add_tree()` 支持 `exclude_prefix`，剔除 `用户参数\自制列表\高级任务*.txt`（旧的平铺列表，含真实 openid）。
3. `build_zip()` 支持 bytes 条目；`total` 统计兼容 bytes。
4. `verify()` 断言 `1/1-主程序.txt` 必须在、旧平铺列表必须不在。

**验证**：解压后 `1\1-主程序.txt` 存在、`用户参数\自制列表` 为空；跑一次执行器后 `1\` 里出现 `1-主程序.txt`（832 字节）与 `自动备份`，`自制列表` 仍为空；端到端 26 项全 PASS。

*（2026-12-04）*

### 5.137 P176 总控台「QQ」按钮：三输入框配置面板（2026-12-04）

- 需求：把 QQ 机器人三项配置（中心地址 / 机器名 / 上报令牌）放到总控台，点「QQ」按钮弹出一个面板，一次显示三个可填写的输入框，填完保存并立即生效；不显示连接状态、不写帮助文本。
- 复用轨道自带的弹窗模块：`NewInputBox`（`轨道执行器\轨道执行器.cpp:11462`）用的是 Win32 对话框资源 + `DialogBoxParamA(GetModuleHandle(NULL), MAKEINTRESOURCE(IDD_INPUT), hWndActuator, InputProc, ...)`；新增同类资源 `IDD_QQCFG`（`轨道执行器\轨道执行器.rc`，300×118，三个 `LTEXT` + 三个 `EDITTEXT`，`IDC_QQ_HOST`/`IDC_QQ_MACHINE`/`IDC_QQ_TOKEN`），`resource.h` 加 `#define IDD_QQCFG 147` 与 `IDC_QQ_HOST 6000`、`IDC_QQ_MACHINE 6001`、`IDC_QQ_TOKEN 6002`。
- 代码：`struct QqConfigParam`、`INT_PTR CALLBACK QqConfigProc(...)`、`int NewQqConfigBox(char *host, int hostCapacity, char *machine, int machineCapacity, char *token, int tokenCapacity)`、`static void SaveQqConfigToFile(const char *host, const char *machine, const char *token)`、`void OpenQqConfigPanel()`；总控台全局按钮从 9 个扩到 10 个，第 10 个文字为「QQ」（`GetDashGlobalButtonRect` 的 `x = 12 + index * 104`）。
- 保存规则：只改 `用户参数\文本\执行器参数.txt` 里 `QQ中心地址=`、`QQ机器名=`、`QQ上报令牌=` 三行，其余行（`--高级任务N--`、二级密码等）逐字保留；三行缺失则追加；写临时文件后 `MoveFileExA(..., MOVEFILE_REPLACE_EXISTING)` 原子替换。
- 生效：保存后 `LoadQqConfig()` + `StopQqLink()` + `StartQqLink()`，无需重启执行器；取消（IDCANCEL）不写文件、不重启线程。
- 验证：`python docs/_rebuild.py` → `build ok`，产物 `轨道执行器\x64\Release\轨道执行器.exe` 1,867,776 字节；`python docs/make_installer.py` → `dist\轨道修改版-v0.11-更新包.exe` 13,385,311 字节（zip 13,377,119，2502 条目，校验通过）。
- 坑：新增函数第一次被插到 `NewInputBox` 的 `return` 之前（函数体内部），报 `C2146`/`C2065`；第二次把 `OpenQqConfigPanel` 插到 `DrawDashboardMenu()` 调用之前（仍在 `DrawDashboard` 内），报 `C2601`。规律：替换锚点必须把新代码放在锚点**之后**，不能放在锚点之前。

### 5.138 P176b 状态里的波次与火苗：哨兵值不该直接显示（2026-12-04）

- 现象：QQ 里回报「波次 101.0｜能量 8140%」。
- 原因一：`BuildStateJsonFor`（`轨道执行器\轨道执行器.cpp:42297`）直接 `sprintf_s(waveString, "%d.%d", state[task].wave, state[task].smallWave)`；而 `state[task].wave` 在关卡外/结算/翻牌时是内部哨兵 `waveOutOfLevel=100`、`waveGrade=101`、`waveFlip=102`、`waveNoImage=103`、`waveTower=104`、`wavePet=105`、`wavePeak=106`、`waveLoot=107`（`:6400-6407`），于是打印成 101.0。
- 原因二：`energy` 取的是 `work[task].energy[account]` 的火苗数值（`GetEnergyDigit` 读出的火苗数），不是百分比；`qqbot\main.py` 的 `format_one` 显示时多加了 `%`。
- 修复：
  1. `BuildStateJsonFor` 里用 `switch (state[task].wave)` 映射成「未进入关卡 / 战利品 / 结算 / 翻牌 / 无图像 / 魔塔选层 / 宠塔选层 / 巅峰对决」，默认 `第%d.%d波`，措辞与日志 `:41395-41424` 完全一致；
  2. `qqbot\main.py` 的 `format_one` 改为「任务 …｜关卡 …｜波次 <显示文本>｜进度 <percent>%｜火苗 <数字>」，波次本身以「第」开头时不再重复加「波次」前缀。
- 验证：`python docs/_rebuild.py` → `build ok`；`python -m py_compile qqbot/main.py` 通过；`python docs/make_installer.py` → `dist\轨道修改版-v0.11-更新包.exe` 13,386,659 字节，校验通过。

### 5.139 P176c QQ 上报排错日志（2026-12-04）

- 现象：更新后 QQ 里回「还没有任何云电脑上报过状态」，但分不清是没配置、执行器没启动、还是网络不通。
- 执行器侧：`StartQqLink()`（`轨道执行器\轨道执行器.cpp:44531`）未启用时写 `状态\QQ日志.txt` 一行「未启用：执行器参数.txt 里 QQ中心地址/QQ机器名/QQ上报令牌 没有配全」；启用时写「已启用：中心=… 机器名=… 令牌=已填/空」。`QqLinkProc` 里 `/report` 失败时首次和每 30 次写「上报失败（host），已连续失败 N 次」，恢复时写「上报恢复正常」。
- 中心侧：`qqbot\main.py` 的 `do_POST` 收到 `/report` 时按机器名 60 秒去重打印「收到上报：<机器>（N 个列表：…）」，直接显示在 HUB 控制台和 `日志.txt`。
- 验证：`python docs/_rebuild.py` → `build ok`（执行器 1,868,288 字节）；`python -m py_compile qqbot/main.py` 通过；安装包 `dist\轨道修改版-v0.11-更新包.exe` 13,387,106 字节。

### 5.140 P176g QQ 配置被 SaveParameter 抹掉：整体重写要保留未知字段（2026-12-04）

- 现象：总控台「QQ」面板填好三项，关掉执行器再开，面板又是空的，得重新输入一遍。
- 根因：`SaveParameter()`（`轨道执行器\轨道执行器.cpp:35960`）用 `fopen_s(&f, paramPath, "w")` **整体重写** `用户参数\文本\执行器参数.txt`，只写它认识的字段（缩放比例…高级任务段、普通任务段），**QQ 三项不在字段表里**。启动流程 `:50899-50912` 里 `LoadParameter(); … SaveParameter();` 一开机就重写一次，把上一轮保存的 QQ 配置当场抹掉；`StartQqLink()` 在 `:52219` 才读，读到的是空。
- 第二个隐患：`LoadQqConfig()`（`:44123`）和 `SaveQqConfigToFile()`（`:44206`）用相对路径 `用户参数\文本\执行器参数.txt`，而 `SaveParameter()` 用 `g_configRoot` 绝对路径；工作目录≠程序目录时两边读写的不是同一个文件。
- 修复：① `SaveParameter()` 重写前先把旧文件里的 QQ 三行捞进 `keepQqHost/keepQqMachine/keepQqToken`，`fclose(f)` 前原样写回（放文件末尾，普通任务段之后）；② `LoadQqConfig()` 与 `SaveQqConfigToFile()` 改用 `EnsureConfigRoot()` + `g_configRoot` 绝对路径。
- 验证：`docs\_verify_p176g.py` —— 往执行器参数.txt 注入三行 → 启动执行器 8 秒（走完整启动流程，必然调用 SaveParameter）→ 三行原样保留；`状态\QQ日志.txt` 出现「已启用：中心=101.201.120.152 机器名=TEST-P176G 令牌=已填」「快照已生成：688 字节，5 个列表」「上报成功：724 字节」。`python docs/_rebuild.py` → `build ok`，执行器 1,869,824 字节。
- 注意：验证时用机器名 `TEST-P176G` 向 hub 上报过一次，hub 内存里会短暂多出一台假机器，重启 qbot 服务即消失。
### 5.141 P176i 上报/轮询降到 10 秒 + 版本 v0.2（2026-12-05）

**节拍**
- `QqLinkProc` 的 `Sleep(1000)` 改为 `Sleep(10000)`，并去掉「两轮上报一次」（`round % 2`）的计数，现在每 10 秒一轮：上报快照 → 拉指令 → 回 ack。
- `/report` 由 2 秒变 10 秒、`/cmd` 由 1 秒变 10 秒（用户要求）。流量从约 25Kbit/s 降到约 1.5KB/10s（月约 390MB），代价是指令最多 10 秒后才执行。

**版本**
- 新增干净部署目录 `dist\轨道修改版-v0.2`：从 `dist\轨道修改版-v0.11` 复制，剔除 `状态/执行记录/自动备份/报错信息`、账号标签目录（k橘/二哈/星唐/王小兆/香风）、`*.bak-*`/`*.kill`、`秒杀日志.txt`/`总控台.ini` 等运行期文件，以及 `用户参数\文本\执行器参数.txt`、`大厅名调试.txt`、`名字截取调试.txt`、`强化方案\记录信息.dat`（共 2431 个文件、21MB）。
- `docs\make_installer.py`：`DEPLOY` 指向 v0.2、`OUT` 改为 `轨道修改版-v0.2-更新包.exe`；`docs\package.py`：`NAME` 改为 `轨道修改版-v0.2-x64`、README 中的安装包名同步。
- 新安装包 `dist\轨道修改版-v0.2-更新包.exe` 13,388,132 字节、2502 条目、校验通过；空目录静默安装实测：五个关键路径齐全、执行器 1,870,336 字节、无 `执行记录`。

**踩坑**
- 验证脚本最初把目标目录当第二个参数传给安装包（`installer.exe /quiet <dir>`），但引导器 `Main` 的目标目录是 `Path.GetDirectoryName(exePath)`（安装包所在目录），参数被忽略，结果装进了 `dist\` 根目录，产生 `1/qqbot/用户参数/资源文件/附加程序/预制列表/预制轨道` 七个目录——已全部删除。**正确测法是先把安装包复制进目标文件夹再运行**（与用户真实用法一致）。


### 5.142 选关自动填写推荐秒杀时间（2026-12-09）

- 从已填写的 Excel 按任务类型与关卡编号导入 508 条预设。舂臼日为 500，圣代为 2000。
- 任务类型选择导致默认关卡变化时，也走同一条填值流程。打开列表、取消选关或重复选择当前关卡时保留手动值。
- 保存时沿用任务行与 .kill 侧文件。写入稀疏侧文件时保留未覆盖行的列表值，绝对路径的侧文件写在列表旁。


### 5.143 标准版与高级列表嵌套（2026-12-09）

- 新增任务「标准版」。右键关卡或 1P 轨道格打开当前窗口的标准版列表，首次创建 23 条固定任务和独立跨服子列表。
- 主刷图第 17 列填 - 查推荐时间，填整数保留手动值。勇士第 5、6 项的最后两列分别保存 1P 和 2P 次数，运行时先共刷再补跑。战斗轨道按窗口定位，公会沿用预制轨道。
- 子列表分层记录轮数、时间条件和插入范围。启动前检查路径、参与账号和循环引用，运行结束或刹停时回收临时任务。标准版跨服在 18:58 起不再开新一轮。
- 总控台按主列表有无标准版决定窗口能否参加批量修改，仅写主刷图关卡与次数。


### 5.144 标准版改为执行器内编辑（2026-12-09）

- 右键进入当前窗口的标准版任务表，沿用退出到主列表的导航。固定 23 行，编辑页允许勾选、修改可调关卡和次数，勇士的局数列分开保存 1P 与 2P 的值。
- 使用标准版的读写函数保留勇士双号次数和主刷图推荐时间开关，手动时间直接保存在标准版任务行。
- 总控台更新已打开的标准版时同步当前编辑页的主刷图行。右键放卡轨道使用当前窗口的实际 k1p.txt 与 k2p.txt。


### 5.145 标准版 24 行及执行前格式限制（2026-12-09）

- 勇士使用单一局数，按卡组确定参与账号。主列表标准版的轨道格显示 -，右键仍进入编辑页。
- 单164 增加一条独立的固定任务，默认关闭。可识别的旧 23 行保留原局数和卡组，仅补一行并写回新格式。
- 执行前严格检查参数列、固定行序、关卡、局数和卡组。失败时以任务行号提示，并终止本次启动。


### 5.146 标准版锁定默认勾选（2026-12-09）

- 标准版首次打开默认锁定，旧文件此前强制写的锁定=0 不作为用户设置。新保存的编辑锁状态随当前窗口的标准版配置持久化。
- 右上角按钮可解锁和重新锁定。锁定时可勾选任务，解锁后可以改行内参数。固定 24 行的结构限制始终生效，总控台批改保存时保留锁定状态。


### 5.147 标准版批改单窗口（2026-12-09）

- 总控台批改弹窗左侧保留窗口勾选，并加入全部勾选。全选、全取消只作用于有标准版的窗口。
- 右侧模块、关卡、次数三列联动。换模块即清空原关卡；次数可选 45、70，默认 70，也可手填 1~9999。
- 应用前校验所选窗口和关卡，只用既有批改入口写主刷图，下次启动生效。


### 5.148 标准版批改紧凑布局（2026-12-09）

- 左侧窗口改成可滚动勾选列表。未配置标准版的窗口置灰，禁止勾选，全选跳过这些项。
- 次数改为同一控件内可选择、可直接填写的下拉框，保留 45、70 两档。收窄窗口，保留关卡联动和主刷图保存逻辑。


### 5.149 标准版批改三栏对齐（2026-12-09）

- 批改弹窗收窄为三栏。中间选择模块，右侧为关卡列表和下方的次数输入框。模块和窗口列表的底边按次数框的实际高度对齐。


### 5.150 标准版批改预览和原地应用（2026-12-09）

- 左侧表格显示窗口、当前主刷图和次数，保留原有勾选与置灰规则。预览只读，即使遇到旧 23 行格式也不会触发写回。
- 应用只保存所选窗口的主刷图，原地重读并刷新表格，保留有效勾选。关闭只结束弹窗。

### 5.151 QQ 主刷图批改、即时状态和错误告警（2026-12-09）

- 总控台入口改称「标准」。QQ 可按主机和窗口修改标准版主刷图，两个范围均支持「全部」，主机为「全部」时省略窗口。执行器以短名和关卡全称表定位模块和关卡，再调用总控台共用的保存接口。
- 执行器启动时上报，之后每 10 分钟一次。中心用命令长轮询判断新版执行器是否在线，状态命令通过请求编号触发并等待新报告。主刷图批改按窗口返回带编号的执行回执。
- 定时和按需上报共用错误事件队列。中心按机器和事件编号去重，待发告警写入本机 SQLite，发往配置的群 OpenID，失败时重试。

### 5.152 列表索引、自定卡槽和统一发行构建（2026-12-09）

- 新列表先写入独立主程序文件，再更新窗口索引。删除完成后再保存大厅名和顺序，避免重建已删除目录。修正总控台序号编辑入口与表头排序键，增删时同步自定义序号和拖动顺序。
- 自定卡槽按任务所属列表读取。私有和公共可以使用相同优先级。选卡先跨页检查私有候选，再对未识别的卡片检查公共候选。截图工具按所选目录管理截图。旧归属可以用迁移脚本预览并备份迁移。
- ZIP 和安装 EXE 共用干净的发布暂存目录。校验内嵌文件、版本一致性及运行数据排除规则。覆盖安装只检查目标目录的进程占用，并保留既有打卡列表和 QQ 配置。Win7 识别模板缺失的三个符号采用现有通用符号图。

### 5.153 总控台序号查重和工具栏精简（2026-12-09）

- 序号修改拒绝其他列表已经占用的值，并提示「该序号已被占用」。新增和复制列表使用空闲序号。已存在的重复值由用户按需要重排。
- 移除总控台的清理错误和导入配置入口。错误流继续显示，清理日志只处理磁盘文件。绘制和点击共用同一套工具栏按钮编号。

### 5.154 标准版高级刷图表（2026-12-09）

- 总控台「标准」增加「高级」，以首个勾选窗口的刷图表为起点，支持添加、更新、删除和调整顺序。保存后向勾选窗口应用整段刷图。单行批改和 QQ 改主图更新第一行。
- 标准版按双倍卡 ×2、一个或多个刷图行、双倍卡 ×1 的顺序执行。两条用卡的数量固定，星期与勾选状态按各行保存。其他任务保留原固定顺序。
- 兼容旧 23 行和 24 行文件。保留旧主图、局数、推荐时间、编辑锁与用卡选项，首次读取旧文件时写入新格式。批改预览只读。启动前同时检查刷图段、固定任务、参与账号和列表剩余容量。

### 5.155 总控台勾选列表间隔启动（2026-12-09）

- 「启动勾选」移到原「全部开始」的位置，合并为一个入口。手动和定时启动按列表序号排队，首项立即启动，之后每隔至少 30 秒发起下一项。
- 排队期间取配置文件夹名查找列表，跳过已经取消勾选、关闭、删除或已启动的列表。重复触发不重新排队，「全部停止」清空等待队列。

### 5.156 QQ 勾选启动与刷图表（2026-12-09）

- QQ「启动 勾选」和「启动 全部」按主机提交一次，使用总控台和定时启动共用的 30 秒队列。保留单窗口启动；支持取消等待队列的「停止 全部」。
- QQ 统一使用「刷图」，输入单行或以逗号分隔的多行。执行器解析所有关卡和次数后调用标准版高级表格的保存逻辑，替换两条双倍卡之间的完整刷图表。按主机与窗口返回结果。
- 拉取命令时额外上报刷图和队列能力。中心识别仍使用旧执行器的窗口并提示升级，旧版本的即时状态和单窗口命令沿用原协议。

### 5.157 复制任务原生弹窗（2026-12-09）

- 「复制到」使用原生弹窗和可滚动表格，显示目标列表、已有任务和待复制数，保留覆盖、追加和取消。手绘面板及坐标判定移除。
- 明确选定目标后允许确认。正在运行的目标禁止写入，追加前检查剩余容量，仍通过原列表保存和备份流程落盘。

### 5.158 列表独立账号参数（2026-12-09）

- 1P、2P 服务器和二级密码随列表目录保存。设置弹窗固定原列表和账号槽位，独立文件原子替换。公共参数继续保存公共设置和 QQ 配置。
- 首次读取旧配置时备份原文件。使用旧普通任务段内的大厅名与列表私有大厅名做双向唯一匹配。归属无法确定时记录列表名，保留备份以便核对。
- 复制整个列表后按文件夹名重新映射内存槽位。原列表保留账号参数与大厅绑定，副本保存空白账号参数，发布包排除此文件和旧参数备份。

### 5.159 原生 Windows 自解压更新包（2026-12-09）

- 对照原轨道编辑器 v6.8.1 的原生 PE 与尾部 ZIP 结构，发布脚本改用 C++ x64 引导器。使用固定版本 Miniz 3.1.2 验证和解压 ZIP，许可证随包发布。
- 从内嵌 ZIP 直接解压到目标目录里的独立暂存区。保留全新与覆盖两种模式；覆盖保护已有用户文件，失败回滚已替换文件。
- 目标目录内的待替换程序正在运行时返回错误。/quiet 模式以退出码报告失败，并在目标目录写安装错误日志。

### 5.160 QQ 刷图表只读预览（2026-12-09）

- 刷图命令支持指定主机和窗口、单主机全部窗口或所有在线主机的只读查询。主机名可忽略大小写匹配。
- 执行器只读已保存刷图表，不改写旧格式。标准版文件尚未生成时预览默认刷图。回执保留所有刷图行，QQ 按窗口分组逐行显示，超长回复按完整行分页。
- 执行器单独声明预览能力，中心对缺少预览能力的旧版执行器提示升级。修改刷图、间隔启停和状态查询沿用各自的现有协议。

### 5.161 QQ 预览命令简化（2026-12-09）

- QQ 直接使用「预览」。只填主机名时查看该主机所有标准版窗口，指定窗口或所有主机的查询沿用同一预览协议。
- 帮助和下一页提示使用新写法，旧预览入口保留兼容。执行器的预览协议保持一致。

### 5.162 新版房间卡组翻页（2026-12-09）

- 房间按 1～6、7～12、13～18 分三页。点击左侧绿三角后根据页签数字识别页码，用选中页签的底色校验目标组。
- 卡组点击改到文字区，避免旧坐标在卡组 1 已选中时打开名称弹窗。每个账号独立截图，翻页或选组超时走现有任务错误处理。
- 标准版和高级任务的战斗卡组列扩到 18，特殊任务的参与开关保持 0/1。旧版单页房间继续可选 1～6。原有大赛和公会预制列表的 1～6 偏移保留原来的循环规则。

### 5.163 修复自定卡槽候选图缺少卡名（2026-12-09）

- 自定卡槽加载器把图片、名称和优先级一起写入调用方提供的记录。修复自动带卡和深度检查读取独立缓存时有图却找不到同名卡。
- 用两张不同的海星图片覆盖同名合并、单独读取标签图和单独读取公共图。自测在加载资源和打开窗口前运行。

### 5.164 修复自动带卡使用全局图库比图（2026-12-09）

- 候选编号和像素匹配统一使用本任务的自定卡槽图库，按编号取核心图像，同步检查候选范围与绑定要求。
- 回归自测把任务图库中的海星和木盘子与全局图库的同编号图片交叉布置，分别核对标签候选、公共候选及允许未绑定时的识别结果。

### 5.165 GitHub 自动更新及安装目录升级（2026-12-09）

- 统一程序发布版本与包名，由 GitHub Releases 分发签名清单及安装包。更新以当前用户签名密钥的公钥验证，按签名中的版本、文件大小和哈希校验下载。
- 总控等任务及待启动队列空闲后退出，更新进程先在同级暂存目录安装。保留当前配置和用户改过的预制轨道，确认新版完成资源加载后结束升级，失败则恢复上一版。
- 本机 dist 下按版本命名的安装目录随升级改名。发布及本机验证步骤记录在根目录的《工作流程》。

### 5.166 首次启动更新公告（2026-12-09）

- 打包时将发布版本与公告正文写入同一份 UTF-8 资源，全新安装和覆盖升级均带公告。
- 执行器完成资源加载并报告启动成功后显示公告。已读标记按安装目录和版本保存，同一版本重新启动或覆盖时无需再次确认。
- 回归覆盖全新安装、同版覆盖和自动更新后弹窗。自动更新在弹窗打开时已完成启动确认。

### 5.167 自动带卡、旧图库迁移与任务列表交互修复（2026-12-10）

- 带卡在同一趟扫描内比较标签和公共候选。标签优先于公共，重定位引用本轮扫描记录和实际滚动条。
- 自定卡槽恢复多标签归属。旧归属在原生覆盖安装时迁移，发生冲突时保留原图并记录原因。
- 标准版跨服按高级列表任务类型接入原有条件弹窗。卡组数字区区分单击交换和双击输入。
- 编辑器及执行器读取轨道版本头后继续解析正文。发布版本更新为 v0.12.1。

### 5.168 更新确认、公会任务资源及标准版轨道（2026-12-10）

- 已签名的新版清单触发确认。确认后下载并显示进度，下载内容校验后等待任务空闲完成切换。
- 以 k橘 的公会任务列表和轨道作为发布资源，根据列表生成覆盖清单。生命之水保留占位。
- v0.12.2 跨版本安装只有一个标签的旧版时，重置该标签的用户参数，失败时恢复原目录。
- 标准版运行时显示轨道文件名。右键打开时从公共目录复制缺失的 k1p 或 k2p 到当前标签。

### 5.169 房间卡组未选中时主动点击（2026-12-10）

- 卡组页码识别与选中列识别分开。确认目标页后，即使没有浅蓝色选中标记也主动选卡组。
- 点击后等画面确认。超时重新截图，仍在目标页且尚未选中时只补点一次。
- 使用现场中断截图自测未选中状态，模拟首点成功、补点成功、持续超时、离页和迟到反馈。
