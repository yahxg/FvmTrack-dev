# -*- coding: utf-8 -*-
"""FvmTrack QQ 机器人（HUB 端 · 多机中心化版）。

职责：
  1. HTTP 服务（默认 18080）：接收各台云电脑执行器的状态上报、下发指令、收执行结果；
  2. 连接 QQ 开放平台 WebSocket：解析 QQ 消息（私聊 / 群 @），查询状态或远程启停。

设计取舍：
  - 一个 AppID 只允许一个 WebSocket 在线，所以机器人只跑在中心这一台云电脑；
  - 其余云电脑的执行器内置 HTTP 客户端，主动上报/拉取，不需要装 Python；
  - 零第三方依赖：WebSocket 客户端用标准库 socket/ssl 手写（避免云电脑装不了 pip 包）。

用法：python main.py            （读取同目录 config.json）
"""
import base64
import json
import os
import socket
import sqlite3
import ssl
import struct
import sys
import threading
import time
import traceback
import urllib.error
import urllib.request

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(BASE_DIR, "config.json")
LOG_PATH = os.path.join(BASE_DIR, "日志.txt")
ALERT_PATH = os.path.join(BASE_DIR, "error-alerts.sqlite3")

WS_HOST = "api.sgroup.qq.com"
WS_PATH = "/websocket"
API_BASE = "https://api.sgroup.qq.com"

HELP_TEXT = (
    "FvmTrack 指令：\n"
    "  状态            查全部账号\n"
    "  状态 k橘         查单个账号\n"
    "  启动 k橘 / 停止 k橘 / 暂停 k橘 / 继续 k橘\n"
    "  启动 勾选（每台主机按序号间隔 30 秒）/ 停止 全部\n"
    "  刷图 <主机> <窗口或全部> <关卡> <次数>，<关卡> <次数>\n"
    "  刷图 全部 <关卡> <次数>（可用逗号追加多行）\n"
    "  预览 <主机> / 预览 <主机> <窗口> / 预览 全部\n"
    "  帮助"
)

config = {}
states = {}          # machine -> {"snapshot": {...}, "ts": float}
pending = {}         # machine -> [{"seq","account","cmd"}]
acks = []            # 最近执行结果
last_report_log = {} # machine -> 上次打印上报日志的时间（60 秒去重，避免刷屏）
lock = threading.Lock()
changed = threading.Condition(lock)
alerts_ready = threading.Event()
machines = {}  # machine -> (last command poll, protocol version)
rosters = {}   # machine -> most recently announced window names
replies = {}   # seq -> (machine, expected reply type, result)
ONLINE_SECONDS = 35
REQUEST_TIMEOUT = 12
BRUSH_QUEUE_PROTOCOL = 3  # version=2 加 brushQueue 能力的执行器。
BRUSH_PREVIEW_PROTOCOL = 4
BRUSH_PREVIEW_PAGE_CHARS = 1700
MAX_BRUSH_ROWS = 168  # 执行器 192 行容量减 24 行固定任务。
seq_counter = 0
log_lock = threading.Lock()


def log(message):
    line = time.strftime("[%Y-%m-%d %H:%M:%S] ") + str(message)
    with log_lock:
        try:
            with open(LOG_PATH, "a", encoding="utf-8") as f:
                f.write(line + "\n")
        except OSError:
            pass
    try:
        print(line, flush=True)
    except OSError:
        pass


def load_config():
    global config
    if not os.path.exists(CONFIG_PATH):
        template = {
            "appid": "1906613852",
            "appsecret": "在这里填 AppSecret",
            "token": "",
            "port": 18080,
            "enable_qq": True,
            "intents": 33554432,
            "allow_user_openid": [],
            "allow_group_openid": [],
            "alert_group_openid": "",
        }
        with open(CONFIG_PATH, "w", encoding="utf-8") as f:
            json.dump(template, f, ensure_ascii=False, indent=2)
        log("已生成 config.json 模板，请填写 appsecret 后重新启动")
        sys.exit(0)
    with open(CONFIG_PATH, "r", encoding="utf-8") as f:
        config = json.load(f)
    config.setdefault("port", 18080)
    config.setdefault("token", "")
    config.setdefault("enable_qq", True)
    config.setdefault("intents", 33554432)
    config.setdefault("allow_user_openid", [])
    config.setdefault("allow_group_openid", [])
    config.setdefault("alert_group_openid", "")


