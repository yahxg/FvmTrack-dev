# -*- coding: utf-8 -*-
r"""打包 Release 产物为 ZIP 和自解压更新包。

新版布局：程序放在同一目录内，共用公共配置；
想给某个标签单独配，就在同级建 1\ 2\ ... 16\ 目录，导入即可（独立优先于公共）。

用法：python docs/package.py [--zip-only | --installer-only] [--no-build]
产物：dist/FvmTrack-v<版本>-x64.zip 与 dist/FvmTrack-v<版本>-update.exe
"""
import os
import json
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

if __package__:
    from . import make_installer, release_manifest
else:
    import make_installer
    import release_manifest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, 'dist')
VERSION = re.search(r'(?m)^#define FVM_RELEASE_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"',
                    Path(ROOT, 'release_version.h').read_text(encoding='utf-8-sig')).group(1)
NAME = f'FvmTrack-v{VERSION}-x64'
INSTALLER = f'FvmTrack-v{VERSION}-update.exe'
OUT = os.path.join(DIST, NAME)


# 每个程序要带的运行期目录（公共配置目录先到先得：执行器的优先）
PACKAGES = [
    ('轨道执行器', ['附加程序', '资源文件', '预制轨道', '预制列表', '用户参数']),
    ('轨道编辑器', ['附加程序', '资源文件', '预制轨道', '预制列表', '用户参数']),
    ('轨道模拟器', ['附加程序', '用户参数']),
    ('骏卡充值', []),  # 【P139r】骏卡日氪的配置窗单独成一个 exe，数据仍在 附加程序\文本
    ('综合截图工具', ['QQ头像', '清理背包', '自定卡槽', '目标卡片', '自定图像', '角色名',
                     '兑换物品', '邮寄物品', '邮寄卡片', '截图教程', '自定卡片', '用户参数']),
]

# 截图素材在老版里就在 用户参数\ 下面（1\用户参数\自定卡槽\），
# 新版也放这里，避免根目录出现第二套数据（截图工具的工作目录会被切到 用户参数\）。
SHOT_DIRS = ('QQ头像', '清理背包', '自定卡槽', '目标卡片', '自定图像', '角色名',
             '兑换物品', '邮寄物品', '邮寄卡片', '自定卡片', '截图教程')

# 运行期垃圾，不进包
JUNK_FILES = ('instances.ini', 'lifecycle.log', '秒杀日志.txt', '报错信息.txt',
              '导入来源.txt', 'panel_dbg.log', 'import_core.log', 'configtest.log',
              '_tmp_padtest.txt',
              'tracktest.log', 'patchtest.log', 'killsvc.log', 'camptest.log',
              'belongtest.log', '总控台.ini', '列表名称.txt', 'pictest.log',
              'junka_debug.txt')


def build_solution():
    msbuild = None
    for candidate in (
        r'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\MSBuild\Current\Bin\MSBuild.exe',
        r'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe',
    ):
        if os.path.exists(candidate):
            msbuild = candidate
            break
    if msbuild is None:
        raise SystemExit('找不到 MSBuild.exe')
    command = [msbuild, os.path.join(ROOT, '轨道编辑器.sln'),
               '-p:Configuration=Release', '-p:Platform=x64', '-v:m', '-m']
    print('building...')
    result = subprocess.run(command, capture_output=True, encoding='utf-8', errors='replace')
    if result.returncode != 0:
        print(result.stdout[-4000:])
        raise SystemExit('构建失败')
    print('build ok')


def copy_exe(name):
    exe = Path(ROOT, 'x64', 'Release', name + '.exe')
    if not exe.is_file():
        raise SystemExit(f'缺少解决方案 Release 产物：{exe}')
    shutil.copy2(exe, Path(OUT, name + '.exe'))


def merge_tree(source, destination):
    """将同次构建的源资源并入空暂存目录，执行器资源优先。"""
    if not os.path.isdir(source):
        return 0
    count = 0
    for base, dirs, files in os.walk(source):
        rel = os.path.relpath(base, source)
        target_dir = destination if rel == '.' else os.path.join(destination, rel)
        os.makedirs(target_dir, exist_ok=True)
        dirs[:] = [item for item in dirs
                   if not release_manifest.excluded(os.path.relpath(os.path.join(target_dir, item), OUT))]
        for f in files:
            relative = os.path.relpath(os.path.join(target_dir, f), OUT)
            if f in JUNK_FILES or release_manifest.excluded(relative):
                continue
            target = os.path.join(target_dir, f)
            if os.path.exists(target):
                continue
            shutil.copy2(os.path.join(base, f), target)
            count += 1
    return count


def ensure_screenshot_folders():
    """兼容从根目录或用户参数目录启动截图工具。"""
    exe = os.path.join(OUT, '综合截图工具.exe')
    if os.path.exists(exe):
        shutil.copy2(exe, os.path.join(OUT, '用户参数', '综合截图工具.exe'))


