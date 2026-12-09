# FvmTrack 改造清单（INVENTORY）

> 所有条目均可用文末的 grep 命令**原样复现**。
> 行号基于 v6.7.2 基线（改造后必然漂移，以函数名 + 唯一字符串为准，见 skill 8.8）。

---

## 1. 全局命名内核对象清单（skill 5.6）

### 1.1 实测：本项目几乎不用命名对象

```
$ grep -rn "CreateMutex\|CreateEvent\|CreateSemaphore\|CreateFileMapping" --include=*.cpp --include=*.h .
```

| # | 位置 | 调用 | 名字 | 分类 |
|---|---|---|---|---|
| 1 | `轨道执行器/轨道执行器.cpp:36569` | `CreateMutexA(NULL,FALSE,mutexName)` | `ACTUATOR_<所在文件夹名>` | **G**（全局唯一/实例目录唯一） |
| 2–17 | `轨道执行器/轨道执行器.cpp:36709-36727` | `CreateMutexA(NULL,FALSE,NULL)` ×15 + `plot[list].hMutexRefreshLog` ×5 | **NULL=匿名** | **I**（进程内，天然实例隔离） |
| 18 | `轨道编辑器/轨道编辑器.cpp` | `CreateMutex(NULL,FALSE,"FORBID_REPEAT_EDITOR")` | `FORBID_REPEAT_EDITOR` | 不属于执行器改造范围，**只登记不动** |

**结论**：`CreateEvent` / `CreateSemaphore` / `CreateFileMapping` 全仓 **0 处**。

- **不需要**像 skill.txt 8.1 预设的那样把 15 个锁改名为 `_I{id}` —— 它们是匿名锁，天然按进程隔离。
- **唯一**要改的是 #1：`CheckMultipleRunning` 改为按 `--instance-id` 判定（不同 ID 允许共存）。
- 本项目**新增命名内核对象数 = 0**。IPC 用 `WM_COPYDATA`（不创建内核对象），大块数据用文件。

### 1.2 匿名锁与其保护对象

| 变量 | 保护 | 变量 | 保护 |
|---|---|---|---|
| `hMutexLoot` | 战利品统计 | `hMutexEnterServer` | 进服 |
| `hMutexProp` | 道具/卡片库 | `hMutexCharge` | 日氪 |
| `hMutexInvitation` | 邀请 | `hMutexLevel` | 等级信息 |
| `hMutexUserImage` | 用户截图 | `hMutexSolveVerify` | 验证识别 |
| `hMutexSaveParameter` | 参数写盘 | `hMutexReleaseVerify` | 验证输入 |
| `hMutexLoadList` / `hMutexSaveList` | 列表读写 | `hMutexStart` | 任务启动 |
| `hMutexTrack` | 轨道读取 | `plot[list].hMutexRefreshLog` | 刷新日志 |
| `hMutexTray` | 承载轨道 | `hMutexData` | 强化历史 |

> 这些锁跨进程"保护"的其实是**文件**。P2 只要 `--data-root` 隔离到位，锁语义自动成立。

---

## 2. 路径字面量清单（skill 5.4 / P2）

### 2.1 按文件统计（字面量出现次数）