def next_seq():
    global seq_counter
    with lock:
        seq_counter += 1
        return seq_counter


def enqueue(machine, account, cmd):
    seq = next_seq()
    with changed:
        pending.setdefault(machine, []).append({"seq": seq, "account": account, "cmd": cmd})
        changed.notify_all()
    return seq


def request_commands(commands, reply_type):
    global seq_counter
    requests = []
    with changed:
        for machine, account, cmd in commands:
            seq_counter += 1
            seq = seq_counter
            replies[seq] = (machine, reply_type, None)
            pending.setdefault(machine, []).append({"seq": seq, "account": account, "cmd": cmd})
            requests.append((machine, account, seq))
        changed.notify_all()
        changed.wait_for(lambda: all(replies[seq][2] is not None for _, _, seq in requests),
                         timeout=REQUEST_TIMEOUT)
        results = [(machine, account, replies.pop(seq)[2]) for machine, account, seq in requests]
        expired = {seq for _, _, seq in requests}
        for machine in {machine for machine, _, _ in requests}:
            pending[machine] = [item for item in pending.get(machine, []) if item["seq"] not in expired]
    return results


def receive_reply(machine, seq, reply_type, result):
    expected = replies.get(seq)
    if expected and expected[:2] == (machine, reply_type) and expected[2] is None:
        replies[seq] = (machine, reply_type, result)
        changed.notify_all()


def known_windows():
    windows = {machine: [item["name"] for item in entry["snapshot"].get("lists", []) if item.get("name")]
               for machine, entry in states.items()}
    windows.update(rosters)
    return windows


def online_windows(windows, min_protocol=2):
    now = time.monotonic()
    return {machine: list(dict.fromkeys(names)) for machine, names in windows.items()
            if machine in machines and machines[machine][1] >= min_protocol
            and now - machines[machine][0] <= ONLINE_SECONDS}


def remote_results(commands, unavailable):
    results = request_commands(commands, "ack")
    lines = [f"{machine}{' / ' + account if account else ''}  "
             f"{result['result'] if result else '超时未回执'}"
             for machine, account, result in results]
    return results, lines + unavailable


def brush_targets(host, window, protocol, online_only=False):
    with lock:
        known = known_windows()
        live = online_windows(known)
        supported = online_windows(known, protocol)
    if host == "全部":
        hosts = sorted(live if online_only else known)
    elif host in known:
        hosts = [host]
    else:
        hosts = [name for name in known if name.casefold() == host.casefold()]
        if len(hosts) > 1:
            return [], [f"主机「{host}」匹配到多个名称，请填写主机全名和准确大小写"]
        if not hosts:
            hosts = [host]
    targets = []
    unavailable = []
    for machine in hosts:
        if machine not in live:
            unavailable.append(f"{machine}  未在线或需升级执行器")
        elif machine not in supported:
            unavailable.append(f"{machine}  需升级执行器")
        else:
            names = [name for name in supported[machine] if window == "全部" or window == name]
            if not names:
                unavailable.append(f"{machine}  未找到符合条件的窗口")
            targets.extend((machine, name) for name in names)
    return targets, unavailable


def brush_preview_pages(groups):
    pages = []
    content = ""
    for heading, rows in groups:
        initial = heading + ("\n" + rows[0] if rows else "")
        if content and len(content) + len(initial) + 2 > BRUSH_PREVIEW_PAGE_CHARS:
            pages.append(content)
            content = ""
        content = content + "\n\n" + initial if content else initial
        for row in rows[1:]:
            if len(content) + len(row) + 1 > BRUSH_PREVIEW_PAGE_CHARS:
                pages.append(content)
                content = heading
            content += "\n" + row
    if content:
        pages.append(content)
    return pages


