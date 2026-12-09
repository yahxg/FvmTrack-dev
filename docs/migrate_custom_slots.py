"""按现有标签顺序迁移旧版公共自定卡槽，默认仅显示迁移计划。"""

import argparse
from pathlib import Path
import shutil

from release_manifest import read_text


def migrate(root, apply):
    pictures = root / "用户参数" / "自定卡槽"
    ownership = pictures / "归属.txt"
    if not ownership.is_file():
        return 0

    numbered = [root / str(index) for index in range(1, 17)]
    named = sorted((path for path in root.iterdir()
                    if not path.name.startswith(".") and not path.name.isdecimal()
                    and (path / "用户参数").is_dir()),
                   key=lambda path: path.name.encode("gbk"))
    folders = ([path for path in numbered if path.is_dir()] + named)[:16]
    owners = {}
    for line in read_text(ownership.read_bytes()).splitlines():
        if not line.strip():
            continue
        name, sep, values = line.partition("\t")
        if not sep or not name:
            raise ValueError("归属记录格式不完整，请先整理")
        ids = tuple(int(value.strip()) for value in values.split(","))
        if not ids or any(index < 0 or index > len(folders) for index in ids):
            raise ValueError(f"旧归属编号与当前标签不符：{name}")
        owners[name] = ids

    plan = []
    backup = root / ".custom-slots-legacy"
    for image in sorted(pictures.glob("*.png")):
        base, _, priority = image.stem.rpartition("_")
        ids = owners.get(image.stem, owners.get(base if priority.lstrip("-").isdigit() else image.stem, (0,)))
        if 0 not in ids:
            targets = [folders[index - 1] / "用户参数" / "自定卡槽" / image.name for index in set(ids)]
            plan.append((image, targets))

    for image, targets in plan:
        print(f"{image.name} → " + "、".join(str(target.relative_to(root)) for target in targets))
    if not apply:
        return len(plan)
    if (backup / ownership.name).exists() or any((backup / image.name).exists() for image, _ in plan):
        raise FileExistsError(f"已有迁移备份，请先检查：{backup}")
    backup.mkdir(exist_ok=True)
    for image, targets in plan:
        for target in targets:
            target.parent.mkdir(parents=True, exist_ok=True)
            if not target.exists():
                new_file = target.with_suffix(".png.migration-tmp")
                shutil.copy2(image, new_file)
                new_file.rename(target)
    for image, _ in plan:
        image.rename(backup / image.name)
    ownership.rename(backup / ownership.name)
    return len(plan)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="轨道执行器所在目录")
    parser.add_argument("--apply", action="store_true", help="确认标签顺序后写入，并备份旧公共截图")
    args = parser.parse_args()
    print(f"匹配到 {migrate(args.root.resolve(strict=True), args.apply)} 张旧版专用截图")