| 文件 | `用户参数\` | `附加程序\` | 权威性 |
|---|---|---|---|
| `track.h` | 1 | 0 | 低（共享头，尽量不动） |
| `轨道执行器/轨道执行器.cpp` | **57** | **81** | 主战场 |
| `轨道编辑器/轨道编辑器.cpp` | 8 | 3 | 不改造 |
| `轨道模拟器/轨道模拟器.cpp` | 0 | 0 | 不改造 |
| `综合截图工具/综合截图工具.cpp` | 0 | 1 | 不改造 |

### 2.2 执行器内一级前缀分布

| 次数 | 前缀 | 归属 | 处理 |
|---|---|---|---|
| 81 | `附加程序` | 只读共享 | `SharedPath()` |
| 56 | `用户参数` | **混合**，需二次分流 | 见 2.3 |
| 16 | `预制轨道` | 只读共享 | `SharedPath()` |
| 9 | `自动备份` | 实例私有 | `DataPath()` |
| 8 | `预制列表` | 只读共享 | `SharedPath()` |
| 6 | `报错信息` | 实例私有 | `DataPath()` |
| 5 | `执行记录` | 实例私有 | `DataPath()` |
| 5 | `合成` | 实例私有 | `DataPath()` |
| 3 | `资源文件` | 只读共享 | `SharedPath()` |
| 3 | `战利品统计` | 实例私有 | `DataPath()` |
| 3 | `动态验证` | 程序目录（随 exe） | 不改，靠 junction |

### 2.3 `用户参数\` 的二次分流（唯一有风险的分类）

| 子路径 | 归属 | 理由 |
|---|---|---|
| `用户参数\文本\执行器参数.txt` | 实例私有 | 每实例的缩放/延迟/放卡速度可不同 |
| `用户参数\文本\模拟器*.txt`、`编辑器参数.txt` | 不涉及（其它程序） | 执行器不读 |
| `用户参数\自制列表\高级任务%d.txt` | 实例私有 | 每实例独立列表 |
| `用户参数\强化方案\`、`用户参数\宝石方案\` | 实例私有（读） | 跟随实例配置；文件本身可由 Shell 从 shared 拷贝初始化 |
| `用户参数\地图.png`、`用户参数\图片\`、`用户参数\卡槽\` | 实例私有（截图产物） | `UpdateUserShot` 落盘处，**必须隔离**，否则两实例截图互覆盖（P7 隔离验收项） |
| `用户参数\文本\关卡全称表.txt`、`普通关卡.txt`、`公会任务顺序表.txt`、`情侣任务顺序表.txt`、`进度条颜色.txt`、`鼠头颜色.txt`、`龙图.txt`、`大赛*` | 只读共享 | 全实例同一份，P7 要求"只读目录零写入" |

**策略**：先做 junction 兜底（`instances\{id}\附加程序` → `shared\附加程序` 等），
再替换**可写**前缀（`自动备份`、`报错信息`、`执行记录`、`合成`、`战利品统计`、`用户参数`）。
`用户参数\` 由于混合，替换时用 `DataPath()` 统一走实例目录，由 Shell 在创建实例时把
只读子项从 `shared\用户参数\` **拷贝**（不是 junction，因为这些子项与可写项同父目录）。

> 拷贝成本：`关卡全称表` 等文本合计 < 200 KB，一次性拷贝可接受；`地图.png` 等截图产物本就在实例目录内。

---

## 3. `mode` 引用清单（P1 的精确改动面）

`mode`：`int mode = 1;`（`轨道执行器.cpp:3588`），`1=普通任务`，`2=高级任务`。

| 行号 | 所在函数 | 语义 | P1 处理 |
|---|---|---|---|
| 3588 | 全局 | 声明，默认 1 | 默认改 **2** |
| 3589 | 全局 | `initialMode`（启动模式，用户可配） | 读取后**强制 2** |
| 32260 | `GetArea` | 普通任务：启动/隐藏1/隐藏2 命中 → `10+task` `20+task` `30+task` | 分支不可达（mode 恒 2） |
| 32276 | `GetArea` | 高级任务：`15/25/35/95` + `buttonArea[1]` | 保留 |
| 32309 | `RegisterAllButtons` | `for (int mode = 1; mode <= 2; mode++)` 注册缩放按钮 | 保留（两份都注册，无副作用） |
| 32434 | `GetPreviewArea`（预览命中） | 普通任务账号头像预览 | 不可达 |
| 32443 | 同上 | 高级任务列表行预览 | 保留 |
| 32518 | `GetTip`（悬浮提示） | 普通任务提示文案 | 不可达 |
| 32542 | 同上 | 高级任务提示文案 | 保留 |
| 32581 | `ViewTopInfo` | 顶部信息只有高级任务显示列表路径 | 保留 |
| 33652 | `ViewSetting` | 普通任务右侧设置 8 行（翻牌/背包满/经验满/补阵强度） | 保留但不可达 |
| 33686 | `ViewSetting` | 高级任务右侧设置 5 行（自动刷新/加速/一键配轨/检查任务） | 保留 |
| 33725 | `ViewMode` | 两个标签"普通任务/高级任务" —— **这就是左下角的模式切换按钮** | **P1 改为只画"高级任务"一个** |
| 34596 | `ShotActuator` | 截图时临时切 mode 抓两个界面 | 保留（高级任务分支仍需要） |
| 34602 / 34608 / 34611 | 同上 | 临时赋值 | 保留 |
| 34974 | `EditAdvance` | `area==1` → `mode=1; return;` 切到普通任务 | **P1 删除这段跳转** |
| 35510 | `EditParameter` | `area==2` → `mode=2; return;` | 函数整体不可达 |
| 35805 | `ActuatorProc`（拖放） | 普通任务只接受轨道文件 | 不可达 |
| 35825 | 同上 | 高级任务接受轨道/列表/签到轨道 | 保留 |
| 36650 | `main` | `argc>1` 且文件类型为列表 → `mode=2` | 保留 |
| 36809/36811 | `main` | 模态循环 `if(mode==1) EditParameter(); else if(mode==2) EditAdvance();` | **P1 改为只调 `EditAdvance()`** |

**模式切换按钮的命中区**在 `GetArea`（`轨道执行器.cpp:32251-32256`）：

```cpp
if (x >= modeX && x < modeX + modeWidth && y >= modeY && y < modeY + 2 * modeHeight) {
    int n = (y - modeY) / modeHeight;
    return 1 + n;   // 上半=1(普通) 下半=2(高级)
}
```

P1 改为：`y` 落在上半时**返回 0（无效点击）**，下半返回 2。

---

## 4. 普通任务触点清单（P1 只做不可达，P6 才物理删除）

| 类别 | 符号 | 位置 | P1 动作 |
|---|---|---|---|
| 主循环 | `while(true) if(mode==1) EditParameter(); else if(mode==2) EditAdvance();` | `main` `:36809` | 只留 `EditAdvance()` |
| 界面循环 | `void EditParameter()` | `:35492`（约 260 行） | 保留不调用 |
| 面板绘制 | `void ViewParameter()` | `:33165` | 保留不调用 |
| 重绘 | `void RepaintParameter()` | `:34165` | 保留不调用（`ShotActuator` 仍可能调 → 见下） |
| 启动按钮 | `EditParameter` 内 `area/10==1` → `CreateThread(StartTask,(void*)task)` | `:35520` | 随循环一起不可达 |
| 可运行判定 | `int IsParamRunnable(int task, bool isDualTask=false)` | `:19381` | 保留（普通任务专用） |
| 按钮注册 | `buttonParameter[0]`（1000+）、`buttonState[0]`（1012+）、`2000+/3000+/4000+/5000+/6000+/7000+` | `:32320-32360` 左右 | 保留注册（模式 1 命中分支不可达；删除注册会连带动 `buttonArea[0]` 语义，P6 再清） |
| 参数解析 | `LoadParameter` 的"普通任务"段 | `:32803` 内，标题 `--普通任务--` 之后 | **跳过解析**（读到即丢弃，保证旧参数文件不报错） |
| 参数保存 | `SaveParameter` 的 `for(task=0;IsNormal(task);task++)` | `:30298` 内 | 保留（写出空段，兼容旧文件读入） |
| 启动模式 | `initialMode` 读取 + 设置对话框下拉框 `ComboBox_SetCurSel(hCombo, initialMode-1)` | `:4168`、`:4219`、`:30321` | 读取后强制 2 |
| 状态灯 | `ResetState`/`UpdateState` 对普通任务的处理 | `:19360` / `:8468` | 保留（`state[0..4]` 仍存在但不显示） |

### 4.1 **重要更正**：`StartList` 不是普通任务调度入口

`skill.txt` 第 6 节 P1 第 4 条写"`StartList(31940)`：普通列表调度入口短路返回"，
**与代码不符**。实测：

```cpp
// 轨道执行器.cpp:31948
// 【任务线程】开始高级任务序列
DWORD __stdcall StartList(void *vpList)
```

它是**高级任务**执行线程，由 `StartAdvance(list)`（`:32208`）`CreateThread` 启动，
再在内部 `StartQuest` → `StartTask`。**绝对不能短路**。

普通任务的调度根本没有独立函数：`EditParameter` 的启动按钮直接
`CreateThread(StartTask, (void*)task)`，`task` ∈ `[0, taskNum)`。

**因此 P1 的"短路"改为**：普通任务的唯一入口是 `EditParameter`，把它变成不可达即完成下线，
无需在任何"调度函数"里加 early-return。（引擎 `StartTask` 完全不动 —— 符合 skill 第 4.2 条。）

---

## 5. 高级任务链路（不可破坏，P1/P2 都要复测）

```
EditAdvance (:34956)                    ← UI 主循环（高级任务）
  └─ UpdateList / LoadList / SaveList / CheckListAndReport ...
  └─ 启动按钮 area==15 → StartAdvance(list) (:32208)
       └─ CreateThread(StartList, list) (:31948)     ← 高级任务序列线程
            └─ for order in advance[0..advanceNum):
                 StartQuest(list, order) (:30954)
                   └─ CreateThread(StartTask, task) ×1~2   ← 引擎，不改
                        └─ EnterLevel → 放卡循环 → GetCombatInfo ...
                 FinishAdvance (:31171) / StopAdvance (:30850)
