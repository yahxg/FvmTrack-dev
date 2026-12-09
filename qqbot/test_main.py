import json
import tempfile
import threading
import unittest
import urllib.request
from pathlib import Path
from unittest.mock import patch

import main


class HubTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.addCleanup(patch.stopall)
        patch.object(main, "ALERT_PATH", Path(self.temp.name) / "alerts.sqlite3").start()
        patch.object(main, "log").start()
        main.config = {"token": "test", "alert_group_openid": "test-group"}
        for name in ("states", "pending", "machines", "rosters", "replies"):
            getattr(main, name, {}).clear()
        self.server = main.ThreadingHTTPServer(("127.0.0.1", 0), main.ActuatorHandler)
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def post(self, endpoint, **body):
        request = urllib.request.Request(
            f"http://127.0.0.1:{self.server.server_port}/{endpoint}",
            json.dumps({"machine": "主机A", **body}).encode(),
            {"X-FvmToken": "test"},
        )
        with urllib.request.urlopen(request, timeout=4) as response:
            return response.read().decode()

    def seed(self):
        self.post("report", snapshot={"lists": [{"name": "窗口A"}, {"name": "窗口B"}]})
        self.post("cmd", version=2)

    def dispatch(self, message, expected_protocol, replies, **poll):
        result = []
        worker = threading.Thread(
            target=lambda: result.append(main.handle_message(message, "", "")), daemon=True
        )
        worker.start()
        actual = []
        while len(actual) < len(replies):
            batch = self.post("cmd", **(poll or {"version": 2, "brushQueue": 1, "brushPreview": 1, "wait": 1})).splitlines()
            if not batch and poll:
                worker.join(0.05)
                if worker.is_alive():
                    continue
            if not batch:
                break
            for line in batch:
                seq, account, command = line.split("|", 2)
                actual.append((account, command))
                self.post("ack", seq=int(seq), account=account, ok=1,
                          result=replies[len(actual) - 1])
        worker.join(2)
        self.assertEqual(actual, expected_protocol)
        self.assertFalse(worker.is_alive())
        return result[0]

    def test_brush_replaces_ordered_rows_and_waits_for_each_window(self):
        self.seed()
        self.post("cmd", version=2, brushQueue=1)
        result = self.dispatch(
            "刷图 全部 神殿 35，深渊 35",
            [("窗口A", "brush 35 神殿;35 深渊"), ("窗口B", "brush 35 神殿;35 深渊")],
            ["已应用 2 行", "已应用 2 行"],
        )
        self.assertIn("窗口B", result)
        self.assertIn("已应用 2/2", result)

    def test_single_brush_and_old_command_removal(self):
        self.seed()
        self.post("cmd", version=2, brushQueue=1)
        result = self.dispatch("刷图 主机A 窗口B 神殿 70",
                               [("窗口B", "brush 70 神殿")], ["已应用 1 行"])
        self.assertIn("已应用 1/1", result)
        for old in ("改主图", "改刷图"):
            self.assertIsNone(main.handle_message(old + " 全部 神殿 70", "", ""))
        self.assertIn("第 2 行", main.handle_message("刷图 全部 神殿 35，深渊 0", "", ""))
        self.assertEqual(self.post("cmd", version=2, brushQueue=1), "")

    def test_batch_start_and_stop_send_one_command_per_host(self):
        self.seed()
        self.post("cmd", version=2, brushQueue=1)
        for trigger in ("启动 勾选", "启动 全部"):
            result = self.dispatch(trigger, [("", "start_checked")], ["已提交 2 个勾选列表"])
            self.assertIn("已提交 2 个", result)
        result = self.dispatch("停止 全部", [("", "stop_all")], ["已停止并取消等待队列"])
        self.assertIn("取消等待队列", result)

    def test_old_executor_reports_upgrade_without_falling_back_to_immediate_start(self):
        self.seed()
        for message in ("启动 全部", "刷图 全部 神殿 35"):
            result = main.handle_message(message, "", "")
            self.assertIn("需升级", result)
            self.assertEqual(self.post("cmd", version=2), "")

    def test_stop_all_still_stops_legacy_polling_windows(self):
        self.seed()
        self.post("cmd", version=1)
        result = self.dispatch("停止 全部", [("窗口A", "stop"), ("窗口B", "stop")],
                               ["已执行", "已执行"], version=1)
        self.assertIn("窗口B", result)

    def test_brush_preview_single_window_multiline(self):
        self.seed()
        self.post("cmd", version=2, brushQueue=1, brushPreview=1)
        result = self.dispatch(
            "预览 主机a 窗口A", [("窗口A", "brush_preview")],
            ["1. 神殿 35 局\n2. 深渊 35 局"],
        )
        self.assertEqual(result, "主机A / 窗口A\n1. 神殿 35 局\n2. 深渊 35 局")

    def test_brush_preview_all_and_named_host_group_by_window(self):
        self.seed()
        self.post("cmd", version=2, brushQueue=1, brushPreview=1)
        self.post("report", machine="离线主机", snapshot={"lists": [{"name": "离线窗口"}]})
        for message in ("<@robot> 预览 主机a", "预览 主机a 全部", "预览 全部",
                        "刷图 全部", "刷图 主机a 全部", "刷图 预览 主机a"):
            result = self.dispatch(
                message, [("窗口A", "brush_preview"), ("窗口B", "brush_preview")],
                ["1. 神殿 35 局\n2. 深渊 35 局", "1. 舂臼日 70 局"],
            )
            self.assertEqual(result, "主机A / 窗口A\n1. 神殿 35 局\n2. 深渊 35 局\n\n主机A / 窗口B\n1. 舂臼日 70 局")

    def test_brush_preview_displays_upgrade_for_previous_protocol(self):
        self.seed()
        self.post("cmd", version=2, brushQueue=1)
        self.assertIn("需升级", main.handle_message("预览 全部", "", ""))
        self.assertEqual(self.post("cmd", version=2, brushQueue=1), "")

    def test_brush_preview_pages_keep_complete_rows_and_window_heading(self):
        self.seed()
        self.post("cmd", version=2, brushQueue=1, brushPreview=1)
        rows = "\n".join(f"{i}. 测试地图 {i} 局" for i in range(1, 10))
        with patch.object(main, "BRUSH_PREVIEW_PAGE_CHARS", 68):
            first = self.dispatch("预览 主机A 窗口A", [("窗口A", "brush_preview")], [rows])
            second = self.dispatch("预览 主机A 窗口A 2", [("窗口A", "brush_preview")], [rows])
        self.assertIn("预览 主机A 窗口A 2", first)
        self.assertTrue(second.startswith("主机A / 窗口A\n"))
        self.assertIn("5. 测试地图 5 局", second)

    def test_status_uses_requested_snapshot(self):
        self.seed()
        result = []
        worker = threading.Thread(target=lambda: result.append(main.handle_message("状态 窗口A", "", "")))
        worker.start()
        seq, _, command = self.post("cmd", version=2, wait=1).split("|")
        self.assertEqual(command, "refresh")
        self.post("report", snapshot={"lists": [{"name": "窗口A", "level": "新关卡"}]}, requests=[int(seq)])
        worker.join(2)
        self.assertIn("新关卡", result[0])

    def test_alert_retries_and_deduplicates_reports(self):
        event = {"id": "test-1", "window": "窗口A", "level": "芥末日", "time": "12:34:56", "error": "测试错误"}
        self.post("report", snapshot={"lists": []}, errors=[event])
        bot = main.QQBot()
        with patch.object(bot, "api_send", side_effect=[OSError("模拟失败"), {}]) as send:
            main.send_pending_alerts(bot)
            main.send_pending_alerts(bot)
            self.post("report", snapshot={"lists": []}, errors=[event])
            main.send_pending_alerts(bot)
        self.assertEqual(send.call_count, 2)
        url, payload = send.call_args.args
        self.assertIn("/groups/test-group/messages", url)
        self.assertIn("测试错误", payload["content"])


if __name__ == "__main__":
    unittest.main()
