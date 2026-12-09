# -*- coding: utf-8 -*-
"""FvmTrack 用户参数迁移工具（一次性/可重复执行，幂等）。

背景：执行器改为多实例后，每个实例有独立的私有数据目录（`用户参数` / `执行记录` /
`自动备份` / `报错信息` / `合成` / `战利品统计` / `日志`）。执行器首次启动某个实例时会
自动用 xcopy 播种，**本脚本用于批量预置、备份与校验**，也可在实例已经跑起来之后再迁移。

用法示例：
    # 把 轨道执行器\\用户参数 播种到 4 个实例（默认目标 %LOCALAPPDATA%\\FvmTrack\\data\\instances）
    python docs/migrate.py --source "轨道执行器" --instances 1,2,3,4

    # 只看看会做什么
    python docs/migrate.py --source "轨道执行器" --instances 1 --dry-run

    # 指定目标根目录（便携模式，比如放在 U 盘）
    python docs/migrate.py --source "轨道执行器" --target-root "D:\\FvmTrack\\data" --instances 1,2

    # 迁移后校验（只读，不写任何文件）
    python docs/migrate.py --source "轨道执行器" --instances 1,2,3,4 --check-only
"""

from __future__ import print_function

import argparse
import os
import shutil
import sys
import time

# 私有目录：执行器会往这些目录里写，必须每实例一份
PRIVATE_DIRS = [
    "用户参数",
    "执行记录",
    "自动备份",
    "报错信息",
    "合成",
    "战利品统计",
    "日志",
]

# 其中只有这几类需要播种初始内容；其余由执行器自己建
SEED_DIRS = ["用户参数"]

# 相对 用户参数 的关键文件（缺失会在启动时报「缺少依赖文件」）
REQUIRED_IN_USER_PARAM = [
    os.path.join("文本", "执行器参数.txt"),
]

MAX_TASK_FIELDS = 16


def log(msg):
    print(msg)


def default_target_root():
    base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return os.path.join(base, "FvmTrack", "data")


def check_list_file(path):
    """粗校验高级任务列表文件：首行 列表版本号 / openid / 锁定，随后每两行一条任务。"""
    try:
        with open(path, "rb") as handle:
            raw = handle.read()
    except IOError as exc:
        return "无法读取：%s" % exc
    if raw[:3] == b"\xef\xbb\xbf":
        raw = raw[3:]
    try:
        text = raw.decode("gbk")
    except UnicodeDecodeError:
        try:
            text = raw.decode("utf-8")
        except UnicodeDecodeError:
            return "编码既不是 GBK 也不是 UTF-8"
    lines = [line.rstrip("\r") for line in text.split("\n")]
    lines = [line for line in lines if line.strip()]
    if not lines:
        return "空文件"
    head = lines[0]
    if not (head.startswith("列表版本号=") or head.startswith("openid=")):
        return "首行不是 列表版本号= / openid="
    body = lines[1:]
    while body and body[0].startswith(("openid=", "锁定=")):
        body = body[1:]
    if len(body) % 2 != 0:
        return "任务行数不是偶数（%d 行）" % len(body)
    for index in range(0, len(body), 2):
        fields = body[index].split("\t")
        if len(fields) != MAX_TASK_FIELDS:
            return "第 %d 条任务的字段数为 %d（应为 %d）" % (
                index // 2 + 1,
                len(fields),
                MAX_TASK_FIELDS,
            )
    return None


def collect_checks(target_dir):
    """返回 (ok列表, 问题列表)。"""
    ok = []
    problems = []
    for rel in REQUIRED_IN_USER_PARAM:
        path = os.path.join(target_dir, "用户参数", rel)
        if os.path.isfile(path):
            ok.append(os.path.join("用户参数", rel))
        else:
            problems.append("缺少 %s" % os.path.join("用户参数", rel))

    list_dir = os.path.join(target_dir, "用户参数", "自制列表")
    if os.path.isdir(list_dir):
        names = [n for n in os.listdir(list_dir) if n.lower().endswith(".txt")]
        if not names:
            problems.append("用户参数\\自制列表 为空（执行器会回落到 预制列表）")
        for name in names:
            error = check_list_file(os.path.join(list_dir, name))
            if error:
                problems.append("自制列表\\%s：%s" % (name, error))
            else:
                ok.append("自制列表\\%s" % name)

    track_dir = os.path.join(target_dir, "用户参数", "自制轨道")
    if os.path.isdir(track_dir):
        for name in [n for n in os.listdir(track_dir) if n.lower().endswith(".txt")]:
            path = os.path.join(track_dir, name)
            if os.sep + "承载轨道" + os.sep in path:
                problems.append("自制轨道\\%s：承载轨道不可直接执行" % name)
            else:
                ok.append("自制轨道\\%s" % name)
    return ok, problems


