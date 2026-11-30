"""Self-tests of the E15a repository parity case (no CILogg build needed)."""

import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import workbench_parity  # noqa: E402
import workbench_repositories  # noqa: E402
from workbench_contracts import ParityError  # noqa: E402


class E15RegistryTests(unittest.TestCase):
    def test_e15_task_selects_the_repository_case(self):
        cases = workbench_parity.select_cases("E15")
        self.assertEqual([case["id"] for case in cases], ["e15a_repositories"])
        self.assertEqual(cases[0]["kind"], "e15a-repositories")
        for operation in ("plugin_manage", "get_plugin_job", "get_ui", "set_ui", "activate_ui",
                          "run_global_script"):
            self.assertIn(operation, cases[0]["operations"])

    def test_python_fixture_exists(self):
        fixture = Path(__file__).resolve().parents[2] / "test_data/workbench/python/e15a_repositories.py"
        self.assertTrue(fixture.is_file())


class E15HelperTests(unittest.TestCase):
    def test_listed_keeps_only_the_compared_fields(self):
        listed = workbench_repositories.listed([{
            "position": 1, "id": "team", "name": "Team", "url": "https://example.test/p.json",
            "signIn": "none", "enabled": True, "autoUpdate": False,
            "lastCheck": "2026-11-17T10:00:00Z", "lastError": "x", "pluginCount": 3}])
        self.assertEqual(listed, [{"position": 1, "id": "team", "name": "Team",
                                   "url": "https://example.test/p.json", "signIn": "none",
                                   "enabled": True, "autoUpdate": False}])

    def test_catalog_states_read_the_job_result(self):
        job = {"state": "failed", "result": {"repositories": [
            {"repository": "a", "state": "failed", "entries": 0, "error": "refused"}]}}
        self.assertEqual(workbench_repositories.catalog_states(job),
                         [{"repository": "a", "state": "failed", "entries": 0}])
        self.assertEqual(workbench_repositories.catalog_states({"state": "failed"}), [])

    def test_update_check_reads_state_updates_and_checked(self):
        job = {"state": "failed", "result": {"updates": [], "checked": ["a"], "notDue": []}}
        self.assertEqual(workbench_repositories.update_check(job),
                         {"state": "failed", "updates": [], "checked": ["a"]})
        self.assertEqual(workbench_repositories.update_check({"state": "cancelled"}),
                         {"state": "cancelled", "updates": None, "checked": None})

    def test_gui_rows_read_positions_names_and_check_states(self):
        table = {"objectName": "pluginRepositoriesTable",
                 "items": [["1", None, "Team", "https://a.test/p.json", "x", "Never"],
                           ["2", None, "Lab", "https://b.test/p.json", "x", "Never"]],
                 "checkStates": [[None, 2, None, None, None, None],
                                 [None, 0, None, None, None, None]]}
        command = lambda action, request: {"objects": [table]}  # noqa: E731
        self.assertEqual(workbench_repositories.gui_rows(command), [
            {"position": 1, "name": "Team", "url": "https://a.test/p.json", "enabled": True},
            {"position": 2, "name": "Lab", "url": "https://b.test/p.json", "enabled": False}])
        self.assertEqual(workbench_repositories.row_of(command, "Lab"), 1)
        with self.assertRaises(ParityError):
            workbench_repositories.row_of(command, "Missing")

    def test_pack_fields_read_the_compared_pack_fields(self):
        plugins = [{"id": "other"},
                   {"id": workbench_repositories.PACK_ID, "kind": "config-pack", "pid": 1,
                    "contents": ["previews", "filters", "lua"], "previews": 1, "filters": 2,
                    "luaFiles": 2}]
        fields = workbench_repositories.pack_fields(plugins)
        self.assertEqual(set(fields), set(workbench_repositories.PACK_FIELDS))
        self.assertEqual(fields["luaFiles"], 2)
        self.assertNotIn("pid", fields)
        self.assertIsNone(workbench_repositories.pack_fields([{"id": "other"}]))
        self.assertTrue((workbench_repositories.PACK_FOLDER / "plugin.json").is_file())

    def test_python_pack_fields_read_the_compared_fields(self):
        plugins = [{"id": workbench_repositories.PACK_ID, "pythonDecoders": 0},
                   {"id": workbench_repositories.PYTHON_PACK_ID, "kind": "config-pack",
                    "pythonDecoders": 2, "pythonDecodersActive": True, "pid": 1}]
        fields = workbench_repositories.python_pack_fields(plugins)
        self.assertEqual(set(fields), set(workbench_repositories.PYTHON_PACK_FIELDS))
        self.assertEqual(fields["pythonDecoders"], 2)
        self.assertNotIn("pid", fields)
        self.assertIsNone(workbench_repositories.python_pack_fields([{"id": "other"}]))
        manifest = json.loads((workbench_repositories.PYTHON_PACK_FOLDER / "plugin.json")
                              .read_text(encoding="utf-8"))
        self.assertEqual(manifest["id"], workbench_repositories.PYTHON_PACK_ID)
        # The expected Installed tab text names the example's decoders in their order.
        names = ", ".join(decoder["id"] for decoder in manifest["content"]["python_decoders"])
        self.assertEqual(workbench_repositories.PYTHON_PACK_STATE, f"Python decoders: {names}")
        expected = workbench_repositories.PYTHON_PACK_EXPECTED
        self.assertEqual(expected["pythonDecoders"], len(manifest["content"]["python_decoders"]))
        fixture = (Path(__file__).resolve().parents[2]
                   / "test_data/workbench/python/e15a_repositories.py").read_text(encoding="utf-8")
        self.assertIn('report["hostFeatures"]', fixture)

    def test_pack_preview_is_the_canonical_store_path(self):
        # packcanonical::encodeName: UTF-8 bytes outside [a-z0-9._-] become %XX.
        plain = set("abcdefghijklmnopqrstuvwxyz0123456789._-")
        name = "Demo frame"
        encoded = "".join(chr(byte) if chr(byte) in plain else f"%{byte:02X}"
                          for byte in name.encode("utf-8"))
        self.assertEqual(workbench_repositories.PACK_PREVIEW, f"previews/{encoded}.json")
        self.assertEqual(workbench_repositories.PACK_EDITED[0]["item"], name)
        fixture = (Path(__file__).resolve().parents[2]
                   / "test_data/workbench/python/e15a_repositories.py").read_text(encoding="utf-8")
        self.assertIn('plugin_operation="pack_reset"', fixture)

    def test_export_options_select_the_edited_preview_and_a_listed_lua_file(self):
        # E16d: the parity export names the example pack's edited preview and one of its Lua
        # files, as that pack's manifest lists them; every surface sends the same options.
        options = workbench_repositories.export_options(Path("out.zip"))
        self.assertEqual(options["id"], workbench_repositories.EXPORT_ID)
        self.assertEqual(options["output"], "out.zip")
        manifest = json.loads((workbench_repositories.PACK_FOLDER / "plugin.json")
                              .read_text(encoding="utf-8"))
        lua = manifest["content"]["lua"]
        for selector in options["lua"]:
            folder, name = selector["file"].split("/", 1)
            self.assertEqual(folder, lua["folder"])
            self.assertIn(name, lua["load"])
        self.assertEqual([selector["name"] for selector in options["previews"]],
                         [workbench_repositories.PACK_EDITED[0]["item"]])
        self.assertEqual(set(workbench_repositories.EXPORT_CONTENTS),
                         {"previews", "filters", "highlights", "actions", "responses", "lua",
                          "python"})
        fixture = (Path(__file__).resolve().parents[2]
                   / "test_data/workbench/python/e15a_repositories.py").read_text(encoding="utf-8")
        self.assertIn('manage("pack_export"', fixture)
        self.assertIn('"lua/demo.lua"', fixture)
        # Export Changes of the edited preview is a diff of the pack's previews document.
        manifest_previews = manifest["content"]["previews"]
        self.assertEqual(workbench_repositories.PATCH_HEADER,
                         f"diff --git a/{manifest_previews} b/{manifest_previews}")


if __name__ == "__main__":
    unittest.main()