def do_brush_preview(host, window, page=1):
    targets, unavailable = brush_targets(host, window, BRUSH_PREVIEW_PROTOCOL, online_only=True)
    results = request_commands([(machine, name, "brush_preview") for machine, name in targets], "ack")
    groups = []
    for machine, window_name, result in results:
        heading = f"{machine} / {window_name}"
        if result is None:
            groups.append((heading, ["超时未回执"]))
        elif isinstance(result.get("result"), str) and result["result"]:
            groups.append((heading, result["result"].splitlines()))
        elif window != "全部":
            groups.append((heading, ["主列表未配置标准版"]))
    groups.extend((line, []) for line in unavailable)
    pages = brush_preview_pages(groups)
    if not pages:
        return "没有可预览的标准版刷图"
    if page > len(pages):
        return f"刷图预览共 {len(pages)} 页，请填写有效页码"
    text = pages[page - 1]
    if len(pages) > 1:
        text += f"\n\n第 {page}/{len(pages)} 页"
        if page < len(pages):
            scope = "全部" if host == "全部" else f"{host} {window}"
            text += f"\n下一页：预览 {scope} {page + 1}"
    return text


def parse_brush_preview(args):
    parts = args.split()
    if not parts:
        return "用法：预览 <主机>、预览 <主机> <窗口或全部> [页码]，或预览 全部 [页码]"
    host = parts[0]
    window = "全部"
    remaining = parts[1:]
    if host != "全部" and remaining:
        window, *remaining = remaining
    if remaining and (len(remaining) != 1 or not remaining[0].isascii()
                      or not remaining[0].isdecimal() or len(remaining[0]) > 6 or int(remaining[0]) <= 0):
        return "页码须为正整数"
    return do_brush_preview(host, window, int(remaining[0]) if remaining else 1)


def do_brush(args):
    usage = "用法：刷图 <主机> <窗口或全部> <关卡> <次数>，或刷图 全部 <关卡> <次数>。多行用逗号分隔。"
    scope = args.split(maxsplit=1)
    if scope == ["全部"]:
        return do_brush_preview("全部", "全部")
    if len(scope) != 2:
        return usage
    host, text = scope
    if host == "预览":
        return parse_brush_preview(text)
    if host != "全部" and text == "全部":
        return do_brush_preview(host, "全部")
    window = "全部"
    if host != "全部":
        target = text.split(maxsplit=1)
        if len(target) != 2:
            return usage
        window, text = target
    rows = text.replace("，", ",").split(",")
    if len(rows) > MAX_BRUSH_ROWS:
        return f"刷图最多支持 {MAX_BRUSH_ROWS} 行"
    entries = []
    for position, row in enumerate(rows, 1):
        parts = row.rsplit(maxsplit=1)
        if len(parts) != 2:
            return f"第 {position} 行须填写关卡和次数"
        level, games = parts
        level = "".join(level.split())
        if not games.isascii() or not games.isdecimal() or len(games) > 4 or not 1 <= int(games) <= 9999:
            return f"第 {position} 行次数须为 1～9999 的整数"
        if not level or any(char in "|;" or ord(char) < 32 for char in level) or len(level.encode("utf-8")) > 100:
            return f"第 {position} 行关卡名格式不正确"
        entries.append(f"{int(games)} {level}")
    command = "brush " + ";".join(entries)

    targets, unavailable = brush_targets(host, window, BRUSH_QUEUE_PROTOCOL)
    commands = [(machine, name, command) for machine, name in targets]
    if not commands and not unavailable:
        return "未找到符合条件的在线窗口"
    results, lines = remote_results(commands, unavailable)
    applied = sum(bool(result and result.get("ok")) for _, _, result in results)
    return "\n".join([f"刷图 {len(rows)} 行，已应用 {applied}/{len(results)}", *lines])[:3500]