def write_default_files():
    clock = Path(OUT, '预制列表', '打卡.txt')
    clock.write_text(
        '列表版本号=v6.7.2\n锁定=0\n'
        '1\t7\t5\t1\t1\t1\t0\t0\t1\t0\t255\t415\t0\t2063\t0\t0\t0\t-\t0\t0\t-\t-\t-\t-\t2\n'
        '预制轨道\\三岛\\城堡_海星.txt\n\n',
        encoding='gbk',
    )
    initial = Path(OUT, '1', '1-主程序.txt')
    initial.parent.mkdir()
    initial.write_text('列表版本号=v6.7.2\n锁定=0\n', encoding='gbk')

    bot = Path(OUT, 'qqbot')
    bot.mkdir()
    for name in ('main.py', 'start.bat', '使用说明.txt'):
        shutil.copy2(Path(ROOT, 'qqbot', name), bot / name)
    (bot / 'config.json').write_text(json.dumps({
        'appid': '1906613852', 'appsecret': '在这里填 AppSecret', 'token': '',
        'port': 18080, 'enable_qq': True, 'intents': 33554432,
        'allow_user_openid': [], 'allow_group_openid': [], 'alert_group_openid': '',
    }, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


def assemble_release(staging):
    global OUT
    OUT = str(staging)
    staging.mkdir()
    for name, dirs in PACKAGES:
        copy_exe(name)
        for item in dirs:
            source = os.path.join(ROOT, name, item)
            if not os.path.isdir(source):
                continue
            dest = staging / '用户参数' / item if name == '综合截图工具' and item in SHOT_DIRS else staging / item
            merge_tree(source, str(dest))

    # Git 不保存空目录，这个目录由发布包创建。
    (staging / '附加程序' / '新文字').mkdir(exist_ok=True)
    for folder in release_manifest.USER_DIRS:
        (staging / '用户参数' / folder).mkdir(parents=True, exist_ok=True)
    ensure_screenshot_folders()
    write_default_files()
    for name in ("k1p.txt", "k2p.txt"):
        shutil.copyfile(Path(ROOT, "轨道执行器", name), staging / name)
    (staging / 'release-version.txt').write_text(VERSION + '\n', encoding='ascii')
    notice = Path(ROOT, 'docs', 'release_notice.txt').read_text(encoding='utf-8-sig').strip()
    (staging / 'release-notice.txt').write_text(f'轨道修改版 v{VERSION}\n\n{notice}\n', encoding='utf-8')
    defaults = {
        p.relative_to(staging).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
        for folder in ('预制轨道', '预制列表')
        for p in sorted((staging / folder).rglob('*')) if p.is_file()
    }
    (staging / 'track-defaults.json').write_text(
        json.dumps(defaults, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    updater = staging / 'updater'
    updater.mkdir()
    forced = release_manifest.guild_overwrite_paths(lambda name: (staging / name).read_bytes())
    (staging / release_manifest.GUILD_OVERWRITE).write_text("\n".join(forced) + "\n", encoding="utf-8")
    for file in ('update_worker.ps1', 'update-public-key.xml'):
        shutil.copyfile(Path(ROOT, 'docs', file), updater / file)
    (staging / '使用说明.txt').write_bytes(README.encode('utf-8-sig'))
    shutil.copyfile(Path(ROOT, 'third_party', 'miniz', 'LICENSE'), staging / 'Miniz-LICENSE.txt')


README = (

    '【安装 / 更新】\r\n'
    f'  安装包 = {INSTALLER}，放进目标文件夹双击即可：\r\n'
    '    · 空文件夹        -> 整体展开（全新安装）\r\n'
    '    · 已有轨道文件夹  -> 覆盖更新公会任务列表及其引用的随包轨道，标签中的同路径副本也会更新。\r\n'
    '    · v0.12.2 跨版本覆盖只有一个标签的安装时，重置该标签的用户参数，其他列表和公共设置保留。\r\n'
    '    · v0.12.2 起检测到新版后弹窗确认，确认才下载，下载时显示进度。\r\n'
    '  自动带卡一次扫描标签图和公共图，标签图无匹配时才用公共图。\r\n'
    '  综合截图工具的自定卡槽弹窗可勾选多个标签。旧图库归属在覆盖升级时迁移。\r\n'
    '  标准版循环跨服的 2P 轨道格打开高级列表的循环与条件。卡组数字可双击输入。\r\n'
    '  编辑器和执行器接受带较高版本头的轨道 TXT，仍检查轨道正文。\r\n'
    '  自动带卡使用当前任务的候选图和卡名。已修复有图却提示缺少截图、候选编号错位带错卡的问题。\r\n'
    '  覆盖升级前请先关闭目标目录中的轨道程序。\r\n'
    '  更新包使用原生 Windows 引导器，直接解压内嵌 ZIP。/quiet 静默失败会写入 安装错误.log。\r\n'
    '  执行器检查 GitHub 的签名版本清单，确认后下载，任务空闲后应用更新。--no-update 可关闭自动更新。\r\n'
    '  卡组栏出现但尚未选中时会主动选择目标组，等待画面确认，超时且同页时补点一次。\r\n'
    '  本机 dist 内按版本命名的目录在自动升级后改为新版本号，失败时恢复原目录。\r\n'
    '  执行器完成启动后显示本版更新公告，每个安装目录、每个版本显示一次。\r\n'
    '轨道修改版 v0.1 x64（改造版：仅高级任务 + 多标签 + 总控台）\r\n'
    '\r\n'
    '【布局】五个 exe 都在这一个目录里，共用同一份公共配置。\r\n'
    '  把整个文件夹一起拷贝走，不要只拷 exe：附加程序 / 资源文件 / 预制轨道 /\r\n'
    '  预制列表 / 用户参数 以及各个截图目录都是运行必需的。\r\n'
    '\r\n'
    '  轨道执行器.exe      主程序，双击即可（一个进程、一个窗口）\r\n'
    '  轨道编辑器.exe      做轨道 / 阵型\r\n'
    '  轨道模拟器.exe      制卡与强卡的概率与花费模拟\r\n'
    '  骏卡充值.exe        骏卡日氪的卡池与台账（就是执行器里那个窗口，单独一个 exe，\r\n'
'                      不开游戏也能改卡池、看台账、立即充值）\r\n'
'  综合截图工具.exe    采集识图素材（根目录和 用户参数\\ 下各放了一份，双击哪个都行；\r\n'
    '                      它会自己把工作目录切到 用户参数\\，截图都存进 用户参数\\自定卡槽\\ 等目录）\r\n'
    '\r\n'
    '【轨道执行器怎么用】\r\n'
    '  窗口顶部是标签栏：总控台 + 每个标签的「主列表」（最多 16 个）。\r\n'
    '  点标签切换列表。在总控台勾选列表后点「启动勾选」，按序号每隔 30 秒启动一个。\r\n'
    '  定时启动沿用同一规则。「全部停止」同时取消等待启动的列表。\r\n'
    '  点某一行的「启动」可单独启动。已启动的列表可在同一个进程里并行执行。\r\n'
    '  在任务页勾选任务后点「复制到」，在弹窗中选择目标列表和覆盖或追加。\r\n'
    '  总控台「添加列表」加一个，「关闭」删掉一个；列表数量按本目录下的配置文件夹自动识别。\r\n'
    '  Ctrl+左键点任务表格 = 把当前列表整套复制成新列表（新列表取最小空号，预制列表/预制轨道/\r\n'
    '  总控台列表行 Ctrl+左键点「序号」格 = 把这一行的列表整套复制一份（新列表叫「原名+副本N」，如 1副本1、1副本2）\r\n'
    '  总控台双击「列表」格 = 给这个列表改名；双击「序号」格 = 改序号\r\n'
    '    用户参数/附加程序/.kill 全部一起带走，复制完仍停在中控台）。\r\n'
    '  右键顶部标签 = 关闭该标签（只隐藏，配置不删；把 总控台.ini 里 disabled= 那一项删掉就能恢复）。\r\n'
    '  右上角「复制到」：把当前列表里勾选的任务复制到别的列表，可选覆盖或追加。\r\n'
    '  任务表最右边「秒杀」列：点一下就能改本行的秒杀间隔。\r\n'
    '    -1 / 显示「-」= 本行不秒杀    0 / 显示 0 = 常驻（最多每秒补一次）    1500 = 每 1.5 秒秒一次\r\n'
    '    大于 0 是脉冲（P50）：每轮只开「单次秒杀持续时间」（默认 120ms），其余时间不秒，和桌面版一致。\r\n'
    '  事件 / 强化 / 控制 这类不打架的任务没有秒杀概念：秒杀列是空白，点它也没反应；\r\n'
    '  它们不会写进 .kill，所以 .kill 里出现 -1 一定是你自己关掉的战斗任务行（P52）。\r\n'
    '  秒杀开关在「更多设置」最下面：普通任务秒杀 + 间隔、特殊BOSS秒杀、单次秒杀持续时间。默认都是关的。\r\n'
    '  特征码外部文件：用户参数\\文本\\秒杀站点.txt（游戏更新后可自己改，不用重编）。\r\n'
    '  「控制」任务里有「循环头」「循环尾」：把一段任务括起来反复执行。\r\n'
    '  事件任务里的「打卡」(P156)：先打开一次「福利打卡」面板签到（只点蓝色按钮），点完自己关掉；\r\n'
    '  然后执行公共目录的 预制列表\\打卡.txt —— 这个列表所有打卡行共享，只有一份，不按任务行分。\r\n'
    '  里面勾选的任务会按顺序插到打卡行后面执行，最后一条跑完再回面板点「领取」，领完关面板。\r\n'
    '  右键打卡行的 1P 轨道格 = 直接打开这份 预制列表\\打卡.txt；没有就新建一个只含列表头的空列表。\r\n'
    '  顶部「列表路径」直接显示「预制列表\\打卡.txt」（公共目录，不带标签前缀，P158）。\r\n'
    '  打开、编辑、保存都固定写公共目录的 预制列表\\打卡.txt，不再落到 1\\预制列表\\打卡.txt（P159）。\r\n'
    '  打卡.txt 里不要再放高级列表或打卡行（会被跳过）；超过列表容量会自动截断。\r\n'
    '  签到按钮和领取按钮都是蓝的才点；不是蓝的只记日志（可能今天已经签过 / 没有可领的奖励）。\r\n'
    '  面板打不开时签到、领奖都只写日志跳过，不会中断整个列表。\r\n'
    '  打卡子任务固定由 1P 建房、2P 走邀请进房；这一行设成「同步」也会折算成 1P 当房主（P139p）。\r\n'
    '  活动条是分页的：打卡自己会翻页找「福利打卡」礼盒，最多翻 5 页，找不到才按老坐标点一下（P139q）。\r\n'
    '  旧版每个打卡行各存一份 预制列表\\打卡关卡N.txt 的做法已删除，残留文件也清理掉了（P156）。\r\n'

    '  强化任务多了「垫卡」这一档（P139s）：在「强化设置」和「强化计算」之间多一个「垫卡设置」页。\r\n'
    '  页上只填一行 上/副卡1/副卡2/副卡3/四叶草，再加上「连续失败 N 次就结束」和「主卡一次造几张、副卡一次造几张」。\r\n'
    '  上6 的意思是 6 星主卡、副卡按那一行填的星级；主卡和副卡各指定一种卡（最多两张，第一张主卡、第二张副卡）。\r\n'
    '  缺卡会自己按对应星级造一批，造完还是没有就停下报错；强化到连续失败 N 次就结束任务。\r\n'
    '  垫卡方案单独存在 用户参数\\垫卡方案\\ 里，和强化方案、宝石方案各管各的，重名也不会互相覆盖。\r\n'
    '  跑垫卡时按方案里的两张卡去认背包里的配方，缺主卡或副卡会按对应星级自己造；\r\n'
    '  方案里写的卡名在 附加程序\\图片\\合成\\卡片\\ 里找不到时，任务行会直接报「找不到卡片：某某」。\r\n'
    '  垫卡的「强化模式」固定按混合处理：刚造出来的卡是不绑的，按「绑定」筛会一张都用不了。\r\n'
    '  副卡下拉里每个星级都拆成三档：2 是 2 星好卡、2- 是 2 星中卡、2-- 是 2 星差卡，也会列出比主卡低 1 星、低 2 星的档位。\r\n'
    '  方案文件里写 2 / 2- / 2-- 都能读，老的 0- 和 0-- 写法照样认（就是 0 星中卡、0 星差卡）。\r\n'
    '  补货是分开的：主卡不够就只造主卡，副卡不够就只造副卡，不会一次把两种都造一遍。\r\n'
    '  「历史数据」右边新增「垫卡日志」页，实时显示每次垫卡是炸还是成；同时会在任务的执行记录目录下写一份 垫卡日志.txt，不限行数。\r\n'
    '  事件任务里还有「骏卡日氪」(P139)：用 junka_pay.exe 扣骏卡给多个号充 10 元档。\r\n'
    '  卡池在 附加程序\\文本\\骏卡池.txt（A = 卡号,卡密,余额 ; ...），台账在 骏卡日氪.txt\r\n'
    '  事件页只列真正能跑的功能：寄物品/寄卡片/兑换/情报岛/交易场/加好友/镶嵌 这 7 个原版空壳不再显示（P139k），\r\n'
    '  从 4 行 18 个收紧成 3 行 11 个，紧凑排布；老列表里存的关卡编号不受影响。\r\n'
    '  （账号|池代码|20261105,10*5,2;...），右键这一行的 1P 轨道格可以直接改这两份文件；\r\n'
    '  配置窗里的日期是年/月/日三个下拉，改成哪天就写哪天的账（补昨天、预登记明天都行）；卡池和金额也是下拉，金额 5/10/15/30/50/100/200/300/500，也能手打别的数。\r\n'
    '  每天充多少按「今天」那一条算：提前录的未来日期不会再抢今天的额度（以前会把最后一段的金额当成今天的，设 30 元只充了 10 元）。\r\n'
    '  秒杀改成先按结构找、再按特征码找：以前有些号补丁明明打上了却不秒，是特征码在 Flash 里命中了另一份副本。\r\n'
    '  结构匹配找到的候选这次会全部打上：同一段判定在 Flash JIT 里有 74 5E / 74 6A 多份副本，只打一份可能正好落在不执行的那份上（日志说打上了、游戏里怪打不死）。本次日志还会带 je 偏移和 imm2，方便区分。\r\n'
    '  秒杀改成一字节翻条件：以前是把跳转整个 NOP 掉，现在把 74 改成 75（JE 变 JNE），指令长度和后面的常量都不动，JIT 重编译后也更好认。\r\n'
    '  垫卡跑完不再自动关合成屋，停在强化界面方便看结果；想恢复旧行为把 PadSynthesis 里的 padKeepWorkshop 改成 false。\r\n'
    '  配置窗支持鼠标操作：Ctrl+点击复制（左列账号加「-副本」，右列日期顺延一天）、右键删除、双击改名；改动立即保存，点「撤销上一步」可连续回退 10 步。（双击改名是就地改，不弹框，回车确认 / ESC 取消）\r\n'
    '  「添加账号」只建一条账号行，「添加条目」才按日期填金额*次数；每行自己带日期，改日期下拉不会动到已有行。\r\n'
    '  同一天只充一轮：第一个跑到的窗口把 全局状态.txt 的 JUNKA_DAILY_RECHARGED 抢写成 日期|1，\r\n'
    '  后面的窗口只领奖不碰卡；余额为 0 或不够单笔的卡直接跳过，被拒换卡，网络/结果不明立刻停。\r\n'
    '  勾选多行后，改其中一行的 1P/2P 轨道或秒杀间隔，会一起改所有勾选的行。\r\n'
    '  秒杀值存在列表同名的 .kill 文件里，也按标签分开：预制列表里设好的秒杀，\r\n'
    '  公会/情侣/营地任务插进来时会一起带过来；插入点后面的行自动顺延，不会串到别的任务上。\r\n'
    '  加载列表时会把 .kill 合并进内存（P49），所以改完 .kill 重新打开一次列表就生效。\r\n'
    '  在界面上改秒杀会同时写 .kill 和内存（P52），立刻就能看到，不用重开列表。\r\n'
    '\r\n'
    '【公共配置 + 独立配置】\r\n'
    '  本目录下的 用户参数 / 预制列表 / 预制轨道 / 各个截图目录 = 公共配置，所有标签都读它。\r\n'
    '  想让某个标签用自己的一份：在本目录建一个数字目录，例如 1\\ 2\\ ... 16\\，\r\n'
    '  里面按同样的结构放（可以只放要覆盖的那几项），\r\n'
    '  标签 N 会**先找 N\\ 里的，没有再回落到公共**。\r\n'
    '\r\n'
    '  根目录里散放的 txt（k1p.txt、k2p.txt、Track.txt、空轨道.txt …）也走这套叠加：\r\n'
    '  标签 N 的列表里填 k1p.txt，就先找 N\\k1p.txt，没有再找根目录的 k1p.txt；\r\n'
    '  填 预制轨道\\通用轨道\\xxx.txt 同样先找 N\\预制轨道\\…，没有才回落公共。\r\n'
    '  填绝对路径（D:\\…）则直接用那个文件，不做叠加。\r\n'
    '  附加程序\\ 里的运行期配置也走同一套叠加（P47）：关卡全称表、普通关卡、强化参数、\r\n'
    '  选卡翻页位置、进度条颜色、鼠头颜色、公会/情侣任务顺序表，\r\n'
    '  以及 附加程序\\公会任务\\ 下的任务名图库：“先找 N\\附加程序\\…，没有再回落公共”。\r\n'
    '  切换标签时会自动按新标签重读这些资源。\r\n'
    '  1P/2P 大厅名也按标签存：<标签>\用户参数\文本\大厅名.txt，格式 1P=窗口标题 / 2P=窗口标题；\r\n'
    '  启动时会按大厅名逐个标签去查窗口，左下大厅格显示 (N号) 就是找到了、(未找到) 就是没对上。\r\n'
    '  【P109】大厅名一律按「原始字节」读写，不再做 UTF-8 猜测：以前名字里的两个 GBK 字节\r\n'
    '  恰好拼成一个合法 UTF-8 字符时（例如「莫莫」= C4 AA C4 AA 会被当成 Ī），切标签或\r\n'
    '  切窗口回来重读一次就变成「īī」，还会被写回磁盘。现在读到非法字节就拒绝覆盖内存里的旧值，\r\n'
    '  保存改成「写临时文件 → 原子替换」。如果你的 大厅名.txt 已经被写成 īī，删掉那一行后重抓标签即可。\r\n'
    '  【P109b】用户参数\\文本\\执行器参数.txt 也用原字节读了（那里同样存着 1P大厅= / 2P大厅=）。\r\n'
    '  【P113】大厅名后面不再显示「(未找到) (无标签) (N号)」这些后缀，只显示名字本身；\r\n'
    '         名字找不到大厅时的报错逻辑没变（刷新/重绑照样会提示）。\r\n'
    '\r\n'
    '  标签目录只放「和公共不一样」的东西就行（P69）：\r\n'
    '  除 用户参数\\、附加程序\\ 两个子目录外，其余都平铺在标签根下，\r\n'
    '  不用再建 预制轨道\\通用轨道\\… 那种层级；\r\n'
    '  查找时先 <标签>\\<原路径>，不成再 <标签>\\<文件名>，最后回落公共，\r\n'
    '  所以同一个轨道放在 1\\5音乐夜.txt 也能被认出来。\r\n'
    '  每个标签的主列表固定叫 <标签名>-主程序.txt（如 1-主程序.txt、一号机器-主程序.txt），放在标签根下。\r\n'
    '\r\n'
    '【标签名 = 配置文件夹名】\r\n'
    '  没改过名的标签，独立配置放在数字目录里：标签 1 → 1\\，标签 2 → 2\\。\r\n'
    '  在总控台表格里双击「列表」那一格给它改名（比如「一号机器」），\r\n'
    '  它的配置文件夹会跟着改名成 一号机器\\（改名前的内容一起搬过去，不会丢），\r\n'
    '  文件夹里的 <旧名>-主程序.txt 也会一起改名，列表路径、标签栏标题跟着变。\r\n'
    '  改回默认名（输入框留空直接确定）就会改回数字目录。\r\n'
    '  已有同名标签时改名会被拒绝，提示「已存在同名标签」。\r\n'
    '  升级到本版第一次启动时，已经改过名的标签会自动把 1\\ 2\\ 这些数字目录改名成对应标签名。\r\n'
    '  文件夹名里不能用的字符（\\ / : * ? " < > |）会自动换成 _。\r\n'
    '  打开轨道（编辑器里点 k1p/k2p）按当前标签自己的目录解析，不会串到 1\\。\r\n'
    '\r\n'
    '【关闭 / 删除 / 拖动标签】\r\n'
    '  总控台每行的操作列有四个按钮：启动 / 停止 / 关闭 / 删除。\r\n'
    '  「关闭」= 临时停用：标签从上面的标签栏消失，但总控台里这一行还在（状态显示「已关闭」），\r\n'
    '  数据、列表文件、配置文件夹都保留；再点一次同一个按钮（会变成「启用」）就恢复显示。\r\n'
    '  关掉中间的标签后，标签栏是「跳号」显示的（比如 1、2、4、5，3 被你关了空着）。\r\n'
    '  「删除」= 真删：连点两次才会执行，点到别处就取消（没有倒计时），会删掉列表文件、.kill 秒杀时间、\r\n'
    '  以及这个标签的独立配置文件夹；删完后面的标签序号自动往前补。\r\n'
    '  标签栏支持按住拖动换位置：只改显示顺序，不动任何数据（列表文件、文件夹、序号都不变），\r\n'
    '  顺序记在 用户参数\\标签顺序.txt。\r\n'
    '\r\n'
    '【卡片归属（综合截图工具）】\r\n'
    '  新增/重命名卡片时多了「归属」输入框：0 = 公共，可填多个用英文逗号隔开（如 2,3）。\r\n'
    '  归属存在卡片目录的 归属.txt，没有记录的卡按公共处理；\r\n'
    '  执行器启动任务时只装载「公共 + 本列表」的卡。\r\n'
    '\r\n'
    '【任务-营地（营地任务）】\r\n'
    '  新增 → 类型「任务」→ 关卡「营地」，这就是营地任务。它可以有多套「配置」，\r\n'
    '  一套配置 = 一份全新的营地关卡列表（预制列表 + 每行自己的轨道），互不影响。\r\n'
    '  1) 配置放在 预制列表\\营地配置\\<配置名>\\营地任务.txt；\r\n'
    '     【P113c】列表里的轨道只写文件名（如 1.txt、1+.txt），固定按该配置自己的目录解析；\r\n'
    '     【P113i】手工输入的轨道名也会当场补成 预制列表\\营地配置\\<配置名>\\…，打开时只在这个配置目录里找，\r\n'
    '     不会再跑到 1\\ 这类标签目录里新建同名文件；写回列表时仍然只存文件名。\r\n'
    '     新建配置不再复制老配置，而是建一份只有一行示例（戚风日）和两个空轨道的新配置。\r\n'
    '     老版本的 预制列表\\营地任务.txt 已经自动变成「配置1」，不用自己搬。\r\n'
    '     【P113j】「选择关卡」对话框的关卡按钮个数 = 关卡表里的行数；重复载入（启动、切换标签）不会再多出空按钮。\r\n'
    '     【P113k】营地配置的勾选按「窗口 + 配置」分开存：两个标签可以各跑同一份配置的不同子集，互不覆盖。\r\n'
    '     【P113l】子列表状态按窗口分开存：一个窗口退回主列表，不会再让另一个还在子列表里的窗口卡住、点不动。\r\n'
    '     【P113m】2P 当房主一直报「邀请列表中未找到队友名字」已修：截歪的队友名字图不再存进角色名库，库里已有的空图会被跳过并重新截取。\r\n'
    '     【P113n】修「2P当房主报“找不到队友名字”」的残留：邀请失败后不再信任角色名库里的旧图，会强制重走一次「点好友→搜索→截图」重新采集。\r\n'
    '     【P113o】修「2P当房主报找不到队友名字」的真凶：以前复制队友名失败时会读到剪贴板残留（比如 vac），拿它去搜出路人、把路人的名字存进角色名库。现在复制前先写占位串校验，并且同名覆盖旧图、匹配从最新往最旧。\r\n'
    '     【P113p】营地子任务只在「2P 单人」时才交换 1P/2P 轨道与卡组；双人参与时严格按营地配置里写的顺序执行（以前双人也会交换，看到的 1P/2P 轨道是对调的）。\r\n'
    '     【P113q】秒杀写崩游戏的修复：以前「原字节未知」时仍把长度设成有效值，脉冲关会把 0 写进游戏代码（00 00 = add [eax],al）导致进程崩溃；现在定位、记录、写回三处都加了校验。\r\n'
    '       【P113r】公会任务配置与轨道整包换成老版本那套：预制轨道目录从 8 个子目录精简为 6 个，删掉了代码从不读取的「默认轨道」和没有生成代码、只是随包发布的「公会任务」；同时删掉 5 个零调用的死函数（公会/情侣顺序表生成、公会任务轨道改名）。\r\n'
    '       【P113s】修「公会任务列表的秒杀列整列变成 0」：列表被判到标签目录时，`.kill` 也只会去标签目录找，读不到就静默跳过；现在 `.kill` 按「标签优先、公共兜底」查找。\r\n'
    '       【P113t】自定卡槽同名图不再被丢弃：以前公共目录里与标签目录同名的图在加载时就被跳过，新截的图永远进不了内存；现在两份都保留，识别时先试标签目录、全对不上再试公共目录。\r\n'
    '  2) 营地行有「1P轨道」「2P轨道」两格：\r\n'
    '     1P 格固定显示「-」，右键直接打开这一行当前配置的营地列表；\r\n'
    '     2P 格显示这一行用的配置名（是默认配置时后面带「（默认）」，例如 1（默认）），\r\n'
    '     右键弹出「营地配置」窗口：新建… / 复制… / 重命名… / 删除 / 设为默认 / 编辑营地列表…。\r\n'
    '     左键 2P 格也是选配置（点一下直接打开这个窗口）。\r\n'
    '     【P113d】「删除」把整个配置目录移到程序目录下的 _backup_campconfigs\\<时间戳>\\，不会真丢；\r\n'
    '     【P113d】主列表里的营地行，1P 轨道格显示「-」，2P 轨道格只显示这一行生效的配置名。\r\n'
    '     【P113e】配置改名时会把「程序目录根、各标签目录根、用户参数\\自制列表」里所有列表的\r\n'
    '     引用一起改掉（以前只改 用户参数\\自制列表，导致 2\\2-主程序.txt 里的旧引用改不到）；\r\n'
    '     【P113e】营地行写的配置如果已不存在，2P 格显示「配置2（不存在）」，不再是笼统的 (无配置)。\r\n'
    '  3) 没指定配置的行用「默认配置」；默认配置被删掉会自动退回按名字排序的第一个。\r\n'
    '     「重命名…」会连目录一起改名，并把所有列表里引用这个配置的营地行、各标签的勾选文件、\r\n'
    '     默认标记一起改成新名字；重名或名字不合法会被拒绝，不会改一半。\r\n'
    '     重命名后如果某个列表还显示旧名字，就是那个文件没写成功（被占用），手工改一下即可。\r\n'
    '     设为默认只记一个标记（用户参数\\文本\\营地配置默认.txt），不改配置的名字和目录。\r\n'
    '  4) 你勾了哪些行、把轨道改成了什么，会单独存一份在\r\n'
    '     用户参数\\文本\\营地配置勾选\\<配置名>.txt，公共列表更新后你的勾选不会被冲掉。\r\n'
    '  5) 预制列表里每一行都是一个营地关卡，勾选的行会在运行时按顺序插到「任务-营地」后面执行，\r\n'
    '     轨道、卡组、局数、钥匙都按这一行自己的设置来；同一个列表里不同营地行可以用不同配置。\r\n'
    '  6) 每执行完一条营地关卡，会自动在营地任务面板第一行点「领取」：\r\n'
    '     固定坐标 (174,321)，一次点 10 下、间隔 300 毫秒（领完一行下面的会上移，所以只点同一个位置）。\r\n'
    '     想换位置：新建 附加程序\\文本\\营地领奖.txt，一行写一个「x y」，最多 4 行（每行都会点 10 下）。\r\n'
    '  7) 开始执行这条「任务-营地」时会先去营地并先领一次，避免上一次的奖励残留。\r\n'
    '  8) 营地关卡执行时会被强制分到 营地一区/二区，不会跑到别的岛去。\r\n'
    '\r\n'
    '【秒杀（内存补丁）】\r\n'
    '  选定不同关卡后，自动填入该关卡的推荐秒杀时间。仍可双击「秒杀」列手动修改当前行。\r\n'
    '  取消选关、确认同一关卡或重开列表时，保留已保存的值。\r\n'
    '  每行「秒杀」列 = 每隔多少毫秒把游戏改成「通关」一次；-1 / 「-」= 不秒杀，0 = 常驻。\r\n'
    '  大于 0 时是脉冲模式：打上补丁 → 保持「单次秒杀持续时间」（默认 120ms）→ 写回原字节 →\r\n'
    '  等满这一行的间隔 → 再打上。所以怪只有落在那一小段窗口里才会被秒，节奏与桌面版相同。\r\n'
    '  开关在「更多设置 → 普通任务秒杀」（默认已打开）、特殊BOSS秒杀（默认关）。\r\n'
    '  游戏是 Flash/CEF 运行时 JIT 出来的代码，特征码在私有可执行内存段里，\r\n'
    '  所以引擎现在会：先扫 exe 主模块 → 再扫全部可执行内存区；并且每 15 秒重定位一次\r\n'
    '  （关卡切换后 JIT 代码可能搬家）。\r\n'
    '  排查请直接看根目录的 秒杀日志.txt：\r\n'
    '    定位成功 / 在可执行内存区命中（共扫 N KB） / 立即秒杀(常驻)已打上 / 已恢复原字节\r\n'
    '    脉冲秒杀 间隔=…ms 单次持续=…ms（每 10 秒一条，说明脉冲模式在正常开关）\r\n'
    '    脉冲还原失败 地址=0x… 错误码=…    → 目标内存被改成只读，重开一局即可\r\n'
    '    未找到特征码（pid=…），3 秒后重试   → 游戏版本变了，需要改 用户参数\\文本\\秒杀站点.txt\r\n'
    '    秒杀开关没打开（更多设置 → 普通任务秒杀） → 去把开关勾上\r\n'
    '  自定义站点：用户参数\\文本\\秒杀站点.txt，每行\r\n'
    '    名称|特征码(空格分隔，?? 通配)|跳转偏移(-1=紧跟特征码)|跳转长度|方式\r\n'
    '    方式：fall = 把跳转改成 90 90（NOP，永远执行后面的代码）；\r\n'
    '          jmp  = 把跳转改成 E9（JMP，永远跳过后面的代码）。\r\n'
    '    口诀：偏移指向 74/75 这类 2 字节跳转 → 填 fall；\r\n'
    '          偏移指向 0F 85/0F 8D 这类 6 字节跳转 → 填 jmp。\r\n'
    '    内置四条：普通秒杀=fall、浮空BOSS=fall、特殊BOSS A/B=jmp。\r\n'
    '  「单次秒杀持续时间」也存在 用户参数\\文本\\执行器参数.txt（键名 单次秒杀持续时间=），\r\n'
    '  默认 120 毫秒；设太小怪可能来不及生成，设太大就接近常驻了。\r\n'
    '  【P110~P112】多开（4~5 个列表 / 8~10 个号）专门改过：\r\n'
    '    - 每个游戏进程按「pid + 进程创建时间」占一个固定槽位（最多 32 个），列表启停不会把\r\n'
    '      补丁记到别的进程名下，也不会拿旧进程的原字节往新进程里写（pid 复用）。\r\n'
    '    - 打补丁前、打补丁后、还原前都读一次内存比对字节；JIT 搬走代码后宁可不还原，\r\n'
    '      也不会把旧字节写进新代码（以前这是「进关卡半分钟后 2P 突然报游戏窗口已关闭」的崩溃源）。\r\n'
    '    - 找不到特征码的进程改成 3/6/15 秒退避，8~10 个号时全内存扫描还分成两轮，峰值 CPU 减半。\r\n'
    '    - 秒杀日志.txt 超过 8 MB 自动轮转成 .1 / .2 / .3；槽位真满了会记「秒杀槽位已满」。\r\n'
    '  执行器参数（缩放 / 放卡延迟 / 翻牌 / 更多设置）是整体配置：读写都只针对公共那份，\r\n'
    '  1P、2P 的服务器和二级密码保存在各列表目录的 用户参数\\文本\\账号参数.txt。\r\n'
    '  首次升级备份原参数。无法唯一确认归属的列表记入 账号参数迁移.log，请打开对应列表重新设置。\r\n'
    '  总控台复制整个列表时，副本的服务器和二级密码从空白设置开始。\r\n'
    '  想让「配置1 秒 BOSS、配置2 不秒」，改每行自己的「秒杀」列。\r\n'
    '\r\n'
    '【任务 → 标准版】\r\n'
    '  与高级列表并列。执行标准版时，按当前窗口的任务表顺序跑一遍。\r\n'
    '  右键关卡或 1P 轨道格打开标准版任务表，点退到主列表返回。\r\n'
    '  标准版默认锁定，可勾选任务。点击右上角解锁后可改关卡、局数和卡组，锁定状态按窗口保存。\r\n'
    '  战斗任务的卡组列可选 1～18，0 表示该账号不参加。新版房间由执行器切到对应页后选组。\r\n'
    '  勇士每行只填一个局数，按 1P、2P 卡组决定参与账号。主刷图换关使用推荐时间，也可在秒杀列手动修改。\r\n'
    '  刷图前使用双倍卡 ×2，刷图后使用双倍卡 ×1。旧配置的双倍卡星期和勾选状态迁移到两条用卡任务。\r\n'
    '  旧 23 行升级时补一条默认未勾选的单164。格式错误会提示并禁止启动。\r\n'
    '  主刷图第 17 列用 - 表示推荐时间，填写整数则采用手动值。\r\n'
    '  放卡用窗口目录自己的 k1p.txt 与 k2p.txt，公会沿用原预制轨道。\r\n'
    '  循环跨服是末项，18:58 起不再开新一轮；关闭时跳过。普通高级列表也可以嵌套调用。\r\n'
    '  总控台「标准」左侧勾选要修改的窗口。右侧选关卡和次数，应用后更新刷图表的第一行。\r\n'
    '  点「高级」可编辑完整的刷图表。以首个勾选窗口为起点，添加、更新、删除或调整行顺序。\r\n'
    '  例如把「神殿 70」改成「神殿 35」「深渊 35」，再应用到勾选窗口。\r\n'
    '\r\n'
    '【总控台表格】\r\n'
    '  勾选 / 序号 / 状态 / 列表 / 任务名 / 关卡 / 最近错误 / 操作，\r\n'
    '  表头可点排序，列宽可拖，行可拖换顺序，表头可拖换列，双击「列表」格可给标签改名，\r\n'
    '  行内可单独启停，底部是错误流。\r\n'
    '  运行中也能改名、拖行、拖列、排序、勾选；删除和复制只拦正在跑的那个标签，\r\n'
    '  新增列表若会改变运行中标签的内部位置，会提示先停止该标签。\r\n'
    '  双击「序号」可改为 1 到 16 中尚未占用的值。新增和复制列表自动选空闲序号。\r\n'
    '\r\n'
    '【命令行开关（轨道执行器）】\r\n'
     '\r\n'
     '【QQ 机器人（P174）】\r\n'
     '  QQ 中使用「状态」或「状态 k橘」可请求即时上报。平时每 10 分钟上报一次。\r\n'
     '  「启动 勾选」按各在线主机的勾选项和序号间隔 30 秒启动；「停止 全部」取消等待队列。\r\n'
     '  「刷图 云电脑A 全部 神殿 35，深渊 35」替换目标窗口两条双倍卡之间的刷图表。\r\n'
     '  「刷图 全部 神殿 70」把符合条件的在线窗口刷图表替换为单行。总控台入口为「标准」。\r\n'
     '  「预览 云电脑A k橘」「预览 云电脑A」「预览 全部」只读查询，按窗口逐行显示刷图。\r\n'
     '  在机器人配置中填写 alert_group_openid 可向指定 QQ 群发送新错误告警。\r\n'
     '  部署：选一台云电脑当中心，跑 qqbot\\main.py（先在 config.json 填 appsecret 与令牌）；\r\n'
     '  其余云电脑在 用户参数\\文本\\执行器参数.txt 里加三行：QQ中心地址 / QQ机器名 / QQ上报令牌。\r\n'
     '  入口是 qqbot\\start.bat；详细见 qqbot\\使用说明.txt 与 docs\\QQ机器人-状态与远程控制方案.md。\r\n'
    '  --no-update          不检查更新\r\n'
    '  --single             兼容旧参数（现在本来就是单进程，无实际差别）\r\n'
    '  --configtest         写 configtest.log，检查公共/独立配置解析\r\n'
    '  --camptest           写 camptest.log，自测营地多配置：列配置 / 默认 / 载入 / 存读配置名 / 插入\r\n'
    '  --campdltest         写 campdltest.log，自测「营地配置」窗口能否正常创建\r\n'
    '  --p113itest          写 p113itest.log，自测营地轨道只在配置目录里解析（裸名展开 / 不串标签目录）\r\n'
    '  --p113jtest          写 p113jtest.log，自测关卡表重复载入不累加（营地 6 行不会变成 12）\r\n'
    '  --p113ktest          写 p113ktest.log，自测营地勾选按窗口分开存（两窗口互不覆盖）\r\n'
    '  --p113ltest          写 p113ltest.log，自测子列表状态按窗口独立（一个窗口退回不影响另一个）\r\n'
    '  --p113mtest          写 p113mtest.log，自测队友名字截图有效性判定（空图必须判为无效）\r\n'
    '  --p113otest          д p113otest.log，自测剪贴板占位串与角色名合法性判断\r\n'
    '  --p113ptest          营地子任务 1P/2P 交换条件自测，日志写到 轨道执行器\\p113ptest.log\r\n'
    '  --p113qtest          写 p113qtest.log，自测「原字节未知时不写内存」与「有原字节时正常还原」\r\n'
    '  --p113ttest          写 p113ttest.log，自测自定卡槽同名图合并、独立加载以及候选卡像素匹配\r\n'
    '  --tracktest[:名字]   写 tracktest.log，逐标签检查「N\\ 优先、公共根回落」的轨道解析\r\n'
    '  --killtest:<pid>     写 killtest.log，只看四条秒杀站点能不能在进程里定位到\r\n'
    '  --killpatch:<pid>    写 killpatch.log，定位→打补丁→读回→立刻还原（验证用，会短暂改游戏内存）\r\n'
    '\r\n'
    '详细文档见源码仓库 docs/ 目录。\r\n'
)


def main():
    zip_only = '--zip-only' in sys.argv
    installer_only = '--installer-only' in sys.argv
    if not zip_only and '--no-build' not in sys.argv:
        build_solution()
    dist = Path(DIST)
    dist.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='fvm-release-', dir=dist) as work:
        work = Path(work)
        staging = work / NAME
        assemble_release(staging)
        archive = Path(shutil.make_archive(str(work / NAME), 'zip', work, NAME))
        release_manifest.verify_archive(archive, staging, NAME + '/')
        if not zip_only:
            installer = work / '更新包.exe'
            make_installer.build_installer(staging, installer)
        if not installer_only:
            alias = work / 'FvmTrack-v6.7.2-x64.zip'
            shutil.copyfile(archive, alias)
            os.replace(alias, dist / alias.name)
            os.replace(archive, dist / archive.name)
        if not zip_only:
            target = dist / INSTALLER
            os.replace(installer, target)
            print(f'发布完成：{target}')


if __name__ == '__main__':
    sys.exit(main())
