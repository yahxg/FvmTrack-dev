"""从执行器启动逻辑展开发布资源，并检查最终交付物。"""

from pathlib import Path
import hashlib
import re
import zipfile


PROGRAMS = ("轨道执行器", "轨道编辑器", "轨道模拟器", "综合截图工具", "骏卡充值")
USER_DIRS = ("文本", "自定卡槽", "自定图像", "自定卡片", "角色名", "清理背包", "兑换物品",
             "强化方案", "宝石方案", "垫卡方案", "目标卡片", "邮寄物品", "邮寄卡片",
             "自制轨道", "自制列表", "QQ头像", "截图教程")
EXCLUDED = {"账号参数.txt", "归属.txt", "执行器参数.txt", "大厅名.txt", "大厅名调试.txt", "名字截取调试.txt",
            "等级信息.txt", "记录信息.dat", "骏卡池.txt", "骏卡日氪.txt", "junka_last.json",
            "总控台.ini", "列表序号.txt", "日志.txt", "导入来源.txt", "列表名称.txt"}


def read_text(data):
    try:
        return data.decode("utf-8-sig")
    except UnicodeDecodeError:
        return data.decode("gbk")


GUILD_LIST = "预制列表/公会任务.txt"
GUILD_PLACEHOLDER = "预制轨道/公会任务/1_生命之水.txt"
GUILD_OVERWRITE = "updater/guild-overwrite.txt"


def guild_overwrite_paths(read):
    paths = {GUILD_LIST, GUILD_LIST + ".kill"}
    for line in read_text(read(GUILD_LIST)).splitlines()[2:]:
        if not line.strip() or "\t" in line:
            continue
        name = re.sub(r"^(?:\d+\|)?(?:<[^>]*>)?", "", line.strip()).replace("\\", "/")
        if name in ("", "-", "+", "++", GUILD_PLACEHOLDER):
            continue
        if not re.fullmatch(r"(?:预制轨道/(?:[^/:*?\"<>|]+/)*[^/:*?\"<>|]+|k[12]p)\.txt", name):
            raise ValueError(f"公会任务含有不支持的轨道引用：{line}")
        if any(part in (".", "..") for part in name.split("/")):
            raise ValueError(f"公会任务轨道越出安装目录：{line}")
        paths.add(name)
    return sorted(paths)


def required_assets(read):
    appendix = read_text(read("附加程序/依赖文件.txt"))
    for line in appendix.splitlines():
        if line.strip():
            yield line.strip().replace("\\", "/")
    for name in PROGRAMS:
        yield name + ".exe"
    for name in USER_DIRS:
        yield "用户参数/" + name
    yield "用户参数/综合截图工具.exe"
    yield "资源文件/Track_初始.txt"
    yield "附加程序/工具/junka_pay.exe"
    yield "1/1-主程序.txt"
    yield "Miniz-LICENSE.txt"
    yield "release-version.txt"
    yield "release-notice.txt"
    yield "track-defaults.json"
    yield "updater/update_worker.ps1"
    yield "updater/update-public-key.xml"
    yield "预制列表/打卡.txt"
    yield "k1p.txt"
    yield "k2p.txt"
    yield GUILD_OVERWRITE
    yield from guild_overwrite_paths(read)
    for name in ("main.py", "config.json", "start.bat", "使用说明.txt"):
        yield "qqbot/" + name

    for name in ("普通关卡", "关卡全称表", "强化参数", "选卡翻页位置", "公会任务顺序表", "情侣任务顺序表", "龙图"):
        yield f"附加程序/文本/{name}.txt"
    for folder in ("大赛任务", "大赛最优解"):
        for issue in range(1, 9):
            yield f"附加程序/文本/{folder}/综合{issue}期.txt"
    for name in ("麦芽糖", "麦芽糖一转", "棉花糖", "棉花糖一转", "棉花糖二转"):
        yield f"附加程序/覆盖区域/{name}.txt"
    for name in ("请求提交中", "绑定防御卡", "绑定四叶草", "绑定防御卡和四叶草"):
        yield f"附加程序/图片/合成/提示/{name}.png"
    for name in ("B普通材料", "C稀有材料", "D普通配方1", "E普通配方2", "F稀有配方",
                 "H初级技能书1", "I初级技能书2", "J高级技能书1", "K高级技能书2",
                 "L终极技能书1", "M终极技能书2", "R透明底色"):
        yield f"附加程序/图片/物品/底色/{name}.png"
    for name in ("2倍经验", "3倍经验", "5倍经验", "2倍道具", "3倍道具", "5倍道具",
                 "新人大礼包", "十三香礼包", "四草", "空格"):
        yield f"附加程序/图片/物品/特殊/{name}.png"
    for name in ("动态验证/问题.png", "图片/关卡/内置地图/音乐夜.png", "图片/卡槽/缺少卡槽截图.png",
                 "图片/卡槽/木塞子.png", "图片/服务器/游币兑换.png", "图片/服务器/请输入.png"):
        yield f"附加程序/{name}"
    ranges = (("图片/等级", 1, 80), ("图片/物品/卡包", 3, 11), ("图片/合成/香料", 0, 11),
              ("图片/合成/四叶草", 0, 12), ("图片/合成/水晶", 0, 1),
              ("数字/成功率", 0, 12), ("数字/成功率_win7", 0, 12), ("数字/物品数量", 0, 9),
              ("图片/VIP", 0, 14), ("图片/星级", 1, 16), ("图片/卡片模板", 0, 3),
              ("图片/战利品滚动条", 0, 3), ("图片/服务器", 1, 6))
    for folder, first, last in ranges:
        for value in range(first, last + 1):
            yield f"附加程序/{folder}/{value}.png"
    for folder, last in (("列表房间号", 10), ("房间内房间号", 10), ("跨服房间内房间号", 9), ("火苗", 9)):
        for suffix in ("", "_win7"):
            for value in range(last + 1):
                yield f"附加程序/数字/{folder}{suffix}/{value}.png"

    for name in read_text(read("附加程序/图片目录.txt")).splitlines():
        if name.endswith(".png"):
            yield f"附加程序/图片/界面/{name}"
    ticket_root = "附加程序/图片/物品/门票"
    ticket_list = f"{ticket_root}/门票顺序.txt"
    yield ticket_list
    suffixes = ("",)
    for name in read_text(read(ticket_list)).splitlines()[1:]:
        if name == "--徽章类--":
            suffixes = ("A", "B")
        elif name:
            for suffix in suffixes:
                yield f"{ticket_root}/{name}{suffix}.png"

    clock = read_text(read("预制列表/打卡.txt")).splitlines()
    for index, line in enumerate(clock):
        if line.startswith("1\t"):
            for track in clock[index + 1:index + 3]:
                if track and track != "-":
                    yield track.replace("\\", "/")


