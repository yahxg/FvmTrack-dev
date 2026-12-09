# FvmTrack IPC 协议（IPC）

> 传输：`WM_COPYDATA`（小消息）+ 文件（大负载）。双方都是 Win32 窗口过程，无中间件。
> 设计目标：**单条 < 8 KB、同步发送不阻塞 UI 超过 200 ms、解析失败绝不崩溃**。

---

## 1. 通道

| 方向 | 载体 | 端点 |
|---|---|---|
| 子进程 → Shell | `SendMessageTimeout(shellHwnd, WM_COPYDATA, (WPARAM)childHwnd, (LPARAM)&cds)` | Shell 主窗口 |
| Shell → 子进程 | `SendMessageTimeout(childHwnd, WM_COPYDATA, (WPARAM)shellHwnd, (LPARAM)&cds)` | 执行器窗口（`EasyXWnd`） |
| 大负载 | 子进程写 `instances\{id}\share\<name>`，消息里只放相对路径 | — |

```cpp
// 发送方（两端相同）
bool SendIpc(HWND hwndTo, HWND hwndFrom, const char *json) {
    COPYDATASTRUCT cds = {};
    cds.dwData = 0x46564D54;          // 'FVMT' 魔数，用于区分 detect.exe 的 WM_COPYDATA
    cds.cbData = (DWORD)strlen(json) + 1;
    cds.lpData = (void *)json;
    DWORD_PTR result = 0;
    LRESULT ok = SendMessageTimeout(hwndTo, WM_COPYDATA, (WPARAM)hwndFrom,
                                    (LPARAM)&cds, SMTO_ABORTIFHUNG, 200, &result);
    return ok != 0;
}
```

- **超时 200 ms**：超时视为丢弃，不重试（1 Hz 心跳下一拍自然覆盖；错误消息另有日志落盘兜底）。
- **`dwData` 魔数**：`0x46564D54`。执行器已经用 `WM_COPYDATA` 与 `detect.exe` 通信用的是
  `WM_USER+1/2`（不是 `WM_COPYDATA`），但仍加魔数防止将来碰撞；魔数不符直接 `return DefWindowProc`。

---

## 2. 消息 schema（v1）

公共字段（所有消息都有）：

| 字段 | 类型 | 说明 |
|---|---|---|
| `v` | int | 协议版本，当前 **1**。收到 `v > 1` → 记日志、降级为"未知状态"，不崩溃 |
| `type` | string | `hello` / `ack` / `state` / `error` / `log` / `cmd` / `bye` |
| `instanceId` | int | 实例 ID（≥1）。Shell 分配，子进程从 `--instance-id` 得到 |
| `ts` | int64 | Unix 秒 |

### 2.1 `hello`（子进程 → Shell，启动完成后一次）

```json
{"v":1,"type":"hello","instanceId":3,"ts":1729000000,
 "pid":12345,"hwnd":"0x00123456","exe":"D:\\FvmTrack\\轨道执行器.exe",
 "dataRoot":"D:\\FvmTrack\\instances\\3","version":"v6.7.2"}
```

`hwnd` 用十六进制字符串（`%p` 风格），避免 JSON 数字精度问题。

### 2.2 `ack`（Shell → 子进程）

```json
{"v":1,"type":"ack","instanceId":3,"ts":1729000001,"displayName":"实例 3"}
```

### 2.3 `state`（子进程 → Shell，1 Hz + 突变立即）

```json
{"v":1,"type":"state","instanceId":3,"ts":1729000123,
 "status":"running",
 "task":{"list":1,"index":7,"name":"悬赏-火山","games":3,"maxGames":10},
 "level":{"type":"悬赏","name":"火山 5","wave":"12.3","energy":850,"gameTime":742},
 "progress":{"done":3,"max":10},
 "lastError":{"stopLevel":2,"code":"RETRY_TASK","msg":"关卡未识别，已刷新关卡","since":1728999990},
 "window":{"hwnd":"0x00123456","foreground":true},
 "pid":12345}
```

| 字段 | 取值 | 来源（执行器内） |
|---|---|---|
| `status` | `idle` `running` `paused` `error` `stopping` `dead` | 由 `plot[].isPaused`、`state[].isRunning`、最近 `ReportError` 推导 |
| `task.list` | 0..4 | `plot[].curList` / 正在执行的 list |
| `task.index` | 0..191 | `plot[].playingOrder` |
| `task.name` | string | `typeName[type]` + `levelName`，与表格"任务名"列同源 |
| `level.wave` | `"m.n"` | `work[].wave` / `smallWave` |
| `level.energy` | int | `work[].energy[account]`（取放卡账号，双人取较大） |
| `level.gameTime` | int | `work[].currentTime`（秒） |
| `progress` | done/max | `state[].games` / `state[].maxGames` |
| `lastError.stopLevel` | 0..4 | `ReportError` 的 `stopLevel` 原值 |
| `lastError.code` | string | `PAUSE_TASK` `REFRESH_TASK` `RETRY_TASK` `SKIP_TASK` `END_TASK` |
| `window.foreground` | bool | `GetForegroundWindow() == hWndActuator`（8.4 遮挡提示用） |