```

- `GetTask(list)` 把 list(0..4) 映射成 task(5..9)（`task = list + taskNum`）。
- `IsNormal(task)` = `task < taskNum`；`IsAdvance(task)` = `task >= taskNum`。
  这解释了为什么"普通/高级"共用 `work[]`/`state[]`：靠 task 编号区分。

---

## 6. P4 状态采集挂钩点

| 数据 | 来源 | 位置 |
|---|---|---|
| 当前任务/关卡名 | `plot[list].playingAdvance->type/level` | `StartQuest` |
| 波次/小波 | `work[task].wave` / `work[task].smallWave` | `GetCombatInfo` 每帧更新 |
| 能量 | `work[task].energy[account]` | `ReadExclusiveInfo` |
| 局数 | `state[task].games` / `maxGames` | `UpdateState` `:8468` |
| 进度 | `plot[list].playingOrder` / `advanceNum` | `StartList` 循环 |
| 最近错误 | `ReportError(task,account,errorType,errorString,stopLevel,refreshAccount)` `:8312` | 末尾挂钩 |
| 暂停态 | `plot[list].isPaused` / `isPaused_Confirm` | `StartQuest` 等待处 |
| 窗口句柄 | `hWndActuator` | `main` |

采集线程：**新增一个 1 Hz 的 `StateReporter` 线程**（`CreateThread`，`Sleep(1000)` 轮询这些全局量）。
不新建事件、不用定时器消息 —— 与现有 `MonitorThread` 风格一致，不引入第二套线程模型（skill 4.4：
这里说的是"不引入第二套线程模型"，指的是不要用线程池/异步框架；一个 `Sleep` 轮询线程与现有
`LoadAndUpdate`/`MonitorProc` 同构，属同一种模型）。

---

## 7. 复现命令

```bash
cd FvmTrack-main

