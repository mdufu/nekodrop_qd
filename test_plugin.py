"""Run against a compiled NPP worker, no Bluetooth advertisement or NekoDrop install."""
import json
import mmap
import queue
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


def check_page(page):
    assert page["schema"] == "nekopage/1" and page["route"] == "home"
    assert len(json.dumps(page, ensure_ascii=False).encode()) <= 65536
    assert 1 <= len(page["sections"]) <= 24
    rows = [r for s in page["sections"] for r in s["rows"]]
    assert len(rows) <= 120
    titles = [s["title"] for s in page["sections"]]
    setup = titles[0] == "开始使用"
    assert titles in (["开始使用"], ["开始使用", "鼠标"],
                      ["连接", "鼠标", "键盘", "后台助手"], ["连接", "鼠标", "键盘", "后台助手", "首次配对"])
    assert "控制窗" not in json.dumps(page, ensure_ascii=False)
    actions = {}
    for row in rows:
        assert row["kind"] in {"row", "tabs", "switch"}
        assert len(row.get("hint", "").encode()) <= 1024
        assert len(row["title"]) <= 120
        buttons = row.get("buttons", [])
        assert len(buttons) <= (12 if row["kind"] == "tabs" else 2)
        for button in buttons:
            assert 0 < len(button["label"]) <= 42
        for item in buttons + ([row] if row["kind"] == "switch" else []):
            assert item["id"] not in actions and item["ariaLabel"]
            actions[item["id"]] = item
    assert "show" not in actions
    if len(titles) == 1:
        assert set(actions) == {"retryData", "refresh"}
        return actions
    # GPUI renders only the buttons in a tabs row. The preceding native
    # row must carry the visible label even if the host ignores tabs.title.
    pointer = page["sections"][1]["rows"]
    options = [(0, "虚拟屏位置", ["right", "left", "off"]),
               (2, "指针速度", ["slow", "normal", "fast"])]
    if not setup:
        options.append((4, "报告格式", ["wheel", "basic", "wide", "narrow"]))
    assert [r["kind"] for r in pointer] == ["row", "tabs"] * len(options) + ["switch"]
    for i, name, ids in options:
        assert pointer[i]["title"] == name and not pointer[i].get("buttons")
        group = pointer[i + 1]["buttons"]
        assert [b["id"] for b in group] == ids
        assert sum(b["primary"] for b in group) == 1
        assert all(name in b["ariaLabel"] and b["label"] in b["ariaLabel"] for b in group)
    assert pointer[-1]["id"] == "reverse" and pointer[-1]["title"] == "反向滚动"
    if setup:
        assert "copyFolder" in actions and "help" in actions
        assert not ({"login", "exit", "start", "keyboard", "grab", "test", "wheel"} & actions.keys())
        return actions
    assert "copyFolder" not in actions and "help" not in actions
    assert "show" not in actions and "login" in actions and "reverse" in actions
    keyboard = page["sections"][2]["rows"][0]
    assert keyboard["id"] == "keyboard" and keyboard["title"] == "键盘跟随鼠标"
    assert keyboard["kind"] == "switch" and keyboard["hint"]
    return actions


