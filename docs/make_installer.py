# -*- coding: utf-8 -*-
"""从同次、已组装的发布目录生成自解压 EXE。"""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if __package__:
    from . import release_manifest
else:
    import release_manifest


DOCS = Path(__file__).resolve().parent
def find_msbuild():
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)"),
                   "Microsoft Visual Studio", "Installer", "vswhere.exe")
    if not vswhere.is_file():
        raise FileNotFoundError(f"找不到 Visual Studio 构建工具定位程序：{vswhere}")
    install_path = subprocess.check_output(
        [str(vswhere), "-latest", "-products", "*", "-requires", "Microsoft.Component.MSBuild",
         "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath", "-utf8"],
        text=True, encoding="utf-8"
    ).strip()
    if not install_path:
        raise FileNotFoundError("找不到 Visual Studio 的 MSBuild")
    return Path(install_path, "MSBuild", "Current", "Bin", "MSBuild.exe")


def build_installer(staging, target):
    with tempfile.TemporaryDirectory(prefix="installer-", dir=target.parent) as temporary:
        work = Path(temporary)
        stub = work / "stub.exe"
        subprocess.run([
            str(find_msbuild()), str(DOCS / "installer_stub.vcxproj"), "/nologo", "/verbosity:minimal",
            "/p:Configuration=Release", "/p:Platform=x64",
            "/p:OutDir=" + str(work) + "/", "/p:IntDir=" + str(work / "obj") + "/",
        ], check=True)
        archive = Path(shutil.make_archive(str(work / "payload"), "zip", staging))
        with target.open("wb") as output:
            for source in (stub, archive):
                with source.open("rb") as stream:
                    shutil.copyfileobj(stream, output)
        release_manifest.verify_archive(target, staging)


if __name__ == "__main__":
    import package

    sys.argv.append("--installer-only")
    package.main()