def excluded(relative):
    name = Path(relative).name
    return (name in EXCLUDED or any(part in {"执行记录", "自动备份", "报错信息", "__pycache__", "日志", "状态"}
                                     for part in Path(relative).parts)
            or name.lower().endswith((".log", ".pyc", ".tmp")) or name.lower().startswith("error-alerts.sqlite3")
            or ".bak" in name.lower()
            or relative.replace("\\", "/").startswith(("用户参数/自制列表/", "用户参数/自制轨道/")))


def default_standard_tracks(paths, read):
    for path in paths:
        label, separator, filename = path.partition("/")
        if not separator or filename != label + "-主程序.txt":
            continue
        main_rows = [line.split("\t") for line in read_text(read(path)).splitlines()]
        if not any(row[:3] == ["1", "5", "6"] for row in main_rows):
            continue
        standard = f"{label}/标准版.txt"
        if standard in paths:
            rows = [line.split("\t") for line in read_text(read(standard)).splitlines()]
            battle = [row for row in rows if len(row) >= 17 and row[0] == "1" and int(row[1]) < 18 and row[1] != "5"]
            players = tuple(player for player in (1, 2) if any(int(row[player + 3]) > 0 for row in battle))
        else:
            # 执行器默认生成的标准版主刷图启用两个账号。
            players = (1, 2)
        for player in players:
            yield f"{label}/k{player}p.txt"


def verify_archive(archive_path, staging, prefix=""):
    with zipfile.ZipFile(archive_path) as archive:
        paths = {name[len(prefix):].rstrip("/") for name in archive.namelist() if name.startswith(prefix)}
        def read(name):
            return archive.read(prefix + name)

        required = set(required_assets(read)) | set(default_standard_tracks(paths, read))
        missing = sorted(required - paths)
        invalid = sorted(name for name in paths if excluded(name))
        forced = guild_overwrite_paths(read)
        if read(GUILD_OVERWRITE).decode("utf-8").splitlines() != forced:
            raise RuntimeError("公会任务覆盖清单与实际轨道引用不符")
        for name in forced:
            if read(name) != (staging / name).read_bytes():
                raise RuntimeError(f"公会任务文件与打包来源不符：{name}")
        corrupted = archive.testzip()
        if missing or invalid or corrupted:
            raise RuntimeError(f"发布内容无法校验。缺少={missing} 不应发布={invalid} 损坏={corrupted}")
        for name in (*[name + ".exe" for name in PROGRAMS], "qqbot/main.py"):
            if hashlib.sha256(archive.read(prefix + name)).digest() != hashlib.sha256((staging / name).read_bytes()).digest():
                raise RuntimeError(f"发布内容与当次构建不符：{name}")
