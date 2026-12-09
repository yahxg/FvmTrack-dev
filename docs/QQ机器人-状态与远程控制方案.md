# QQ 机器人：状态查询与远程控制（多机版）

> 版本：P174　｜　落地日期：2026-12-04
> 对应改动：轨道执行器内置「状态上报 + 指令拉取」；新增 `qqbot\` 目录（中心端服务）。
> 相关小节：`docs/DECISIONS.md`「P174」。

---

## 一、需求

1. 在 QQ 里输入账号名，机器人自动回复该账号当前的轨道状态（在跑什么、第几关、进度、是否暂停/报错）。
2. 支持远程控制：启动、暂停、继续、停止指定账号。
3. 轨道会部署到**多台云电脑**，账号名全局唯一、互不重复。
4. 一个 QQ 机器人（同一个 AppID）只能有一个在线连接，不能每台云电脑各跑一个机器人。

## 二、架构：一个中心 + 多个分支

```
              QQ（手机/电脑）
                    │  私聊 / 群里 @机器人
                    ▼
        ┌───────────────────────┐
        │  中心云电脑（HUB）      │
        │  qqbot\main.py        │
        │  · 连 QQ 开放平台       │
        │  · 收消息、回消息       │
        │  · HTTP 服务 :18080    │
        └───────────┬───────────┘
         HTTP 上报/拉取（出网即可，不需互通）
     ┌──────────────┼──────────────┐
     ▼              ▼              ▼
 云电脑 A        云电脑 B        云电脑 C
 轨道执行器      轨道执行器      轨道执行器
 （内置 WinHTTP 客户端，不装 Python、不连 QQ）
```

- **中心（HUB）**：从几台云电脑里**抽一台**当中心。它同时跑轨道和 `qqbot\main.py`。
- **分支（其余云电脑）**：只跑轨道执行器。执行器内置 HTTP 客户端，主动把状态 POST 给中心、主动向中心要指令。
- 分支只需要能**出网访问中心的 18080 端口**；分支之间不需要互通。
- 中心地址变了，只改各机器 `执行器参数.txt` 一行。

## 三、配置

### 3.1 中心那台：`qqbot\config.json`

```json
{
  "appid": "1906613852",
  "appsecret": "去 q.qq.com 机器人后台复制 AppSecret 填这里",
  "token": "自己编一个随机串，例如 fvm-2026-x7k2",
  "port": 18080,
  "enable_qq": true,
  "intents": 33554432,
  "allow_user_openid": [],
  "allow_group_openid": []
}
```

| 键 | 说明 |
|---|---|
| `appid` / `appsecret` | QQ 开放平台机器人的 AppID / AppSecret（后台「开发设置」里） |
| `token` | 上报令牌，和每台执行器 `QQ上报令牌` 一致；留空则中心不校验（不建议，端口暴露在公网时会被伪造） |
| `port` | 中心 HTTP 端口，默认 18080 |
| `enable_qq` | `false` 时只跑 HTTP、不连 QQ，用于本机联调 |
| `intents` | `33554432` = 群聊 @ 与私聊消息事件 |
| `allow_user_openid` | 允许的私聊用户 openid；**空数组 = 允许所有人** |
| `allow_group_openid` | 允许的群 openid；空数组 = 允许所有群 |

### 3.2 每台云电脑：`用户参数\文本\执行器参数.txt`

在部署目录（和 `轨道执行器.exe` 同级）的 `用户参数\文本\执行器参数.txt` 末尾加三行：

```ini
QQ中心地址=http://中心公网IP:18080
QQ机器名=云电脑A
QQ上报令牌=fvm-2026-x7k2
```

- `QQ中心地址`：中心那台云电脑的公网地址；中心本体可以填 `http://127.0.0.1:18080`。
- `QQ机器名`：这台机器在 QQ 里显示的标识，留空自动取计算机名。
- `QQ上报令牌`：和中心 `config.json` 的 `token` 一致。
- **三项都空 = 完全不启用**，执行器不发任何请求，行为和改动前一致。

## 四、协议（HTTP，UTF-8）

