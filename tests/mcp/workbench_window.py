"""E17g1 parity: the ui-gallery toolbar and status-bar item through every surface.

The private host gets the ui-gallery example (docs/plugin-sdk-advanced.md section 30). The GUI
shows its toolbar and status-bar item; the CLI, native MCP and a Python global script read them
through get_plugin_menus (locations toolbar and status); the CLI clicks the checkable toolbar button
and native MCP the status item through trigger_plugin_menu, and the plugin's toolbar/update,
menu/update and status/update reach the GUI.
"""

import logging
import re
import time

from workbench_contracts import ParityError

LOG = logging.getLogger("workbench.window")
PLUGIN = "org.cilogg.ui-gallery"
TOOLBAR = "gallery"
TOOLBAR_MENU = f"toolbar/{TOOLBAR}"
STATUS_MENU = "status/items"
# A host runs one global script per run: the E17a tooltips case runs the window fixture in its
# script and leaves the result here.
PYTHON_RESULT = None
STATE_KEYS = ("menuId", "kind", "enabled", "shown", "checkable", "checked", "shortcut",
              "toolbarId", "menu", "align")


def wait_until(predicate, timeout, reason):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.05)
    raise ParityError(reason)


def comparable(result, keys=STATE_KEYS):
    return {entry["itemId"]: {key: entry.get(key) for key in keys} for entry in result["entries"]}


def exercise_window(cli, command, catalog, artifacts, run_python):
    del catalog, artifacts  # the operations were checked by the runner
    cli("plugin_manage", "--plugin-operation", "enable", "--plugin-id", PLUGIN)

    def objects():
        return {item.get("objectName"): item
                for item in command("get_ui", {"window_index": 0})["objects"]}

    # GUI: the toolbar, its buttons and the status item are widgets of the window.
    bar = f"pluginToolbar_{PLUGIN}_{TOOLBAR}"
    status = f"pluginStatusItem_{PLUGIN}_fleet"
    found = wait_until(lambda: (lambda items: items if bar in items and status in items
                                else None)(objects()), 40, "window_items_missing")
    for name in (bar + "_toggle", f"pluginToolbarItem_{PLUGIN}_{TOOLBAR}_highlight",
                 f"pluginToolbarItem_{PLUGIN}_{TOOLBAR}_windows"):
        if name not in found:
            raise ParityError(f"toolbar_object_missing: {name}")

    # The same entries on the CLI, native MCP and Python. Change data in the tooltips case may
    # have renamed the status item since Python read it: texts are compared between the CLI and
    # native MCP only.
    python = PYTHON_RESULT or run_python([("e17_window", {"plugin": PLUGIN})])[0]
    if python.get("errors"):
        raise ParityError(f"python_fixture_failed: {python['errors']}")
    for location in ("toolbar", "status"):
        cli_entries = cli("get_plugin_menus", "--location", location, "--plugin-id", PLUGIN)
        mcp_entries = command("get_plugin_menus", {"location": location, "plugin_id": PLUGIN})
        with_text = STATE_KEYS + ("title", "text", "tone")
        if comparable(cli_entries, with_text) != comparable(mcp_entries, with_text):
            raise ParityError(f"{location}_differs: {comparable(cli_entries, with_text)} "
                              f"{comparable(mcp_entries, with_text)}")
        python_keys = tuple(key for key in STATE_KEYS if key != "checked")
        if comparable(python[location], python_keys) != comparable(cli_entries, python_keys):
            raise ParityError(f"{location}_python_differs: {comparable(python[location])}")
    toolbar = comparable(cli("get_plugin_menus", "--location", "toolbar", "--plugin-id", PLUGIN))
    if toolbar["windows"]["kind"] != "submenu" or toolbar["windows"]["menu"] != "gallery_windows":
        raise ParityError(f"drop_down: {toolbar['windows']}")
    if toolbar["highlight"]["toolbarId"] != TOOLBAR or not toolbar["highlight"]["checkable"]:
        raise ParityError(f"highlight: {toolbar['highlight']}")

    # The CLI clicks the toolbar button to the other state; the plugin checks the menu entry.
    wanted = not toolbar["highlight"]["checked"]
    cli("trigger_plugin_menu", "--plugin-id", PLUGIN, "--menu-id", TOOLBAR_MENU, "--item-id",
        "highlight", "--checked", "true" if wanted else "false")

    def menu_checked():
        entries = command("get_plugin_menus", {"location": "plugins", "plugin_id": PLUGIN})
        entry = next(item for item in entries["entries"] if item["itemId"] == "highlight_offline")
        return entry["checked"] == wanted
    wait_until(menu_checked, 20, "menu_not_in_step")

    # Native MCP clicks the status item; the plugin's status/update changes its text.
    picked = command("trigger_plugin_menu", {"plugin_id": PLUGIN, "menu_id": STATUS_MENU,
                                             "item_id": "fleet"})
    if picked.get("kind") != "event":
        raise ParityError(f"status_trigger: {picked}")
    text = wait_until(lambda: (lambda value: value if value and re.fullmatch(r"\d+ offline", value)
                               else None)(objects().get(status, {}).get("properties", {})
                                          .get("text")), 20, "status_text_not_updated")
    LOG.info("window_completed status=%s", text)
    return {"id": "e17_window", "passed": True, "entries": sorted(toolbar), "status": text}