def do_batch_control(cmd):
    with lock:
        known = known_windows()
        live = online_windows(known, min_protocol=1 if cmd == "stop" else 2)
        # 新执行器初次拉取可能还没上报名册，批量启停可以直接发到主机。
        supported = online_windows({machine: [] for machine in machines}, BRUSH_QUEUE_PROTOCOL)
    hosts = sorted(known.keys() | supported.keys())
    if not hosts:
        return "没有已知主机"
    commands = []
    unavailable = []
    for machine in hosts:
        if machine in supported:
            commands.append((machine, "", "start_checked" if cmd == "start" else "stop_all"))
        elif cmd == "stop" and machine in live:
            commands.extend((machine, name, "stop") for name in live[machine])
        else:
            reason = "需升级执行器" if machine in live else "未在线或需升级执行器"
            unavailable.append(f"{machine}  {reason}")
    _, lines = remote_results(commands, unavailable)
    if not lines:
        return "没有可操作的在线主机"
    title = "启动勾选（每台主机间隔 30 秒）" if cmd == "start" else "停止全部"
    return "\n".join([title, *lines])[:3500]


def request_status(target):
    with lock:
        windows = known_windows()
        known = {machine for machine, names in windows.items() if target is None or target in names}
        online = online_windows(windows)
    targets = [(machine, "", "refresh") for machine in sorted(known & online.keys())]
    results = request_commands(targets, "report")
    lines = [f"{machine}  未响应或需更新执行器" for machine in sorted(known - online.keys())]
    for machine, _, result in results:
        if result is None:
            lines.append(f"{machine}  超时未响应")
            continue
        matching = [item for item in result.get("lists", []) if target is None or item.get("name") == target]
        lines.extend(format_one(machine, item, 0) for item in matching)
        if not matching:
            lines.append(f"{machine}  当前没有匹配的窗口")
    return ("\n".join(lines) or ("没有找到该窗口" if target else "还没有执行器上报状态"))[:3500]


def find_account(account):
    for machine, entry in list(states.items()):
        for item in entry["snapshot"].get("lists", []):
            if item.get("name") == account:
                return machine, item
    return None, None


def status_word(value):
    return {"running": "运行中", "paused": "已暂停", "idle": "空闲"}.get(value, value or "未知")


def format_one(machine, item, age):
    status = status_word(item.get("status"))
    level = item.get("level") or "-"
    error = item.get("error") or ""
    lines = [f"{machine} / {item.get('name','?')}：{status}"]
    lines.append(f"  关卡 {level}")
    games, games_max = item.get("games") or 0, item.get("gamesMax") or 0
    if games_max:
        lines.append(f"  已打 {games}/{games_max} 图")
    if error:
        lines.append(f"  错误 {error}")
    lines.append(f"  上报于 {age} 秒前")
    return "\n".join(lines)


def do_control(cmd, target):
    if not target:
        return "用法：启动/停止/暂停/继续 <账号>，或启动 勾选、停止 全部"
    if (cmd == "start" and target in ("勾选", "全部")) or (cmd == "stop" and target == "全部"):
        return do_batch_control(cmd)
    with lock:
        snapshot_states = dict(states)
    if not snapshot_states:
        return "还没有任何云电脑上报过状态"
    if target == "全部":
        count = 0
        for machine, entry in snapshot_states.items():
            for item in entry["snapshot"].get("lists", []):
                name = item.get("name")
                if name:
                    enqueue(machine, name, cmd)
                    count += 1
        return f"已下发「{cmd}」到 {count} 个账号，稍后用「状态」查看结果"
    machine, item = find_account(target)
    if machine is None:
        return f"没有找到账号「{target}」"
    enqueue(machine, target, cmd)
    return f"已下发「{cmd}」到 {machine} 的 {target}，稍后用「状态 {target}」查看结果"