| 接口 | 方向 | 请求 | 响应 |
|---|---|---|---|
| `POST /report` | 分支 → 中心 | `{"machine":"云电脑A","snapshot":{...}}` | `200 ok` |
| `POST /cmd` | 分支 → 中心 | `{"machine":"云电脑A"}` | 纯文本，每行 `序号|账号|指令`；无指令返回空 |
| `POST /ack` | 分支 → 中心 | `{"machine":"云电脑A","account":"k橘","ok":1,"result":"已执行"}` | `200 ok` |

- 鉴权：请求头 `X-FvmToken: <令牌>`；中心令牌为空时不校验。
- `snapshot` 结构（执行器每秒刷新、每 2 秒上报一次；任务跑起来后随日志实时更新）：

```json
{
  "v": 1,
  "pid": 12345,
  "ts": 123456789,
  "lists": [
    {
      "list": 1,
      "name": "k橘",
      "status": "running",
      "task": "1",
      "level": "第12关 星唐",
      "wave": "2.1",
      "energy": 37,
      "progress": 14,
      "error": ""
    }
  ]
}
```

- `name` 是**标签目录名**，也就是用户在 QQ 里要输入的账号名。
- `status` 取值：`idle`（空闲）、`running`（运行中）、`paused`（暂停）；任务结束时 `/ack` 会带上弹窗原文。
- 指令取值：`start` / `pause` / `resume` / `stop`。

## 五、执行器实现（P174，`轨道执行器\轨道执行器.cpp`）

| 位置 | 内容 |
|---|---|
| `:12-13` | `#include <winhttp.h>`、`#pragma comment(lib, "winhttp.lib")` |
| `:43946` 起 | 整块新增：`LoadQqConfig()`、`PublishStateSnapshot()`、`QqQueueResult()`、`ProcessQqCommands()`、`QqLinkProc()`、`QqHttp()`、`StartQqLink()`、`StopQqLink()` |
| `:36505` | `StopAdvance()` 开头把弹窗原文交给 `QqQueueResult()` |
| `:49623-49624` | 主循环 1 秒节拍里，`RefreshLocalStates()` 之后调 `PublishStateSnapshot()` + `ProcessQqCommands()` |
| `:51977` | 启动首帧 `RefreshLocalStates()` 之后调 `StartQqLink()` |
| `:49687` | `ExitActuator()` 里 `StopQqLink()` |

线程约定：

- **UI 线程**：`PublishStateSnapshot()` 读 `g_states[]` 拼 JSON；`ProcessQqCommands()` 执行 `HandleCommandFor()`（改全局状态，必须主线程）。
- **后台线程**：`QqLinkProc()` 只管 HTTP（`/report`、`/cmd`、`/ack`），不碰任何界面与全局任务状态。
- 快照/指令/结果三个队列各自带 `CRITICAL_SECTION`，容量 16，满了丢弃。

## 六、HUB 实现（`qqbot\`）

| 文件 | 作用 |
|---|---|
| `main.py` | 全部逻辑：HTTP 服务 + WebSocket 连 QQ + 指令解析 + 状态格式化 |
| `config.json` | 配置 |
| `start.bat` | 双击启动（`chcp 65001` + `python main.py`） |
| `使用说明.txt` | 部署与排错 |

- **零第三方依赖**：只用 Python 标准库（`http.server`、`socket`、`ssl`、`json`、`urllib`）。WebSocket 客户端是手写的（握手、mask、分片、ping/pong），避免 `aiohttp` 在 Windows 上编译问题。
- QQ 接口：`POST https://bots.qq.com/app/getAppAccessToken` 取 `access_token`，`Authorization: QQBot <token>`；WebSocket `wss://api.sgroup.qq.com/websocket/`，identify 后按 `heartbeat_interval` 心跳；事件 `C2C_MESSAGE_CREATE`（私聊）与 `GROUP_AT_MESSAGE_CREATE`（群里 @）。
- 回复接口：`POST /v2/users/{openid}/messages`、`POST /v2/groups/{group_openid}/messages`，body `{"content":"...","msg_type":0,"msg_id":"<事件id>","msg_seq":<序号>}`（被动回复，5 分钟内有效，同一 `msg_id` 最多 5 条）。

## 七、QQ 开放平台准备

1. 打开 <https://q.qq.com>，用 QQ 登录，进入「机器人」→ 创建（或使用已有的 `1906613852`）。
2. 「开发设置」里复制 **AppID** 和 **AppSecret**。
3. 开启 **WebSocket** 接入方式（不要选 Webhook）。
4. 在「事件订阅」里勾选：**群聊 @ 机器人消息**、**私聊消息**。
5. 把机器人**拉进群**（群设置 → 机器人 → 添加），或**加为好友**（私聊）。
6. 注意：私聊能力可能需要申请/审核；审核期间先在群里 @ 测试。