def backup_if_exists(path, stamp):
    if not os.path.exists(path):
        return None
    target = "%s.bak-%s" % (path, stamp)
    counter = 1
    while os.path.exists(target):
        target = "%s.bak-%s-%d" % (path, stamp, counter)
        counter += 1
    shutil.copytree(path, target)
    return target


def copy_tree(src, dst):
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    shutil.copytree(src, dst)


def main():
    parser = argparse.ArgumentParser(description="FvmTrack 用户参数迁移工具")
    parser.add_argument("--source", default=".", help="部署目录（含 用户参数 的那个目录，通常是 轨道执行器）")
    parser.add_argument("--target-root", default=None, help="实例数据根目录，默认 %%LOCALAPPDATA%%\\FvmTrack\\data")
    parser.add_argument("--instances", default="1", help="实例号列表，逗号分隔，例如 1,2,3,4")
    parser.add_argument("--dry-run", action="store_true", help="只打印计划，不写文件")
    parser.add_argument("--check-only", action="store_true", help="只做校验，不迁移")
    parser.add_argument("--no-backup", action="store_true", help="覆盖前不备份（不推荐）")
    args = parser.parse_args()

    source = os.path.abspath(args.source)
    if not os.path.isdir(os.path.join(source, "用户参数")):
        log("错误：%s 下没有 用户参数 目录，--source 应指向部署目录" % source)
        return 2

    target_root = os.path.abspath(args.target_root or default_target_root())
    try:
        instance_ids = [int(part) for part in args.instances.split(",") if part.strip()]
    except ValueError:
        log("错误：--instances 需要是逗号分隔的整数")
        return 2
    if not instance_ids:
        log("错误：--instances 为空")
        return 2

    log("source     : %s" % source)
    log("target root: %s" % target_root)
    log("instances  : %s" % ", ".join(str(i) for i in instance_ids))
    log("")

    if not args.check_only:
        stamp = time.strftime("%Y%m%d-%H%M%S")
        for instance_id in instance_ids:
            instance_dir = os.path.join(target_root, "instances", str(instance_id))
            log("[实例 %d] %s" % (instance_id, instance_dir))
            if not os.path.isdir(instance_dir):
                log("  创建目录")
                if not args.dry_run:
                    os.makedirs(instance_dir)
            for name in SEED_DIRS:
                src = os.path.join(source, name)
                if not os.path.isdir(src):
                    log("  跳过 %s（源目录不存在）" % name)
                    continue
                dst = os.path.join(instance_dir, name)
                if os.path.exists(dst) and not args.no_backup:
                    if args.dry_run:
                        log("  备份 %s -> %s.bak-%s" % (name, name, stamp))
                    else:
                        saved = backup_if_exists(dst, stamp)
                        log("  备份 %s -> %s" % (name, os.path.basename(saved)))
                elif os.path.exists(dst):
                    log("  覆盖 %s（未备份）" % name)
                else:
                    log("  播种 %s" % name)
                if not args.dry_run:
                    copy_tree(src, dst)
            for name in PRIVATE_DIRS:
                dst = os.path.join(instance_dir, name)
                if not os.path.isdir(dst):
                    log("  创建空目录 %s" % name)
                    if not args.dry_run:
                        os.makedirs(dst)
            log("")

    log("=" * 60)
    log("校验")
    total_problem = 0
    for instance_id in instance_ids:
        instance_dir = os.path.join(target_root, "instances", str(instance_id))
        if args.dry_run and not os.path.isdir(instance_dir):
            log("[实例 %d] 跳过（dry-run，目录尚未创建）" % instance_id)
            continue
        ok, problems = collect_checks(instance_dir)
        log("[实例 %d] 通过 %d 项，问题 %d 项" % (instance_id, len(ok), len(problems)))
        for item in ok[:8]:
            log("  ok   %s" % item)
        if len(ok) > 8:
            log("  ...  另有 %d 项" % (len(ok) - 8))
        for item in problems:
            log("  问题 %s" % item)
        total_problem += len(problems)
    log("")
    if total_problem == 0:
        log("结论：迁移完成，未发现问题。")
        return 0
    log("结论：有 %d 个问题需要处理（多为首次使用尚未生成的文件，可忽略）。" % total_problem)
    return 1


if __name__ == "__main__":
    sys.exit(main())