def allow_message(user_openid, group_openid):
    users = set(config.get("allow_user_openid") or [])
    groups = set(config.get("allow_group_openid") or [])
    if not users and not groups:
        return True
    if group_openid:
        return group_openid in groups or user_openid in users
    return user_openid in users


def clean_content(text):
    text = (text or "").strip()
    while "<@" in text and ">" in text[text.find("<@"):]:
        start = text.find("<@")
        end = text.find(">", start)
        if end < 0:
            break
        text = (text[:start] + text[end + 1:]).strip()
    return text


def handle_message(content, user_openid, group_openid):
    text = clean_content(content)
    if not text:
        return None
    if text in ("帮助", "help", "菜单"):
        return HELP_TEXT
    words = text.split()
    if words[0] == "预览":
        return parse_brush_preview(text[len("预览"):].strip())
    if words[0] == "刷图":
        return do_brush(text[len("刷图"):].strip())
    for prefix, cmd in (("启动", "start"), ("停止", "stop"), ("暂停", "pause"), ("继续", "resume")):
        if text.startswith(prefix):
            return do_control(cmd, text[len(prefix):].strip())
    if text.startswith("状态"):
        return request_status(text[2:].strip() or None)
    if text in ("全部", "查"):
        return request_status(None)
    return None


# ---------------------------------------------------------------- HTTP 服务
@contextmanager
def alert_database():
    connection = sqlite3.connect(ALERT_PATH)
    try:
        with connection:
            connection.execute(
                "CREATE TABLE IF NOT EXISTS alerts (machine TEXT, id TEXT, payload TEXT, sent INTEGER DEFAULT 0, "
                "PRIMARY KEY (machine, id))"
            )
            yield connection
    finally:
        connection.close()


def save_alerts(machine, events):
    if not isinstance(events, list) or not events or not config.get("alert_group_openid"):
        return
    rows = [(machine, event["id"], json.dumps(event, ensure_ascii=False))
            for event in events if isinstance(event, dict) and isinstance(event.get("id"), str)
            and event["id"] and event.get("error")]
    with alert_database() as database:
        inserted = database.executemany(
            "INSERT OR IGNORE INTO alerts (machine, id, payload) VALUES (?, ?, ?)", rows
        ).rowcount
    if inserted:
        alerts_ready.set()


def send_pending_alerts(bot):
    group = config.get("alert_group_openid")
    if not group:
        return
    with alert_database() as database:
        rows = database.execute("SELECT machine, id, payload FROM alerts WHERE sent = 0 ORDER BY rowid LIMIT 8").fetchall()
    if not rows:
        return
    lines = ["轨道执行警告"]
    selected = []
    for machine, event_id, payload in rows:
        event = json.loads(payload)
        line = (f"{machine} / {event.get('window', '—')} / {event.get('level', '—')}\n"
                f"{event.get('time', '')}  {event['error']}")[:800]
        if sum(map(len, lines)) + len(line) > 3000:
            break
        selected.append((machine, event_id))
        lines.append(line)
    try:
        bot.api_send(f"{API_BASE}/v2/groups/{group}/messages", {"content": "\n".join(lines), "msg_type": 0})
    except Exception as exc:
        log(f"群告警发送失败，将重试：{exc}")
        return
    with alert_database() as database:
        database.executemany("UPDATE alerts SET sent = 1 WHERE machine = ? AND id = ?", selected)


def alert_worker(bot):
    while True:
        alerts_ready.clear()
        try:
            send_pending_alerts(bot)
        except Exception as exc:
            log(f"处理群告警失败：{exc}")
        alerts_ready.wait(15)