## 八、QQ 里怎么用

| 发送 | 效果 |
|---|---|
| `帮助` | 指令表 |
| `状态` 或 `全部` | 所有账号的状态 |
| `状态 k橘` 或 `k橘` | 单个账号的状态 |
| `启动 k橘` | 启动该账号 |
| `暂停 k橘` / `继续 k橘` / `停止 k橘` | 暂停 / 继续 / 停止 |
| `启动 全部` / `停止 全部` | 对全部账号批量执行 |

- 账号名 = 轨道列表的标签名（部署目录下的文件夹名），如 `k橘`、`二哈`、`星唐`、`王小兆`。
- 找不到账号时，机器人会回可用账号列表。
- 控制类指令回「已下发…」，执行结果会再回一条。

## 九、部署步骤

1. **中心那台**：把 `qqbot\` 整个目录放到任意位置（建议部署目录下），改 `config.json` 的 `appsecret`、`token`，双击 `start.bat`。
2. **中心那台**：`执行器参数.txt` 填 `QQ中心地址=http://127.0.0.1:18080`，同一 `QQ上报令牌`。
3. **其余云电脑**：`执行器参数.txt` 填中心公网地址与令牌，`QQ机器名` 各自不同。
4. **中心云电脑的安全组/防火墙**：放行 TCP 18080（只对分支机器 IP 放行更安全）。
5. 启动各台执行器，QQ 里发 `状态` 验证。

## 十、排错

| 现象 | 原因 / 处理 |
|---|---|
| 机器人不回消息 | `start.bat` 窗口里看日志：token 获取失败 = AppSecret 错；WS 401/403 = AppID 与机器人不匹配；没收到事件 = 没勾事件订阅或机器人没进群 |
| `状态` 回「还没有收到任何机器的状态」 | 分支执行器没连上中心：检查 `执行器参数.txt` 三行、中心端口是否放行、`X-FvmToken` 是否一致 |
| 只看到部分账号 | 某台分支没上报；或该机器 `QQ机器名` 与其他机器重名（重名会互相覆盖） |
| 下发指令后没反应 | 该账号所在机器离线，或账号名不匹配（中文全角/空格）；看执行器日志有无「QQ 指令」 |
| 中心端口被外部扫描 | `config.json` 的 `token` 必须设置，且安全组只放行分支 IP |

## 十一、已知限制

1. 状态刷新跟随执行器：跑任务时随日志实时更新；**空闲时状态不变**（这是刻意的，避免空转开销）。
2. 中心必须是「能出公网、且有公网可达地址」的那台；若所有云电脑都没有固定公网 IP，可换用内网穿透（如 frp）把中心 18080 映射出去。
3. 一个 AppID 只能一个 WS 连接，所以**只能有一台中心**。
4. 指令是「至少一次」语义，极端情况下（网络抖动）可能重复下发；`HandleCommandFor` 对重复启动是幂等的。

## 十二、验收

1. 分支执行器启动后 2 秒内，中心 `/report` 收到快照，`状态` 能看到该机器所有账号。
2. `状态 k橘` 的关卡/进度/波次与执行器总控台一致。
3. 任务结束时 QQ 收到的结果文案与弹窗原文逐字一致。
4. `启动 k橘` 后 1~2 秒内该账号开始跑；`停止 k橘` 后 1~2 秒内停止。
5. 停掉某台分支，`状态` 里该机器账号变灰/超时提示，不影响其他机器。
6. 令牌错误时中心返回 403，且日志有记录。

## 十三、代码位置索引

- 执行器：`轨道执行器\轨道执行器.cpp:43946`（P174 整块）、`:36505`（StopAdvance 钩子）、`:49623`（主循环节拍）、`:51977`（启动）、`:49687`（退出）。
- 状态来源：`BuildStateJsonFor` `:42200`、`RefreshLocalStates` `:43908`、`GetListDisplayName` `:5475`。
- 中心：`qqbot\main.py`、`qqbot\config.json`、`qqbot\start.bat`、`qqbot\使用说明.txt`。
