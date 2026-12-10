"""本机验证带签名的 HTTP 分发、目录换名和启动失败回退。"""

import functools
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from test_update_notice import USER32, confirm_notice, find_dialog, notice_dialog


ACTUATOR = '轨道执行器.exe'
ROOT = Path(__file__).resolve().parents[1]
PS = Path(os.environ['SystemRoot']) / r'System32\WindowsPowerShell\v1.0\powershell.exe'
HIDDEN = subprocess.CREATE_NO_WINDOW


class QuietHandler(SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path.endswith('-update.exe'):
            self.server.package_requests += 1
        super().do_GET()

    def copyfile(self, source, output):
        if not self.path.endswith('-update.exe'):
            return super().copyfile(source, output)
        while chunk := source.read(65536):
            output.write(chunk)
            time.sleep(0.015)

    def log_message(self, *_):
        pass


def wait_for(condition, description, timeout=45):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(0.25)
    raise RuntimeError(f'超时，未观察到：{description}')


def fixture(parent, package):
    root = parent / 'dist' / '轨道修改版-v0.11.0'
    root.mkdir(parents=True)
    installer = root / 'fixture-installer.exe'
    shutil.copyfile(package, installer)
    subprocess.run([str(installer), '/quiet'], cwd=root, check=True, timeout=45, creationflags=HIDDEN)
    installer.unlink()
    (root / 'release-version.txt').write_text('0.11.0\n', encoding='ascii')
    (root / 'release-notice.txt').unlink()
    personal = root / '用户参数' / 'update-user-test.txt'
    personal.write_bytes(b'personal settings')
    legacy = root / '用户参数' / '自定卡槽'
    image = root / '附加程序' / '图片' / '卡槽' / '木塞子.png'
    shutil.copyfile(image, legacy / '旧图_5.png')
    (legacy / '归属.txt').write_bytes('旧图\t1,2\n'.encode('gbk'))
    (root / '2' / '用户参数').mkdir(parents=True)
    forced = (root / 'updater' / 'guild-overwrite.txt').read_text(encoding='utf-8').splitlines()
    track = next(p for p in (root / '预制轨道').rglob('*.txt')
                 if p.relative_to(root).as_posix() not in forced)
    for rel in (Path('预制列表/公会任务.txt'), Path('预制轨道/通用轨道/15雷城/5音乐夜.txt')):
        for parent in (root, root / '2'):
            old = parent / rel
            old.parent.mkdir(parents=True, exist_ok=True)
            old.write_bytes(b'old guild file')
    track.write_bytes(track.read_bytes() + b'\r\n# local edit\r\n')
    return root, {p.relative_to(root): p.read_bytes() for p in (personal, track)}


def start(folder, env):
    return subprocess.Popen([str(folder / ACTUATOR)], cwd=folder, env=env)


def stop_child(child):
    if child.poll() is None:
        child.terminate()
        child.wait(timeout=10)


def stop_fixture_processes(test_root):
    prefix = str(test_root.resolve()) + '\\'
    assert test_root.parent.resolve() == Path(tempfile.gettempdir()).resolve()
    env = dict(os.environ, FVM_TEST_PROCESS_ROOT=prefix)
    command = (
        r"$r=$env:FVM_TEST_PROCESS_ROOT; "
        r"Get-Process -ErrorAction SilentlyContinue | Where-Object { "
        r"$_.Path -and $_.Path.StartsWith($r,[StringComparison]::OrdinalIgnoreCase) "
        r"-and $_.ProcessName -eq '轨道执行器' } | ForEach-Object { $_.Kill(); $_.WaitForExit() }"
    )
    subprocess.run([str(PS), '-NoProfile', '-NonInteractive', '-Command', command],
                   env=env, check=True, timeout=15, creationflags=HIDDEN)


def updated_process(folder):
    env = dict(os.environ, FVM_TEST_MATCH_EXE=str(folder / ACTUATOR))
    command = (r"Get-Process -ErrorAction SilentlyContinue | Where-Object { "
               r"$_.Path -eq $env:FVM_TEST_MATCH_EXE } | Select-Object -ExpandProperty Id")
    out = subprocess.check_output([str(PS), '-NoProfile', '-NonInteractive', '-Command', command],
                                  env=env, timeout=10, creationflags=HIDDEN).strip()
    return int(out) if out else 0


def main(release):
    manifest = json.loads((release / 'update.json').read_text(encoding='utf-8'))
    version = manifest['version']
    package = release / manifest['asset']
    signature = (release / 'update.sig').read_bytes()
    with tempfile.TemporaryDirectory(prefix='fvm-updater-test-') as name:
        folder = Path(name)
        web = folder / 'web'
        latest = web / 'releases' / 'latest' / 'download'
        latest.mkdir(parents=True)
        shutil.copyfile(release / 'update.json', latest / 'update.json')
        asset = web / 'releases' / 'download' / f'v{version}' / package.name
        asset.parent.mkdir(parents=True)
        shutil.copyfile(package, asset)
        root, preserved = fixture(folder / 'network', package)
        target = root.parent / f'轨道修改版-v{version}'
        runtime = folder / 'runtime'
        runtime.mkdir()
        log = runtime / 'FvmTrack' / 'updates.log'
        env = dict(os.environ, TEMP=str(runtime), TMP=str(runtime), LOCALAPPDATA=str(runtime))
        handler = functools.partial(QuietHandler, directory=web)
        with ThreadingHTTPServer(('127.0.0.1', 0), handler) as server:
            server.package_requests = 0
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            env['FVM_UPDATE_TEST_PORT'] = str(server.server_port)
            try:
                (latest / 'update.sig').write_bytes(bytes([signature[0] ^ 1]) + signature[1:])
                child = start(root, env)
                try:
                    wait_for(lambda: log.exists() and 'Invalid release signature' in log.read_text(encoding='utf-8-sig'),
                             '拒绝被篡改的签名')
                    assert root.is_dir() and not target.exists() and child.poll() is None
                finally:
                    stop_child(child)
                print('非法签名未关闭原程序或改动安装目录', flush=True)

                (latest / 'update.sig').write_bytes(signature)
                child = start(root, env)
                try:
                    wait_for(lambda: find_dialog('发现新版本'), '询问是否下载新版')
                    assert server.package_requests == 0
                    assert USER32.PostMessageW(find_dialog('发现新版本'), 0x0111, 7, 0)  # IDNO
                    wait_for(lambda: not find_dialog('发现新版本'), '关闭未同意的更新确认')
                    time.sleep(0.5)
                    assert server.package_requests == 0 and child.poll() is None and root.is_dir()
                finally:
                    stop_child(child)
                print('拒绝时未下载更新包，也未关闭执行器', flush=True)

                child = start(root, env)
                try:
                    wait_for(lambda: find_dialog('发现新版本'), '重新启动时询问是否下载新版')
                    assert server.package_requests == 0
                    assert USER32.PostMessageW(find_dialog('发现新版本'), 0x0111, 6, 0)  # IDYES
                    wait_for(lambda: find_dialog(f'正在下载 v{version}'), '显示下载进度窗口')
                    wait_for(lambda: target.is_dir() and 'Installed v' in log.read_text(encoding='utf-8-sig'),
                             '自动下载、升级及新版启动确认', timeout=70)
                    assert child.wait(timeout=10) == 0 and not root.exists()
                    assert (target / 'release-version.txt').read_text(encoding='ascii').strip() == version
                    assert all((target / p).read_bytes() == value for p, value in preserved.items())
                    from zipfile import ZipFile
                    with ZipFile(package) as archive:
                        for rel in ('预制列表/公会任务.txt', '预制轨道/通用轨道/15雷城/5音乐夜.txt'):
                            assert (target / rel).read_bytes() == archive.read(rel)
                            assert (target / '2' / rel).read_bytes() == archive.read(rel)
                    legacy = Path('用户参数/自定卡槽/旧图_5.png')
                    source = (target / '附加程序/图片/卡槽/木塞子.png').read_bytes()
                    assert not (target / legacy).exists()
                    assert all((target / label / legacy).read_bytes() == source for label in ('1', '2'))
                    assert (target / '.custom-slots-legacy' / '旧图_5.png').read_bytes() == source
                    pid = updated_process(target)
                    assert pid
                    wait_for(lambda: notice_dialog(pid), '升级成功后弹出公告')
                    assert (target / '用户参数' / '更新公告' / f'{version}.seen').is_file()
                    confirm_notice(notice_dialog(pid))
                finally:
                    stop_child(child)
                print('本机 HTTP 自动升级、目录换名、图库迁移、启动公告和数据保留通过', flush=True)

                # 保留同名窗口，令下一次升级的新程序无法正常完成启动，检验恢复逻辑。
                old, old_data = fixture(folder / 'rollback', package)
                failed_target = old.parent / target.name
                scratch = folder / 'rollback-scratch'
                scratch.mkdir()
                worker = ROOT / 'docs' / 'update_worker.ps1'
                result = subprocess.run([str(PS), '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass',
                    '-File', str(worker), '-Root', str(old), '-Scratch', str(scratch),
                    '-LocalRelease', str(release), '-HealthTimeout', '8'],
                    cwd=folder, env=env, timeout=60, creationflags=HIDDEN)
                assert result.returncode == 1
                assert old.is_dir() and not failed_target.exists()
                assert (old / 'release-version.txt').read_text(encoding='ascii').strip() == '0.11.0'
                assert all((old / p).read_bytes() == value for p, value in old_data.items())
                assert (old / '用户参数/自定卡槽/归属.txt').is_file()
                assert (old / '用户参数/自定卡槽/旧图_5.png').is_file()
                assert 'Restored previous installation' in log.read_text(encoding='utf-8-sig')
                print('新版启动失败后恢复原目录和用户文件', flush=True)
            finally:
                server.shutdown()
                stop_fixture_processes(folder)


if __name__ == '__main__':
    main(Path(sys.argv[1]).resolve())