class Host:
    def __init__(self, worker, directory):
        self.process = subprocess.Popen(
            [worker, "--address", "", "--name", "测试 电脑", "--folder", str(directory),
             "--prefix", "0", "--data", str(directory)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8",
        )
        self.output = queue.Queue()
        self.sequence = 0

        def pump():
            for line in self.process.stdout:
                self.output.put(json.loads(line))
            self.output.put(None)

        self.thread = threading.Thread(target=pump, daemon=True)
        self.thread.start()

    def send(self, op, **fields):
        line = json.dumps({"do": op, **fields}, ensure_ascii=False)
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def click(self, key, source="page", route="home", **fields):
        self.send("ui_action", id=key, source=source, route=route, **fields)

    def read(self, call, timeout=3):
        try:
            obj = self.output.get(timeout=timeout)
        except queue.Empty:
            raise AssertionError(f"Timed out waiting for {call}") from None
        assert obj and obj["call"] == call, (call, obj)
        self.sequence += 1
        assert obj["seq"] == self.sequence
        return obj

    def page(self, expected, timeout=3):
        page = self.read("set_page", timeout)["page"]
        assert expected in json.dumps(page, ensure_ascii=False), (expected, page)
        self.actions = check_page(page)
        if "retryData" not in self.actions:
            assert sum(self.actions[k]["primary"] for k in ("right", "left", "off")) == 1
        return page

    def menu(self, *expected):
        tray = self.read("set_menu")["tray"]
        assert len(tray) <= 3 and [item["id"] for item in tray] == list(expected)

    def quiet(self):
        try:
            message = self.output.get(timeout=0.32)
        except queue.Empty:
            return
        raise AssertionError(f"Unexpected event {message}")

    def close(self, eof=False):
        if self.process.poll() is None:
            if not eof:
                self.send("quit")
            self.process.stdin.close()
        try:
            assert self.process.wait(timeout=2) == 0
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()
            self.thread.join(1)
            self.process.stdout.close()


def feed(shared, stage, err=0, alive=True):
    # Simulate the companion's FILETIME heartbeat and status without opening a radio.
    stamp = time.time_ns() // 100 + 116444736000000000 if alive else 0
    struct.pack_into("<II", shared, 20, stage, err)
    struct.pack_into("<q", shared, 8, stamp)


def take(shared, value):
    end = time.monotonic() + 1.5
    while time.monotonic() < end:
        if struct.unpack_from("<i", shared, 16)[0] == value:
            struct.pack_into("<i", shared, 16, 0)
            return
        time.sleep(0.02)
    raise AssertionError(f"Expected command {value} in {struct.unpack('<qqiiii', shared)}")


def publish(info, flags, side=3, notice=0, target="TestPhone"):
    label = target.encode("utf-16le")
    stamp = time.time_ns() // 100 + 116444736000000000
    struct.pack_into("<IIiIIIIIIIq96s", info, 0, 2, flags, side, 173, 0, 421,
                     58, 13, 1, notice, stamp, label)


def exercise(host, mem, seq):
    host.send("reply", seq=seq, ok=False, error="permission denied")
    host.page("允许蓝牙权限")
    assert host.actions["right"]["primary"]
    host.click("start")
    host.click("test")
    host.click("reverse", checked=True)
    host.page("启动后台助手")
    assert host.actions["reverse"]["checked"] and "start" not in host.actions
    host.click("fast")
    host.page("打开助手文件夹")
    assert host.actions["fast"]["primary"] and struct.unpack_from("<I", mem, 28)[0] == 7
    for key, expected in (("left",15), ("off",23), ("right",7), ("left",15)):
        host.click(key)
        host.page("虚拟屏位置")
        assert host.actions[key]["primary"] and struct.unpack_from("<I", mem, 28)[0] == expected
    host.click("normal")
    host.page("指针速度")
    assert struct.unpack_from("<I", mem, 28)[0] == 14
    host.click("fast")
    host.page("虚拟屏位置")
    assert struct.unpack_from("<I", mem, 28)[0] == 15
    host.click("right", source="tray")
    host.click("off", route="old")
    host.quiet()
    take(mem, 0)
    feed(mem, 1)
    host.page("助手就绪")
    host.click("start", source="tray")
    host.click("show")
    host.click("exit")
    host.click("login", checked=True)
    host.click("basic")
    host.click("show", route="stale")
    host.click("show", source="peer")
    host.send("reply", seq=2, ok=True)
    host.quiet()
    take(mem, 0)
    for desc, props in (
        ("请打开 Windows 蓝牙", {"on": False}),
        ("不支持低功耗蓝牙外设", {"on": True, "server": False, "le": True}),
        ("蓝牙已开启", {"on": True, "server": True, "le": True}),
    ):
        host.click("refresh")
        seq = host.read("bluetooth_info")["seq"]
        host.page("正在检查")
        host.send("reply", seq=seq, ok=True, **props)
        host.page(desc)
    host.menu("start")
    host.click("start")
    take(mem, 2)
    feed(mem, 2)
    host.page("正在启动服务")
    host.menu("stop")
    feed(mem, 3)
    host.page("正在广播")
    host.click("start", source="tray")
    host.click("test")
    host.quiet()
    take(mem, 0)
    feed(mem, 4)
    page = host.page("1 台设备已订阅")
    assert len(page["sections"]) == 4
    text = json.dumps(page, ensure_ascii=False)
    assert all(key in text for key in ("测试指针", "辅助触控", "不会点击"))
    assert "grab" not in host.actions and host.actions["login"]["disabled"]
    host.click("grab")
    host.click("test", source="tray")
    host.click("test", route="stale")
    host.quiet()
    take(mem, 0)
    host.click("test")
    take(mem, 5)
    host.click("off")
    host.page("虚拟屏已关闭")
    host.click("left")
    host.page("滑入虚拟屏")
    host.click("show", source="tray")
    host.quiet()
    take(mem, 0)
    feed(mem, 5)
    assert len(host.page("按 Esc")["sections"]) == 4
    host.menu("release", "stop")
    host.click("test")
    host.quiet()
    take(mem, 0)
    host.click("release", source="tray")
    take(mem, 4)
    feed(mem, 6)
    host.page("设备已暂停输入")
    host.menu("stop")
    feed(mem, 7)
    host.page("输入已锁定")
    host.click("test")
    host.quiet()
    take(mem, 0)
    host.click("stop")
    take(mem, 3)
    feed(mem, 9)
    host.page("正在停止服务")
    host.menu()
    feed(mem, 8, 0x80070005)
    host.page("0x80070005")
    host.menu("start", "stop")
    feed(mem, 5, alive=False)
    host.page("启动后台助手")
    host.menu()
    host.click("start")
    host.click("release", source="tray")
    host.click("grab")
    host.click("exit")
    host.click("login", checked=True)
    host.quiet()
    take(mem, 0)


def modern(host, mem, info):
    publish(info, 1 | 256)
    feed(mem, 1)
    host.page("助手就绪")
    host.menu("start")
    assert host.actions["wheel"]["primary"] and not host.actions["login"]["disabled"]
    for key, fmt in (("basic", 1), ("wide", 2), ("narrow", 3), ("wheel", 0)):
        host.click(key)
        host.page("报告格式")
        assert host.actions[key]["primary"] and struct.unpack_from("<I", mem, 28)[0] == 15 + 32 * fmt
    host.click("grab")
    host.click("exit", source="tray")
    host.click("login", source="tray", checked=True)
    host.click("login", route="stale", checked=True)
    host.click("login")
    host.quiet()
    take(mem, 0)
    host.click("login", checked=True)
    take(mem, 7)
    publish(info, 3 | 256)
    host.page("不自动广播")
    assert host.actions["login"]["checked"]
    host.click("login", checked=False)
    take(mem, 8)
    publish(info, 1 | 256)
    host.page("登录时启动")
    assert not host.actions["login"]["checked"]
    host.click("exit")
    take(mem, 9)
    feed(mem, 2)
    host.page("正在启动服务")
    host.menu("stop")
    publish(info, 1 | (2 << 16))
    host.page("正在恢复蓝牙鼠标")
    assert "stop" in host.actions
    publish(info, 1)
    host.page("正在启动服务")
    feed(mem, 4)
    page = host.page("手动接管")
    assert host.actions["wide"]["disabled"] and "exit" not in host.actions
    text = json.dumps(page, ensure_ascii=False)
    assert all(x in text for x in ("向下", "Esc", "173", "421", "13 ms", "58"))
    host.click("left")  # Stored left, actual below. Re-apply the explicit preference.
    take(mem, 10)
    host.click("grab", source="tray")
    host.click("grab", route="old")
    host.click("exit")
    host.click("wide")
    host.quiet()
    take(mem, 0)
    host.click("grab")
    take(mem, 6)
    publish(info, 5)
    host.page("正在测试")
    host.click("grab")
    host.click("test")
    host.quiet()
    take(mem, 0)
    publish(info, 17)
    feed(mem, 5)
    host.page("按 Esc")
    host.menu("release", "stop")
    host.click("release")
    take(mem, 4)
    feed(mem, 4)
    publish(info, 9, notice=1)
    page = host.page("手动接管失败")
    host.menu("stop")
    assert "Boot" in json.dumps(page, ensure_ascii=False)
    publish(info, 1, notice=3)
    host.page("虚拟屏")
    publish(info, 1, notice=2)
    host.page("登录时启动")
    feed(mem, 1, alive=False)
    host.page("启动后台助手")
    host.menu()
    assert "login" not in host.actions and "exit" not in host.actions


def keyboard_controls(host, mem, info):
    def prefs():
        return struct.unpack_from("<I", mem, 28)[0]

    # An old helper can still run every mouse mode without taking the keyboard.
    publish(info, 1)
    feed(mem, 1)
    host.page("当前仅支持鼠标")
    host.menu("start")
    assert host.actions["keyboard"]["disabled"] and not host.actions["keyboard"]["checked"]
    host.click("keyboard", checked=True)
    host.quiet()
    assert prefs() == 15
    capable, subscribed, typing = 1 | 128, 32, 64
    publish(info, capable)
    host.page("键盘跟随鼠标")
    assert not host.actions["keyboard"]["disabled"]
    host.click("keyboard", source="tray", checked=True)
    host.click("keyboard", route="old", checked=True)
    host.click("keyboard")
    host.click("keyboard", checked="true")
    host.quiet()
    assert prefs() == 15
    host.click("wide")
    host.page("报告格式")
    assert prefs() == 15 + 64
    host.click("keyboard", checked=True)
    host.page("输入法和选字")
    assert host.actions["keyboard"]["checked"] and host.actions["wheel"]["primary"]
    for fmt in ("wheel", "basic", "wide", "narrow"):
        assert host.actions[fmt]["disabled"]
        host.click(fmt)
    host.quiet()
    assert prefs() == 15 + 64 + 128
    host.click("start")
    take(mem, 2)
    feed(mem, 4)
    host.page("手机尚未连接键盘")
    host.menu("stop")
    assert host.actions["keyboard"]["disabled"]
    host.click("keyboard", checked=False)
    host.quiet()
    assert prefs() & 128
    publish(info, capable | subscribed)
    host.page("键鼠已连接")
    feed(mem, 5)
    host.page("未接管键盘")
    host.menu("release", "stop")
    assert host.actions["release"]["label"] == "释放鼠标"
    publish(info, capable | subscribed | typing)
    host.page("键盘已切到手机")
    host.menu("release", "stop")  # Same IDs, different release label.
    assert host.actions["release"]["label"] == "释放键鼠"
    host.click("release")
    take(mem, 4)
    # A stale capture flag must not claim typing while suspended.
    feed(mem, 6)
    page = host.page("设备已暂停输入")
    host.menu("stop")
    assert "按键正在发往手机" not in json.dumps(page, ensure_ascii=False)
    assert "键盘留在电脑" in host.actions["keyboard"]["hint"]
    publish(info, capable)
    feed(mem, 1)
    host.page("助手就绪")
    host.menu("start")
    host.click("keyboard", checked=False)
    host.page("键盘跟随鼠标")
    assert not host.actions["keyboard"]["checked"]
    assert host.actions["wide"]["primary"] and not host.actions["wide"]["disabled"]
    assert prefs() == 15 + 64
    host.click("wheel")
    host.page("报告格式")
    assert prefs() == 15
    take(mem, 0)
    # The simulated helper owns its heartbeat. End that side of the
    # handshake before shutting down the real plugin worker.
    feed(mem, 1, alive=False)
    host.page("启动后台助手")
    host.menu()
    assert "keyboard" not in host.actions
    assert struct.unpack_from("<q", mem, 8)[0] == 0


def onboarding(worker, directory):
    # Simulate a host in a custom location with spaces and non-ASCII characters.
    app = directory / "应用 安装" / "plugins" / "local.nekomouse"
    data = directory / "profile" / "plugins" / "local.nekomouse"
    app.mkdir(parents=True)
    data.mkdir(parents=True)
    program = app / "NekoMouse.exe"
    shutil.copyfile(worker, program)
    host = Host(program, data)
    try:
        host.send("config", values={})
        probe = host.read("bluetooth_info")
        host.page("复制助手目录")
        host.menu()
        assert host.actions["copyFolder"]["primary"]
        host.click("copyFolder", source="tray")
        host.click("copyFolder", route="old")
        host.click("copyFolder", source="peer")
        host.quiet()

        def copy_folder():
            host.click("copyFolder", values={"path": "different path"})
            request = host.read("clipboard")
            assert set(request) == {"call", "seq", "text"} and request["text"] == str(app)
            host.page("正在复制")
            assert host.actions["copyFolder"]["disabled"]
            return request["seq"]

        copy = copy_folder()
        host.click("copyFolder")
        host.send("reply", seq=probe["seq"], ok=True, on=True, server=True, le=True)
        host.page("蓝牙已开启")
        assert host.actions["copyFolder"]["disabled"]
        host.send("reply", seq=copy, ok=False, error="permission: clipboard")
        denied = host.page("未授权写入剪贴板")
        assert str(app) in [r["hint"] for r in denied["sections"][0]["rows"]]
        assert not host.actions["copyFolder"]["disabled"]
        copy = copy_folder()
        host.send("reply", seq=copy, ok=True)
        host.page("目录已复制")
        host.click("help")
        host.page("检查启动位置")
        host.click("help")
        assert "检查启动位置" not in str(host.page("目录已复制"))
        copy = copy_folder()
        host.page("复制未成功", timeout=7)
        host.send("reply", seq=copy, ok=True)
        host.quiet()
        late = copy_folder()
        with (data / "mouse-v1.dat").open("r+b") as f, mmap.mmap(f.fileno(), 0) as shared, \
             (data / "mouse-view-v1.dat").open("r+b") as v, mmap.mmap(v.fileno(), 0) as info:
            publish(info, 1 | 128)
            feed(shared, 1)
            host.page("旧版助手仍在运行")
            host.menu("start")
            assert host.actions["login"]["disabled"]
            host.click("login", checked=True)
            host.quiet()
            take(shared, 0)
            publish(info, 3 | 128)
            host.page("登录时启动")
            assert not host.actions["login"]["disabled"]
            host.click("login", checked=False)
            take(shared, 8)
            host.send("reply", seq=late, ok=True)
            host.click("copyFolder")
            host.click("help")
            host.quiet()
            publish(info, 1 | 128 | 256)
            ready = host.page("助手就绪")
            assert "旧版助手" not in str(ready) and "首次配对" in str(ready)
            assert not host.actions["start"]["disabled"]
            publish(info, 1 | 128 | 256, notice=4)
            host.page("已有同名启动项")
            publish(info, 1 | 128 | 512)
            host.page("后台助手较新")
            feed(shared, 1, alive=False)
            page = host.page("复制助手目录")
            host.menu()
            assert "目录已复制" not in str(page)
            take(shared, 0)
    finally:
        host.close()


def recovery(worker, directory):
    directory.mkdir()
    details = directory / "mouse-view-v1.dat"
    details.write_bytes(b"unknown")
    host = Host(worker, directory)
    try:
        host.send("config", values={})
        seq = host.read("bluetooth_info")["seq"]
        host.page("无法读取助手状态")
        host.menu()
        host.send("reply", seq=seq, ok=True, on=True, le=True, server=True)
        host.page("蓝牙已开启")
        with (directory / "mouse-v1.dat").open("r+b") as f, mmap.mmap(f.fileno(), 0) as mem:
            feed(mem, 1)
            host.page("无法读取助手状态")
            assert host.actions["start"]["disabled"] and "exit" in host.actions
            host.click("exit")
            take(mem, 9)
            host.click("retryData")
            host.page("重试失败")
            assert details.read_bytes() == b"unknown"
            details.write_bytes(bytes(144))
            host.click("retryData")
            host.page("助手就绪")
            host.menu("start")
            assert "retryData" not in host.actions and not host.actions["start"]["disabled"]
            with details.open("r+b") as v, mmap.mmap(v.fileno(), 0) as info:
                # A running helper can survive a rapid permission change/restart.
                host.click("refresh")
                seq = host.read("bluetooth_info")["seq"]
                host.page("正在检查")
                host.menu()
                publish(info, 1 | 256)
                feed(mem, 4)
                host.page("指针测试")
                host.menu("stop")
                host.send("reply", seq=seq, ok=False, error="permission: bluetooth")
                host.page("允许蓝牙权限")
                assert host.actions["test"]["disabled"] and "grab" not in host.actions
                host.click("test")
                host.click("grab")
                take(mem, 3)
                feed(mem, 1)
                host.page("助手就绪")
                host.menu()
                assert host.actions["start"]["disabled"]
    finally:
        host.close()


def run(worker, directory):
    onboarding(worker, directory)
    recovery(worker, directory / "repair")
    host = Host(worker, directory)
    path = directory / "mouse-v1.dat"
    try:
        host.send("config", values={})
        seq = host.read("bluetooth_info")["seq"]
        host.page("NekoMouse.exe")
        host.menu()
        assert path.stat().st_size == 32
        with path.open("r+b") as file, mmap.mmap(file.fileno(), 0) as mem:
            assert struct.unpack_from("<q", mem)[0] > 0
            exercise(host, mem, seq)
            with (directory / "mouse-view-v1.dat").open("r+b") as info_file, mmap.mmap(info_file.fileno(), 0) as info:
                assert len(info) == 144
                modern(host, mem, info)
                keyboard_controls(host, mem, info)
    finally:
        host.close()
    assert struct.unpack("<qqiiii", path.read_bytes())[0:3] == (0, 0, 0)
    restarted = Host(worker, directory)
    try:
        restarted.send("config", values={})
        restarted.read("bluetooth_info")
        restarted.page("复制助手目录")
        restarted.menu()
        assert restarted.actions["fast"]["primary"] and restarted.actions["reverse"]["checked"]
        assert restarted.actions["left"]["primary"]
    finally:
        restarted.close(eof=True)
    # Unknown files must not be overwritten or treated as IPC.
    path.write_bytes(b"test")
    invalid = Host(worker, directory)
    try:
        invalid.send("config", values={})
        invalid.read("bluetooth_info")
        invalid.page("无法打开插件数据")
        invalid.menu()
        assert set(invalid.actions) == {"retryData", "refresh"}
        invalid.click("copyFolder")
        invalid.click("retryData", source="tray")
        invalid.quiet()
        invalid.click("retryData")
        invalid.page("重试失败")
        assert path.read_bytes() == b"test"
        path.write_bytes(b"")
        invalid.click("retryData")
        invalid.page("复制助手目录")
        assert path.stat().st_size == 32
    finally:
        invalid.close()
    assert path.read_bytes() == bytes(32)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: python test_plugin.py path/to/NekoMouse.exe")
    with tempfile.TemporaryDirectory(prefix="Neko Mouse 测试 ") as temp:
        run(Path(sys.argv[1]).resolve(strict=True), Path(temp))
    print("NPP worker passed: first run, folder copy and denial, timeouts, version changes, pages, tray, permissions, IPC, display side, pointer test, keyboard routing, preferences, shutdown, invalid data recovery")
