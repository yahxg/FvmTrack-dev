"""验证全新安装及同版覆盖时，启动成功的公告只弹一次。"""

import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

from package import DIST, INSTALLER, VERSION


USER32 = ctypes.WinDLL('user32', use_last_error=True)
ENUM_WINDOWS = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
USER32.EnumWindows.argtypes = ENUM_WINDOWS, wintypes.LPARAM
USER32.GetWindowThreadProcessId.argtypes = wintypes.HWND, ctypes.POINTER(wintypes.DWORD)
USER32.GetWindowTextW.argtypes = wintypes.HWND, wintypes.LPWSTR, ctypes.c_int
USER32.IsWindowVisible.argtypes = (wintypes.HWND,)
USER32.PostMessageW.argtypes = wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM


def find_dialog(title, pid=None):
    result = []

    @ENUM_WINDOWS
    def inspect(hwnd, _):
        owner = wintypes.DWORD()
        USER32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if (pid is None or owner.value == pid) and USER32.IsWindowVisible(hwnd):
            caption = ctypes.create_unicode_buffer(120)
            USER32.GetWindowTextW(hwnd, caption, len(caption))
            if caption.value == title:
                result.append(hwnd)
        return True

    USER32.EnumWindows(inspect, 0)
    return result[0] if result else None


def notice_dialog(pid):
    return find_dialog('更新公告', pid)


def confirm_notice(hwnd):
    assert USER32.PostMessageW(hwnd, 0x0111, 1, 0)  # WM_COMMAND, IDOK


def wait_for(predicate, message):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        if value := predicate():
            return value
        time.sleep(0.1)
    raise AssertionError(message)


def install(root):
    package = root / INSTALLER
    shutil.copyfile(Path(DIST, INSTALLER), package)
    try:
        subprocess.run([str(package), '/quiet'], cwd=root, check=True, timeout=45,
                       creationflags=subprocess.CREATE_NO_WINDOW)
    finally:
        package.unlink()


def start(root, popup_expected):
    marker = root / '用户参数' / '更新公告' / f'{VERSION}.seen'
    health = root / 'test-health'
    env = dict(os.environ, FVM_UPDATE_HEALTH=str(health))
    app = subprocess.Popen([str(root / '轨道执行器.exe'), '--no-update'], cwd=root, env=env)
    try:
        wait_for(health.is_file, '执行器未确认启动')
        assert health.read_text(encoding='ascii') == VERSION
        if popup_expected:
            wait_for(lambda: notice_dialog(app.pid), '首次启动未显示公告')
            assert marker.read_text(encoding='ascii') == VERSION
        else:
            for _ in range(15):
                assert not notice_dialog(app.pid), '同一版本重复显示公告'
                time.sleep(0.1)
        assert app.poll() is None
    finally:
        if app.poll() is None:
            app.terminate()
            app.wait(timeout=10)
        health.unlink(missing_ok=True)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='fvm-release-notice-') as target:
        folder = Path(target)
        install(folder)
        start(folder, True)
        start(folder, False)
        install(folder)
        start(folder, False)
        print('首次启动弹出公告，再次启动和同版覆盖均未重复弹出')
