"""E17g2 in the Python SDK: notifications, clipboard text, message box extras and file dialogs
(docs/plugin-sdk-advanced.md sections 13.3, 13.4 and 13.9)."""
import importlib.util
import json
import pathlib
import sys
import tempfile
import threading
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugins/sdk/python"))

E17G2_FEATURES = ("notifications", "clipboard", "message_extras", "file_dialogs")


def load_sdk():
    spec = importlib.util.spec_from_file_location("notices_test_sdk",
                                                  ROOT / "plugins/sdk/python/cilogg_plugin.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class NoticesSdk(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.sdk = load_sdk()
        manifest = pathlib.Path(self.temporary.name) / "plugin.json"
        manifest.write_text(json.dumps({"id": "test", "capabilities": ["tool"]}), encoding="utf-8")
        self.plugin = self.sdk.Plugin(str(manifest))
        self.plugin.host_features = ["views", *E17G2_FEATURES]
        self.plugin.host_feature_versions = {name: 1 for name in self.plugin.host_features}
        self.plugin.initialized = True
        self.sent = []
        self.plugin.send = self.sent.append

    def answer(self, method, params):
        self.plugin._dispatch({"jsonrpc": "2.0", "method": method, "params": params})

    def test_notification_frame_result_and_close(self):
        seen = threading.Event()
        handle = self.plugin.show_notification(
            "Build", "Done", tone="ok", timeout_ms=0, actions=[("open", "Open")],
            callback=lambda result: seen.set(), notification_id="n1")
        frame = self.sent[-1]
        self.assertEqual(frame["method"], "ui/notify")
        self.assertEqual(frame["params"], {"notification_id": "n1", "title": "Build",
                                           "text": "Done", "tone": "ok", "timeout_ms": 0,
                                           "actions": [{"id": "open", "label": "Open"}]})
        self.assertIsNone(handle.wait(0.05))
        self.answer("ui/notification_result", {"notification_id": "n1", "action": "open"})
        self.assertEqual(handle.wait(1), {"notification_id": "n1", "action": "open"})
        self.assertTrue(seen.wait(2))
        handle.close()
        self.assertEqual(self.sent[-1]["method"], "ui/close_notification")
        self.assertEqual(self.sent[-1]["params"], {"notification_id": "n1"})
        # A text alone is enough; defaults are the host's (tone normal, 8 s).
        self.plugin.show_notification(text="Only text", notification_id="n2")
        self.assertEqual(self.sent[-1]["params"],
                         {"notification_id": "n2", "text": "Only text", "tone": "normal"})

    def test_replacing_a_notification_keeps_its_pending_handle(self):
        seen = []
        first = self.plugin.show_notification("Build", "Running", timeout_ms=0,
                                              notification_id="n1", callback=seen.append)
        again = self.plugin.show_notification("Build", "Done", notification_id="n1")
        self.assertIs(again, first)  # the host answers the notification once
        self.assertEqual([frame["params"]["text"] for frame in self.sent], ["Running", "Done"])
        self.answer("ui/notification_result", {"notification_id": "n1", "action": "closed"})
        self.assertEqual(first.wait(1), {"notification_id": "n1", "action": "closed"})
        # After the answer the same id starts a new handle.
        later = self.plugin.show_notification("Build", "Again", notification_id="n1")
        self.assertIsNot(later, first)

    def test_notification_is_checked_before_sending(self):
        with self.assertRaises(ValueError):
            self.plugin.show_notification()
        with self.assertRaises(ValueError):
            self.plugin.show_notification("x", actions=[("a", "A"), ("b", "B"), ("c", "C"),
                                                        ("d", "D")])
        self.assertEqual(self.sent, [])

    def test_clipboard(self):
        self.assertTrue(self.plugin.copy_to_clipboard("copied"))
        self.assertTrue(self.plugin.copy_to_clipboard("there", window_id="w2"))
        self.assertEqual([frame["params"] for frame in self.sent],
                         [{"text": "copied"}, {"text": "there", "window_id": "w2"}])
        self.assertTrue(all(frame["method"] == "ui/clipboard" for frame in self.sent))

    def test_message_extras_and_result(self):
        sdk = self.sdk
        handle = self.plugin.message(
            "Rename?", buttons=("ok", "cancel"), message_id="m1", details="Long text",
            checkbox="Remember", checked=True,
            input_field=sdk.message_input("choice", "b", choices=["a", "b"], placeholder="Pick"))
        params = self.sent[-1]["params"]
        self.assertEqual(params["details"], "Long text")
        self.assertEqual(params["checkbox"], {"text": "Remember", "checked": True})
        self.assertEqual(params["input"], {"kind": "choice", "value": "b", "choices": ["a", "b"],
                                           "placeholder": "Pick"})
        self.answer("ui/message_result", {"message_id": "m1", "button": "ok", "timed_out": False,
                                          "checked": False, "value": "a"})
        result = handle.wait(1)
        self.assertEqual((result["checked"], result["value"]), (False, "a"))
        self.assertEqual(sdk.message_input(), {"kind": "text", "value": ""})
        with self.assertRaises(ValueError):
            sdk.message_input("number")
        with self.assertRaises(ValueError):
            sdk.message_input("choice")

    def test_file_dialog_frame_and_result(self):
        handle = self.plugin.file_dialog("open_many", "Pick logs", "Logs (*.log)", "C:/logs",
                                         request_id="f1")
        frame = self.sent[-1]
        self.assertEqual(frame["method"], "ui/file_dialog")
        self.assertEqual(frame["params"], {"request_id": "f1", "mode": "open_many",
                                           "title": "Pick logs", "filter": "Logs (*.log)",
                                           "directory": "C:/logs"})
        self.answer("ui/file_dialog_result", {"request_id": "f1", "paths": ["C:/logs/a.log"],
                                              "cancelled": False})
        self.assertEqual(handle.wait(1)["paths"], ["C:/logs/a.log"])
        with self.assertRaises(ValueError):
            self.plugin.file_dialog("folder")

    def test_ids_over_the_host_limit_are_refused_before_sending(self):
        with self.assertRaises(ValueError):
            self.plugin.show_notification("Build", notification_id="n" * 129)
        with self.assertRaises(ValueError):
            self.plugin.file_dialog(request_id="r" * 129)
        self.assertEqual(self.sent, [])
        self.assertEqual(self.plugin.notifications, {})
        self.assertEqual(self.plugin.file_dialogs, {})
        self.assertIsNotNone(self.plugin.show_notification("Build", notification_id="n" * 128))

    def test_file_dialog_id_still_open_is_refused_locally(self):
        first = self.plugin.file_dialog("open", request_id="pick")
        with self.assertRaises(ValueError):
            self.plugin.file_dialog("save", request_id="pick")
        self.assertEqual(len(self.sent), 1)  # the second request never reached the host
        self.answer("ui/file_dialog_result", {"request_id": "pick", "paths": ["C:/a.log"],
                                              "cancelled": False})
        self.assertEqual(first.wait(1)["paths"], ["C:/a.log"])
        again = self.plugin.file_dialog("open", request_id="pick")  # answered: the id is free
        self.assertIsNot(again, first)

    def test_older_host_gets_none_of_it(self):
        self.plugin.host_features = ["views"]
        self.plugin.host_feature_versions = {"views": 1}
        self.assertIsNone(self.plugin.show_notification("x"))
        self.assertFalse(self.plugin.copy_to_clipboard("x"))
        self.assertIsNone(self.plugin.file_dialog())
        self.plugin.message("Rename?", message_id="m2", details="d", checkbox="c",
                            input_field=self.sdk.message_input())
        # The box still shows, without the keys an older CILogg does not know.
        self.assertEqual([frame["method"] for frame in self.sent], ["ui/message"])
        for key in ("details", "checkbox", "input"):
            self.assertNotIn(key, self.sent[-1]["params"])


class NoticesFakeHost(unittest.TestCase):
    def test_fake_host_announces_and_answers(self):
        import cilogg_plugin_testing as testing
        for feature in E17G2_FEATURES:
            self.assertIn(feature, testing.HOST_FEATURES)
            self.assertEqual(testing.HOST_FEATURE_VERSIONS[feature], 1)
            # A test can stand in for an E17f CILogg, which knows none of them.
            self.assertNotIn(feature, testing.E17F_HOST_FEATURES)
            self.assertNotIn(feature, testing.E17F_HOST_FEATURE_VERSIONS)
        sent = []
        host = testing.FakeHost.__new__(testing.FakeHost)
        host.notify = lambda method, params=None: sent.append((method, params))
        host.notification_result("n1", "timed_out")
        host.file_dialog_result("f1", ["C:\\logs\\a.log"])
        host.file_dialog_result("f2", ["ignored"], cancelled=True)
        host.message_result("m1", "ok", checked=True, value="v")
        self.assertEqual(sent, [
            ("ui/notification_result", {"notification_id": "n1", "action": "timed_out"}),
            ("ui/file_dialog_result", {"request_id": "f1", "paths": ["C:/logs/a.log"],
                                       "cancelled": False}),
            ("ui/file_dialog_result", {"request_id": "f2", "paths": [], "cancelled": True}),
            ("ui/message_result", {"message_id": "m1", "button": "ok", "timed_out": False,
                                   "checked": True, "value": "v"}),
        ])


if __name__ == "__main__":
    unittest.main()
