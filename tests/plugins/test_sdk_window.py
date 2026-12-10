"""Python SDK toolbars and status-bar items (E17g1): the builders, Plugin.update_toolbar and
Plugin.update_status (docs/plugin-sdk-advanced.md, sections 13.1 and 13.2)."""
import importlib.util
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SDK = ROOT / "plugins/sdk/python"


def load(name, filename):
    spec = importlib.util.spec_from_file_location(name, SDK / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class WindowCase(unittest.TestCase):
    def setUp(self):
        self.sdk = load("window_test_sdk", "cilogg_plugin.py")
        self.testing = load("window_test_host", "cilogg_plugin_testing.py")

    def host(self, older=False):
        plugin = self.sdk.Plugin({"id": "test", "capabilities": ["tool"],
                                  "handles": ["ui/command", "tooltip/resolve"]})
        host = self.testing.FakeHost.in_process(plugin, timeout=5)
        self.addCleanup(host.close)
        if older:
            host.initialize_older_host()
        else:
            host.initialize()
        return plugin, host

    def sync(self, host):
        with self.assertRaises(self.testing.RpcError):
            host.request("sync/point")

    def sent(self, host, method):
        return [frame.message["params"] for frame in host.frames
                if frame.direction == self.testing.TO_PLUGIN and frame.method == method]


class FeatureSets(WindowCase):
    def test_e17g1_features(self):
        testing = self.testing
        # E17g2's four features follow E17g1's two.
        self.assertEqual(testing.HOST_FEATURES[-6:-4], ("toolbars", "status_items"))
        self.assertEqual(testing.E17F_HOST_FEATURES, testing.HOST_FEATURES[:-6])
        self.assertEqual(testing.E17F_HOST_FEATURES[-1], "view_dialogs")
        for feature in ("toolbars", "status_items"):
            self.assertEqual(testing.HOST_FEATURE_VERSIONS[feature], 1)
            self.assertNotIn(feature, testing.E17F_HOST_FEATURE_VERSIONS)

    def test_an_e17f_host_gets_no_updates(self):
        plugin = self.sdk.Plugin({"id": "test", "capabilities": ["tool"]})
        host = self.testing.FakeHost.in_process(plugin, timeout=5)
        self.addCleanup(host.close)
        host.initialize(host_features=self.testing.E17F_HOST_FEATURES,
                        host_feature_versions=self.testing.E17F_HOST_FEATURE_VERSIONS)
        self.assertFalse(plugin.update_toolbar("device", {"run": {"text": "Stop"}}))
        self.assertFalse(plugin.update_status("conn", text="Offline"))


class Builders(WindowCase):
    def test_toolbar_items_and_toolbar(self):
        sdk = self.sdk
        arguments = {"mode": "fast"}
        run = sdk.toolbar_item("run", text="Run", icon="builtin:play", tooltip="Runs",
                               action="run", arguments=arguments, shortcut="Ctrl+R")
        self.assertEqual(run, {"id": "run", "text": "Run", "icon": "builtin:play",
                               "tooltip": "Runs", "shortcut": "Ctrl+R", "action": "run",
                               "arguments": {"mode": "fast"}})
        arguments["mode"] = "slow"
        self.assertEqual(run["arguments"], {"mode": "fast"})
        follow = sdk.toolbar_item("follow", icon="builtin:refresh", event=True, checkable=True,
                                  checked=True)
        self.assertEqual(follow, {"id": "follow", "icon": "builtin:refresh", "checkable": True,
                                  "checked": True, "event": True})
        more = sdk.toolbar_item("more", text="More", menu="tools")
        bar = sdk.toolbar("device", [run, sdk.menu_separator(), follow, more], title="Device")
        self.assertEqual(bar["id"], "device")
        self.assertEqual(bar["title"], "Device")
        self.assertEqual(bar["items"][3], {"id": "more", "text": "More", "menu": "tools"})
        self.assertNotIn("title", sdk.toolbar("plain", [run]))

    def test_toolbar_items_refuse_shapes_the_host_refuses(self):
        sdk = self.sdk
        for kwargs in ({"text": "A"},  # no target
                       {"text": "A", "action": "a", "view": "v"},  # two targets
                       {"action": "a"},  # no text or icon
                       {"text": "A", "event": True, "arguments": {}},  # arguments need an action
                       {"text": "A", "event": True, "checked": True},  # not checkable
                       {"text": "A", "event": True, "group": "g"},
                       {"text": "A", "menu": "m", "checkable": True},  # drop-down
                       {"text": "A", "menu": "m", "shortcut": "Ctrl+M"}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                sdk.toolbar_item("a", **kwargs)
        with self.assertRaises(ValueError):
            sdk.toolbar_item("a/b", text="A", event=True)
        with self.assertRaises(ValueError):
            sdk.toolbar("a/b", [])
        item = sdk.toolbar_item("a", text="A", event=True)
        with self.assertRaises(ValueError):
            sdk.toolbar("many", [item] * (sdk.MAX_TOOLBAR_ITEMS + 1))

    def test_status_items(self):
        sdk = self.sdk
        self.assertEqual(sdk.status_item("state", text="Idle"), {"id": "state", "text": "Idle"})
        item = sdk.status_item("conn", text="Online", icon="builtin:link", align="right",
                               tone="ok", tooltip_provider=True, event=True)
        self.assertEqual(item, {"id": "conn", "text": "Online", "icon": "builtin:link",
                                "tooltip_provider": True, "align": "right", "tone": "ok",
                                "event": True})
        for kwargs in ({}, {"text": "x" * (sdk.MAX_STATUS_TEXT + 1)},
                       {"text": "A", "align": "middle"}, {"text": "A", "tone": "loud"},
                       {"text": "A", "event": True, "view": "v"},
                       {"text": "A", "arguments": {}}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                sdk.status_item("a", **kwargs)

    def test_toolbar_set(self):
        self.assertEqual(self.sdk.toolbar_set("run", text="Stop", enabled=False),
                         {"id": "run", "set": {"text": "Stop", "enabled": False}})
        with self.assertRaises(ValueError):
            self.sdk.toolbar_set("")


class Updates(WindowCase):
    def test_update_toolbar_and_status_send_notifications(self):
        sdk = self.sdk
        plugin, host = self.host()
        self.assertTrue(plugin.update_toolbar("device", [sdk.toolbar_set("run", text="Stop")]))
        self.assertTrue(plugin.update_toolbar("device", {"follow": {"checked": False}}))
        self.assertTrue(plugin.update_status("conn", text="Offline", tone="error"))
        self.sync(host)
        toolbar = [frame.message["params"] for frame in host.frames
                   if frame.method == sdk.TOOLBAR_UPDATE]
        self.assertEqual(toolbar, [
            {"toolbar_id": "device", "items": [{"id": "run", "set": {"text": "Stop"}}]},
            {"toolbar_id": "device", "items": [{"id": "follow", "set": {"checked": False}}]}])
        status = [frame.message["params"] for frame in host.frames
                  if frame.method == sdk.STATUS_UPDATE]
        self.assertEqual(status, [{"id": "conn", "set": {"text": "Offline", "tone": "error"}}])

    def test_toolbar_and_status_clicks_reach_command_handlers(self):
        import queue
        plugin = self.sdk.Plugin({"id": "test", "capabilities": ["tool"],
                                  "handles": ["ui/command"]})
        seen = queue.Queue()

        @plugin.on_command("toolbar/device", "follow")
        def follow(command):
            seen.put(("follow", command.origin, command.toolbar_id, command.checked,
                      command.location))

        @plugin.on_command("status/items")
        def status(command):
            seen.put(("status", command.origin, command.item_id, command.toolbar_id))

        host = self.testing.FakeHost.in_process(plugin, timeout=5)
        self.addCleanup(host.close)
        host.initialize()
        host.click_toolbar("device", "follow", checked=False)
        host.click_status("conn")
        self.assertEqual(seen.get(timeout=5), ("follow", "toolbar", "device", False, "toolbar"))
        self.assertEqual(seen.get(timeout=5), ("status", "status", "conn", None))

    def test_status_tooltips_reach_their_handlers(self):
        plugin = self.sdk.Plugin({"id": "test", "capabilities": ["tool"],
                                  "handles": ["tooltip/resolve"]})

        @plugin.status_tooltip("conn")
        def conn(query):
            return self.sdk.tooltip_content(f"{query.status_item_id} in {query.window_id}",
                                            title="Connection")

        @plugin.status_tooltip()
        def other(query):
            return f"Item {query.status_item_id}"

        @plugin.tooltip("main", "conn")  # a view element of the same id is another tooltip
        def element(_query):
            return "element"

        with self.assertRaises(ValueError):
            plugin.status_tooltip("")
        self.assertIn("tooltip/resolve", plugin.handled_methods())
        host = self.testing.FakeHost.in_process(plugin, timeout=5)
        self.addCleanup(host.close)
        host.initialize()
        answer = host.resolve_status_tooltip("conn", window_id="w2")
        self.assertEqual((answer["title"], answer["text"]), ("Connection", "conn in w2"))
        self.assertEqual(host.resolve_status_tooltip("state")["text"], "Item state")
        self.assertEqual(host.resolve_tooltip("main", "conn")["text"], "element")

    def test_updates_refuse_bad_input_and_skip_older_hosts(self):
        sdk = self.sdk
        plugin, host = self.host(older=True)
        self.assertFalse(plugin.update_toolbar("device", [sdk.toolbar_set("run", text="Stop")]))
        self.assertFalse(plugin.update_status("conn", text="Offline"))
        self.sync(host)
        self.assertFalse([frame for frame in host.frames
                          if frame.method in (sdk.TOOLBAR_UPDATE, sdk.STATUS_UPDATE)])
        with self.assertRaises(ValueError):
            plugin.update_toolbar("", [])
        with self.assertRaises(ValueError):
            plugin.update_toolbar("device", [{"set": {}}])
        with self.assertRaises(ValueError):
            plugin.update_toolbar("device", {"run": "Stop"})
        with self.assertRaises(ValueError):
            plugin.update_status("conn")
        with self.assertRaises(ValueError):
            plugin.update_status("conn", tone="loud")


if __name__ == "__main__":
    unittest.main()