# 1) 内核对象清单
grep -rn "CreateMutex\|CreateEvent\|CreateSemaphore\|CreateFileMapping" --include=*.cpp --include=*.h .

# 2) 路径字面量
for f in track.h 轨道执行器/轨道执行器.cpp 轨道编辑器/轨道编辑器.cpp \
         轨道模拟器/轨道模拟器.cpp 综合截图工具/综合截图工具.cpp; do
  echo "$f $(grep -c '用户参数\\' "$f") $(grep -c '附加程序\\' "$f")"
done
cd 轨道执行器
grep -o '"[^"]*\\[^"]*"' 轨道执行器.cpp | sed 's/^"//' | awk -F'\\\\' '{print $1}' \
  | sort | uniq -c | sort -rn | head -25

# 3) mode 引用
grep -n "mode == 1\|mode == 2\|mode = 1\|mode = 2" 轨道执行器.cpp

# 4) 普通任务触点
grep -n "IsNormal" 轨道执行器.cpp
grep -n "^void EditParameter\|^void ViewParameter\|^void RepaintParameter\|^int IsParamRunnable" 轨道执行器.cpp

# 5) 高级任务链路
grep -n "^DWORD __stdcall StartList\|^void StartAdvance\|^void StartQuest\|^DWORD __stdcall StartTask\|^void FinishAdvance\|^void StopAdvance" 轨道执行器.cpp
```
