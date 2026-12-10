"""验证正式自解压更新包的全新安装、覆盖保护和失败回滚。"""

import ctypes
from ctypes import wintypes
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zipfile


from package import INSTALLER, VERSION

PACKAGE = Path(__file__).resolve().parents[1] / "dist" / INSTALLER
RUN_LOG = "安装错误.log"


def check_native(package):
    data = package.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    assert data[pe:pe + 4] == b"PE\0\0"
    assert struct.unpack_from("<H", data, pe + 4)[0] == 0x8664
    assert struct.unpack_from("<H", data, pe + 24)[0] == 0x20B
    assert struct.unpack_from("<I", data, pe + 24 + 112 + 14 * 8)[0] == 0


def run(target, succeeded=True):
    package = target / PACKAGE.name
    result = subprocess.run([str(package), "/quiet"], cwd=target, timeout=25)
    assert (result.returncode == 0) == succeeded, f"安装进程退出码 {result.returncode}"
    assert not list(target.glob(".fvm-install*")), "安装遗留了暂存目录或锁"


def verify_clean_install(target, archive):
    run(target)
    for member in archive.infolist():
        installed = target / member.filename
        if member.is_dir():
            assert installed.is_dir(), member.filename
        else:
            assert installed.read_bytes() == archive.read(member), member.filename


def fixtures(target):
    values = {
        "总控台.ini": b"timer=\nchecked=\n",
        "qqbot/config.json": b'{"enable_qq": false, "token": "installer-fixture"}',
        "1/1-主程序.txt": b"fixture: user list\r\n",
        "1/用户参数/文本/账号参数.txt": b"fixture: list accounts\r\n",
        "用户参数/文本/旧版账号参数备份.bak": b"fixture: legacy accounts\r\n",
        "预制列表/打卡.txt": b"fixture: clock tasks\r\n",
        "预制列表/营地配置/自定义.txt": b"fixture: camp tasks\r\n",
        "附加程序/文本/骏卡池.txt": b"fixture: card pool\r\n",
    }
    for name, data in values.items():
        path = target / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    return values


def verify_rollback(target, archive, protected):
    before = target / "Miniz-LICENSE.txt"
    blocked = target / "qqbot/main.py"
    first = archive.getinfo("Miniz-LICENSE.txt").header_offset
    second = archive.getinfo("qqbot/main.py").header_offset
    assert first < second
    before.write_bytes(b"old license")
    blocked.write_bytes(b"# old robot script\n")
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
        wintypes.DWORD, wintypes.HANDLE,
    ]
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    # 允许读取和备份，但禁止替换这一份文件。前面的文件必须回滚。
    handle = kernel.CreateFileW(str(blocked), 0x80000000, 3, None, 3, 0, None)
    assert handle not in (None, ctypes.c_void_p(-1).value)
    try:
        run(target, succeeded=False)
    finally:
        kernel.CloseHandle(handle)
    assert before.read_bytes() == b"old license"
    assert blocked.read_bytes() == b"# old robot script\n"
    assert all((target / path).read_bytes() == data for path, data in protected.items())
    error = (target / RUN_LOG).read_text(encoding="utf-8")
    assert "无法写入文件 qqbot\\main.py" in error, error


def verify_upgrade(target, archive, protected):
    executor = target / "轨道执行器.exe"
    executor.write_bytes(b"old executor")
    run(target)
    for name in ("轨道执行器.exe", "qqbot/main.py", "Miniz-LICENSE.txt"):
        assert (target / name).read_bytes() == archive.read(name), name
    assert all((target / path).read_bytes() == data for path, data in protected.items())


def main():
    check_native(PACKAGE)
    with zipfile.ZipFile(PACKAGE) as archive, tempfile.TemporaryDirectory(prefix="fvm-native-installer-") as temp:
        target = Path(temp) / "安装验收 目录"
        target.mkdir()
        shutil.copy2(PACKAGE, target / PACKAGE.name)
        verify_clean_install(target, archive)
        print("原生 x64 引导器，空目录安装和空目录资源通过", flush=True)
        protected = fixtures(target)
        verify_rollback(target, archive, protected)
        print("文件占用时退出、回滚并留存错误日志通过", flush=True)
        verify_upgrade(target, archive, protected)
        print(f"覆盖升级通过，{len(protected)} 项用户文件保持原样", flush=True)

        (target / "release-version.txt").write_text("0.12.1\n", encoding="ascii")
        private = target / "1/用户参数"
        (private / "旧配置.txt").write_bytes(b"old settings")
        guild_list = "预制列表/公会任务.txt"
        guild_track = "预制轨道/通用轨道/15雷城/5音乐夜.txt"
        for rel in (guild_list, guild_track):
            path = target / "1" / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"old guild data")
        run(target)
        reset_single_window = VERSION == "0.12.2"
        assert (private / "文本").is_dir()
        if reset_single_window:
            assert not (private / "旧配置.txt").exists()
            assert not (private / "文本/账号参数.txt").exists()
        else:
            assert (private / "旧配置.txt").read_bytes() == b"old settings"
        assert all((target / rel).read_bytes() == data for rel, data in protected.items()
                   if not reset_single_window or not rel.startswith("1/用户参数/"))
        for rel in (guild_list, guild_track):
            assert (target / rel).read_bytes() == archive.read(rel)
            assert (target / "1" / rel).read_bytes() == archive.read(rel)
        (private / "同版配置.txt").write_bytes(b"same-version settings")
        run(target)
        assert (private / "同版配置.txt").read_bytes() == b"same-version settings"
        profile_result = "重置" if reset_single_window else "保留"
        print(f"跨版本{profile_result}单窗口用户参数，覆盖标签公会文件，同版重装保留配置", flush=True)


if __name__ == "__main__":
    main()