class ActuatorHandler(BaseHTTPRequestHandler):
    server_version = "FvmTrackHub/1.0"

    def log_message(self, fmt, *args):
        pass

    def _send(self, code, body, content_type="application/json; charset=utf-8"):
        data = body.encode("utf-8") if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except OSError:
            pass

    def _authorized(self):
        token = config.get("token") or ""
        if not token:
            return True
        return (self.headers.get("X-FvmToken") or "") == token

    def do_POST(self):
        try:
            length = int(self.headers.get("Content-Length") or 0)
            raw = self.rfile.read(length) if length else b""
        except Exception:
            raw = b""
        if not self._authorized():
            self._send(403, "forbidden")
            return
        try:
            body = json.loads(raw.decode("utf-8")) if raw else {}
        except Exception as exc:
            log("请求解析失败：%s｜前 200 字节：%r" % (exc, raw[:200]))
            self._send(400, "bad request")
            return
        if not isinstance(body, dict):
            self._send(400, "bad request")
            return
        if self.path == "/report":
            machine = body.get("machine")
            if not isinstance(machine, str) or not machine or not isinstance(body.get("snapshot"), dict):
                self._send(400, "bad report")
                return
            try:
                save_alerts(machine, body.get("errors", []))
            except sqlite3.Error as exc:
                log(f"无法保存群告警：{exc}")
                self._send(503, "alert storage unavailable")
                return
            with changed:
                states[machine] = {"snapshot": body["snapshot"], "ts": time.time()}
                requests = body.get("requests")
                for seq in requests if isinstance(requests, list) else ():
                    if isinstance(seq, int):
                        receive_reply(machine, seq, "report", body["snapshot"])
            now = time.time()
            if now - last_report_log.get(machine, 0) > 60:
                last_report_log[machine] = now
                names = [it.get("name") for it in (body["snapshot"].get("lists") or [])]
                log(f"收到上报：{machine}（{len(names)} 个列表：{'、'.join(str(n) for n in names[:8])}）")
            self._send(200, "ok")
        elif self.path == "/cmd":
            machine = body.get("machine") or ""
            if not isinstance(machine, str) or not machine:
                self._send(400, "bad machine")
                return
            version = 2 if body.get("version") == 2 else 1
            if version == 2 and body.get("brushQueue") == 1:
                version = BRUSH_PREVIEW_PROTOCOL if body.get("brushPreview") == 1 else BRUSH_QUEUE_PROTOCOL
            size = body.get("limit")
            limit = min(16, max(1, size)) if isinstance(size, int) else 16
            with changed:
                machines[machine] = (time.monotonic(), version)
                roster = body.get("windows")
                if version >= 2 and isinstance(roster, list):
                    rosters[machine] = [name for name in roster if isinstance(name, str) and name]
                if version >= 2 and body.get("wait"):
                    changed.wait_for(lambda: bool(pending.get(machine)), timeout=1.5)
                queue = pending.get(machine, [])
                items = queue[:limit]
                pending[machine] = queue[limit:]
            lines = [f"{it['seq']}|{it['account']}|{it['cmd']}" for it in items]
            self._send(200, "\n".join(lines), "text/plain; charset=utf-8")
        elif self.path == "/ack":
            with changed:
                ack = {
                    "ts": time.time(),
                    "machine": body.get("machine"),
                    "account": body.get("account"),
                    "ok": body.get("ok"),
                    "result": body.get("result"),
                }
                acks.append(ack)
                del acks[:-100]
                seq = body.get("seq")
                if isinstance(seq, int):
                    receive_reply(body.get("machine"), seq, "ack", ack)
            self._send(200, "ok")
        else:
            self._send(404, "not found")


