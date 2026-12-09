# P0 基线记录（BASELINE）

## 1. 编译环境（本机实测）

| 项 | 值 |
|---|---|
| 编译器 | MSBuild 18.8.2 + MSVC 14.51.36231 |
| 工具集 | `v145` |
| SDK | `C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0` |
| 平台 | `Release|x64` |
| EasyX | 26.9.25，已内置到 `third_party/easyx/` |

原工程使用的 `PlatformToolset` 是 `v110`/`v143`，`IncludePath` 指向作者机器
`E:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\VS\include`（本机不存在）。
为让四工程可编译，统一做了三处**不涉及业务逻辑**的改动：

1. `PlatformToolset` → `v145`（4 个 `.vcxproj`）。
2. `AdditionalIncludeDirectories` 增加 `$(ProjectDir)..\third_party\easyx\include`。
3. `LibraryPath` 增加 `$(ProjectDir)..\third_party\easyx\lib\vc2015`。
4. `轨道模拟器` 的 `x64` 配置由 `Unicode` 改为 `MultiByte`
   （原工程 x64 缺 `CharacterSet`，导致 `ShellExecuteW`/`outtextxy`/`DialogBoxParamA` 混用编译失败；
   Win32/x86 配置本来就是 `MultiByte`）。

## 2. EasyX 获取（可复现）

```bash
curl -L -o EasyX.exe https://easyx.cn/download/EasyX_26.9.25.exe
# 该 exe 是 7-Zip SFX，真 payload 在偏移 36413
dd if=EasyX.exe bs=1 skip=36413 of=payload.7z
# 系统 bsdtar 与 py7zr 都不支持 BCJ2，用官方独立版
curl -L -o 7zr.exe https://www.7-zip.org/a/7zr.exe
./7zr.exe x payload.7z -o./easyx
```

需要的文件：`include/{easyx.h,graphics.h}`、`lib_vc2015/{x64,x86}/{EasyXa.lib,EasyXw.lib}`。
EasyX 头文件自带 `#pragma comment(lib,"EasyXa.lib")`，无需写 `AdditionalDependencies`。

## 3. 构建结果

```
MSBuild.exe 轨道执行器/轨道执行器.vcxproj -p:Configuration=Release -p:Platform=x64 -v:m -m
MSBuild.exe 轨道编辑器/轨道编辑器.vcxproj  -p:Configuration=Release -p:Platform=x64 -v:m -m
MSBuild.exe 轨道模拟器/轨道模拟器.vcxproj  -p:Configuration=Release -p:Platform=x64 -v:m -m
MSBuild.exe 综合截图工具/综合截图工具.vcxproj -p:Configuration=Release -p:Platform=x64 -v:m -m
```

四个工程均 **成功**，产物：

| 工程 | 产物 |
|---|---|
| 轨道执行器 | `轨道执行器/x64/Release/轨道执行器.exe` |
| 轨道编辑器 | `轨道编辑器/x64/Release/轨道编辑器.exe` |
| 轨道模拟器 | `轨道模拟器/x64/Release/轨道模拟器.exe` |
| 综合截图工具 | `综合截图工具/x64/Release/综合截图工具.exe` |

## 4. 运行时基线的**缺口**（必须记录，不得假装完成）

skill.txt P0 要求"跑一局高级任务、录一局普通任务，保存日志与截图作为回归基线"。
**本机没有游戏客户端**（无 `Flash` 运行时、无游戏窗口），因此：

- ✅ 可验证：四工程编译通过；`轨道执行器.exe` 能启动并创建窗口；退出无残留进程。
- ❌ 不可验证：进服 → 绑定 → 进关 → 放卡 → 结算 → 翻牌 的完整一局。
- ❌ 不可验证：`PrintWindow` 抓取真实游戏画面、模板相似度阈值。

**替代基线**（本改造实际采用）：

1. 启动 `轨道执行器.exe`，确认主窗口出现、无崩溃、`任务管理器` 无残留（每阶段都复测）。
2. 用**列表文件的读写往返**做逻辑回归：`LoadList` → `SaveList` → 逐字节比对
   （改造不得改变列表格式）。
3. 用 `--help`/参数解析的单元测试式调用验证实例化逻辑（P2 起）。
4. 所有"必须跑真实一局"的验收项（P1 判据第 2 条、P7 全部）标记为
   **"需在装有游戏客户端的机器上复测"**，并在验收报告里显式标注 `BLOCKED-ENV`。

> 这一缺口不影响 P1~P6 的代码正确性验证（编译 + 启动 + 格式往返 + 逻辑单测），
> 但**最终验收必须由用户在游戏环境补跑**。这是本次改造最重要的外部风险，已记录于此。

---

## P2 补充：整套 5 个工程一行构建

```
MSBuild.exe 轨道编辑器.sln -p:Configuration=Release -p:Platform=x64 -v:m -m
```

产物：

| 工程 | 输出 |
| --- | --- |
| 轨道编辑器 | `轨道编辑器d\Release\轨道编辑器.exe` |
| 轨道执行器 | `轨道执行器d\Release\轨道执行器.exe` |
| 轨道模拟器 | `轨道模拟器d\Release\轨道模拟器.exe` |
| 综合截图工具 | `综合截图工具d\Release\综合截图工具.exe` |
| FvmTrackShell | `FvmTrackShelld\Release\FvmTrackShell.exe`（纯 Win32，无 EasyX 依赖） |

注意：sln 里各工程默认 `OutDir` 不一致（编辑器/模拟器/截图工具跟随 sln 输出到 `x64\Release\`，
执行器与 Shell 输出到各自工程目录下的 `x64\Release\`）；单独构建执行器时用工程文件，
`OutDir` 以工程文件为准。

### 双实例/E2E 验证步骤（无需游戏客户端）

```
# 1) 直接开两个实例
cd 轨道执行器
./x64/Release/轨道执行器.exe --instance-id 1 --no-update &
./x64/Release/轨道执行器.exe --instance-id 2 --no-update &

# 2) 或用总控台（默认 instances=2 起）
./FvmTrackShell/x64/Release/FvmTrackShell.exe --instances=2

# 3) 诊断：需要看实例目录准备过程时设环境变量
set FVMT_INSTANCE_LOG=1    # 日志写入 %TEMP%vm_instance.log
```