### 2.4 `error`（子进程 → Shell，`ReportError` 末尾立即发）

```json
{"v":1,"type":"error","instanceId":3,"ts":1729000123,
 "stopLevel":2,"code":"RETRY_TASK","msg":"关卡30分钟未结束（第5.2波）",
 "task":"悬赏-火山","account":0,"pid":12345}
```

`stopLevel` 五档**语义不改**（`轨道执行器.cpp:8312`）：
`PAUSE_TASK=0` `REFRESH_TASK=1` `RETRY_TASK=2` `SKIP_TASK=3` `END_TASK=4`。

Shell 侧映射：`0→paused(黄)`、`1/2→error(橙)`、`3/4→error-critical(红)`。

### 2.5 `log`（子进程 → Shell，可选，仅关键节点）

```json
{"v":1,"type":"log","instanceId":3,"ts":1729000123,"level":"info","msg":"进入关卡 悬赏-火山 5"}
```

**约束**：日志正文超过 200 字符走文件 —— 消息里只放 `path` 字段。

### 2.6 `cmd`（Shell → 子进程）

```json
{"v":1,"type":"cmd","instanceId":3,"ts":1729000123,"cmd":"start","args":{}}
```

| `cmd` | 执行器侧动作（**复用既有机制，不新造状态机**） |
|---|---|
| `start` | 等价于点击"启动"按钮：`StartAdvance(curList)` |
| `pause` | 置 `plot[curList].isPaused = true`（既有暂停标志） |
| `resume` | 置 `plot[curList].isPaused = false` |
| `stop` | 等价于点击"全部停止"：置停止标志 + 等 `bye` |
| `reload` | 重新 `LoadList(curList)` + 重绘 |
| `focus` | `ShowWindow(SW_SHOW)` + `SetForegroundWindow` + `SetWindowPos` |

`args` 预留（如 `{"list":2}` 指定列表），v1 不使用。

### 2.7 `bye`（子进程 → Shell，退出前最后一帧）

```json
{"v":1,"type":"bye","instanceId":3,"ts":1729000999,"reason":"user_stop","exitCode":0}
```

Shell 收到 `bye` 后等进程句柄 `5000 ms`；未退出 → `WM_CLOSE`；再 `2000 ms` → `TerminateProcess`。

---

## 3. 时序

```
Shell                                  执行器实例
  │  CreateProcess(--instance-id=3 --shell-hwnd=0x... --data-root=... )
  ├────────────────────────────────────────────────────────►│
  │                                                          │ 载入资源/列表
  │◄──────────── hello ──────────────────────────────────────┤
  ├──────────── ack(displayName) ───────────────────────────►│
  │◄──────────── state (1 Hz) ───────────────────────────────┤
  │◄──────────── error (事件触发) ───────────────────────────┤
  ├──────────── cmd:start ─────────────────────────────────►│
  │◄──────────── state(status=running) ──────────────────────┤
  ├──────────── cmd:stop ──────────────────────────────────►│
  │◄──────────── bye ────────────────────────────────────────┤
  │  RegisterWaitForSingleObject 回调 → 移除标签              │
```

**心跳超时**：Shell 每行记录 `lastStateAt`；`now - lastStateAt > 5 s` → 该行标黄（`paused` 色）并在
`最近错误` 列显示 `心跳超时`；`> 15 s` 且进程句柄已 `signaled` → 置 `dead`（红）。

---

## 4. 失败处理矩阵

| 情况 | 处理 |
|---|---|
| `WM_COPYDATA` 发送超时 > 200 ms | 丢弃本条，记 debug 日志，不重试 |
| `dwData != 0x46564D54` | `DefWindowProc` 透传，当没收到 |
| JSON 解析失败 | 记日志到 `shell/shell.log`，本条丢弃，行状态置 `?`（灰） |
| `v` 大于已知版本 | 同上，并显示一次"协议版本不匹配"提示 |
| `instanceId` 不在注册表 | 若 Shell 有该 id 的待启记录 → 认领；否则忽略并记日志 |
| 子进程无 `--shell-hwnd` | 不发任何 IPC，纯单机模式（P1 行为） |
| Shell 崩溃 | 子进程 `SendIpc` 失败（窗口不存在）→ 静默忽略，继续跑；见 P6 孤儿接管 |

---

## 5. 与 detect.exe 通道的关系

既有的 `MSG_FROM_CPP = WM_USER+1` / `MSG_TO_CPP = WM_USER+2`（`VerifyProc`）**保持不动**。
它是"执行器 ↔ 验证码识别子程序"的私有通道，消息体是结构体，不走 `WM_COPYDATA`，与本协议不冲突。
8.3 的单例化改造（如需）也复用这两个消息号，只把"接收者"从 `detect.exe` 换成 Shell 的转发器。