def start_http():
    port = int(config.get("port", 18080))
    server = ThreadingHTTPServer(("0.0.0.0", port), ActuatorHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    log(f"HTTP 服务已启动：0.0.0.0:{port}")
    return server


# ------------------------------------------------------- WebSocket 客户端
def recv_exact(sock, size):
    buffer = b""
    while len(buffer) < size:
        chunk = sock.recv(size - len(buffer))
        if not chunk:
            raise ConnectionError("连接已关闭")
        buffer += chunk
    return buffer


def recv_frame(sock):
    head = recv_exact(sock, 2)
    fin = bool(head[0] & 0x80)
    opcode = head[0] & 0x0F
    masked = bool(head[1] & 0x80)
    length = head[1] & 0x7F
    if length == 126:
        length = struct.unpack(">H", recv_exact(sock, 2))[0]
    elif length == 127:
        length = struct.unpack(">Q", recv_exact(sock, 8))[0]
    mask = recv_exact(sock, 4) if masked else b"\x00\x00\x00\x00"
    payload = recv_exact(sock, length) if length else b""
    if masked:
        payload = bytes(payload[i] ^ mask[i % 4] for i in range(len(payload)))
    return fin, opcode, payload


def send_frame(sock, opcode, payload):
    header = bytearray([0x80 | opcode])
    length = len(payload)
    if length < 126:
        header.append(0x80 | length)
    elif length < 65536:
        header.append(0x80 | 126)
        header += struct.pack(">H", length)
    else:
        header.append(0x80 | 127)
        header += struct.pack(">Q", length)
    mask = os.urandom(4)
    header += mask
    mask_key = bytes(payload[i] ^ mask[i % 4] for i in range(length))
    sock.sendall(bytes(header) + mask_key)


def send_json(sock, obj):
    send_frame(sock, 0x1, json.dumps(obj, ensure_ascii=False).encode("utf-8"))


def ws_connect():
    context = ssl.create_default_context()
    raw = socket.create_connection((WS_HOST, 443), timeout=20)
    sock = context.wrap_socket(raw, server_hostname=WS_HOST)
    sock.settimeout(60)
    key = base64.b64encode(os.urandom(16)).decode()
    request = (
        f"GET {WS_PATH} HTTP/1.1\r\n"
        f"Host: {WS_HOST}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n"
    )
    sock.sendall(request.encode())
    head = b""
    while b"\r\n\r\n" not in head:
        chunk = sock.recv(4096)
        if not chunk:
            raise ConnectionError("WS 握手失败")
        head += chunk
    status_line = head.split(b"\r\n", 1)[0].decode("latin-1")
    if " 101 " not in status_line:
        raise ConnectionError("WS 握手被拒绝：" + status_line)
    return sock


class QQBot:
    def __init__(self):
        self.appid = str(config.get("appid", ""))
        self.secret = str(config.get("appsecret", ""))
        self.intents = int(config.get("intents", 33554432))
        self.token = None
        self.token_ts = 0
        self.expires_at = 0
        self.session_id = None
        self.last_seq = None
        self.message_workers = ThreadPoolExecutor(max_workers=4)

    def access_token(self, force=False):
        # 官方返回的 expires_in 通常只有约 7200 秒（实测 740 秒左右），必须按真实值提前刷新
        if not force and self.token and time.time() < self.expires_at - 60:
            return self.token
        body = json.dumps({"appId": self.appid, "clientSecret": self.secret}).encode()
        req = urllib.request.Request(
            "https://bots.qq.com/app/getAppAccessToken",
            data=body,
            headers={"Content-Type": "application/json"},
        )
        with urllib.request.urlopen(req, timeout=20) as resp:
            data = json.loads(resp.read().decode("utf-8"))
        self.token = data["access_token"]
        self.token_ts = time.time()
        life = int(data.get("expires_in", 7200) or 7200)
        self.expires_at = self.token_ts + life
        log("已获取 access_token，有效期约 %s 秒" % life)
        return self.token

    def api_send(self, url, payload, retry=True):
        token = self.access_token()
        req = urllib.request.Request(
            url,
            data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
            headers={
                "Content-Type": "application/json",
                "Authorization": f"QQBot {token}",
            },
        )
        try:
            with urllib.request.urlopen(req, timeout=20) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as exc:
            if exc.code == 401 and retry:
                log("access_token 已过期（401），刷新后重试一次")
                self.access_token(force=True)
                return self.api_send(url, payload, retry=False)
            raise

    def reply(self, event, text):
        kind = event.get("t")
        payload = {
            "content": text,
            "msg_type": 0,
            "msg_id": event["d"]["id"],
            "msg_seq": 1,
        }
        if kind == "GROUP_AT_MESSAGE_CREATE":
            group = event["d"]["group_openid"]
            self.api_send(f"{API_BASE}/v2/groups/{group}/messages", payload)
        else:
            openid = event["d"]["author"]["user_openid"]
            self.api_send(f"{API_BASE}/v2/users/{openid}/messages", payload)

    def handle_event(self, event):
        kind = event.get("t")
        if kind not in ("C2C_MESSAGE_CREATE", "GROUP_AT_MESSAGE_CREATE"):
            return
        data = event.get("d") or {}
        content = data.get("content", "")
        if kind == "C2C_MESSAGE_CREATE":
            user_openid = (data.get("author") or {}).get("user_openid", "")
            group_openid = ""
        else:
            user_openid = (data.get("author") or {}).get("member_openid", "")
            group_openid = data.get("group_openid", "")
        if not allow_message(user_openid, group_openid):
            log(f"忽略非白名单消息 user={user_openid} group={group_openid}")
            return
        log(f"收到消息 [{user_openid}|{group_openid}] {content}")
        reply = handle_message(content, user_openid, group_openid)
        if reply:
            try:
                self.reply(event, reply)
                log("已回复")
            except Exception as exc:
                log(f"回复失败：{exc}")

    def run_once(self):
        sock = ws_connect()
        heartbeat_interval = 30.0
        heartbeat_at = time.time() + heartbeat_interval
        hello = None
        try:
            while True:
                if time.time() >= heartbeat_at:
                    send_json(sock, {"op": 1, "d": self.last_seq})
                    heartbeat_at = time.time() + heartbeat_interval
                sock.settimeout(1.0)
                try:
                    fin, opcode, payload = recv_frame(sock)
                except socket.timeout:
                    continue
                if opcode == 0x8:  # close
                    raise ConnectionError("服务器关闭连接")
                if opcode == 0x9:  # ping
                    send_frame(sock, 0xA, payload)
                    continue
                if opcode == 0xA:  # pong
                    continue
                if opcode != 0x1:
                    continue
                event = json.loads(payload.decode("utf-8"))
                op = event.get("op")
                if event.get("s") is not None:
                    self.last_seq = event["s"]
                if op == 10:  # hello
                    hello = event
                    heartbeat_interval = float(event["d"].get("heartbeat_interval", 30000)) / 1000.0
                    heartbeat_at = time.time() + heartbeat_interval
                    token = self.access_token()
                    send_json(sock, {
                        "op": 2,
                        "d": {
                            "token": f"QQBot {token}",
                            "intents": self.intents,
                            "shard": [0, 1],
                            "properties": {
                                "$os": "windows",
                                "$browser": "chrome",
                                "$device": "desktop",
                            },
                        },
                    })
                    log("已发送 identify")
                elif op == 0:
                    if event.get("t") == "READY":
                        self.session_id = event["d"].get("session_id")
                        user = event["d"].get("user") or {}
                        log("机器人已上线：" + str(user.get("username") or user.get("id")))
                    else:
                        self.message_workers.submit(self.handle_event, event)
        finally:
            try:
                sock.close()
            except OSError:
                pass

    def run_forever(self):
        while True:
            try:
                self.run_once()
            except Exception as exc:
                log(f"WebSocket 异常：{exc}")
                traceback.print_exc()
                time.sleep(5)


def main():
    load_config()
    start_http()
    if not config.get("enable_qq", True):
        log("enable_qq=false，只跑 HTTP（联调用）")
        while True:
            time.sleep(3600)
    if "AppSecret" in str(config.get("appsecret", "")) or not config.get("appsecret"):
        log("config.json 里 appsecret 还没填，退出")
        time.sleep(3)
        return
    bot = QQBot()
    if config.get("alert_group_openid"):
        threading.Thread(target=alert_worker, args=(bot,), daemon=True).start()
    bot.run_forever()


if __name__ == "__main__":
    main()
