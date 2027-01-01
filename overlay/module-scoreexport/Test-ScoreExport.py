"""用 V3 回调桩驱动真实的曲谱导出 DLL。参数为编译出的 ScoreExport.dll。"""
import ctypes as c
import sys
import tempfile
import unittest
from pathlib import Path

U, P = c.c_uint32, c.c_void_p
Count = c.CFUNCTYPE(U, P)
Lookup = c.CFUNCTYPE(U, P, U)
Cell = c.CFUNCTYPE(U, P, U, U, U)
Save = c.CFUNCTYPE(P, P, P, P, P)


class Host(c.Structure):
    _fields_ = [
        ("size", U), ("version", U), ("ctx", P), ("channels", Count),
        ("instruments", P), ("patterns", P), ("rows", Lookup),
        ("count", Count), ("order", Lookup), ("note", Cell),
        ("instrument", Cell), ("save", Save), ("report", P),
        ("row_ms", P), ("bpm", P), ("serialize", P), ("import_", P),
    ]


class Menu(c.Structure):
    _fields_ = [
        ("size", U), ("target", U), ("command", c.c_wchar_p),
        ("instrument", U), ("count", U), ("commands", P), ("host", c.POINTER(Host)),
    ]


def export(order, cells):
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "测试.mid"
        name = c.create_unicode_buffer(str(path))
        host = Host(c.sizeof(Host), 3)
        host.channels = Count(lambda ctx: 1)
        host.rows = Lookup(lambda ctx, pat: 8 if pat in (0, 1) else 0)
        host.count = Count(lambda ctx: len(order))
        host.order = Lookup(lambda ctx, i: order[i])
        host.note = Cell(lambda ctx, p, r, ch: cells.get((p, r), (0, 0))[0])
        host.instrument = Cell(lambda ctx, p, r, ch: cells.get((p, r), (0, 0))[1])
        host.save = Save(lambda *_: c.addressof(name))
        menu = Menu(c.sizeof(Menu), 1, "export-midi", 1, 0, None, c.pointer(host))
        if not dll.MptModOnEvent(9, c.byref(menu)):
            raise RuntimeError("导出命令未被处理")
        data = iter(path.read_bytes()[22:])

    def delta():
        value = 0
        for byte in data:
            value = (value << 7) | (byte & 127)
            if byte < 128:
                return value
        raise ValueError("MIDI 事件缺少时长")

    tick, events = 0, []
    while True:
        tick += delta()
        status, key = next(data), next(data)
        if status == 255:
            for _ in range(delta()):
                next(data)
            if key == 47:
                return events, tick
            if key == 88:
                events.append(("拍号", tick))
        else:
            events.append((tick, status, key))
            next(data)


class Score(unittest.TestCase):
    # 每个主题 8 行，每行 120 tick。C-4 对应 MIDI 60。
    def test_replace(self):
        events, _ = export([0], {(0, 0): (49, 1), (0, 4): (53, 2)})
        self.assertEqual(events, [(0, 144, 60), (480, 128, 60)])

    def test_sustain(self):
        events, _ = export([0, 1], {(0, 7): (49, 1), (1, 7): (255, 0)})
        self.assertEqual(events, [(840, 144, 60), (1800, 128, 60)])

    def test_order(self):
        cells = {(0, 0): (49, 1), (1, 0): (53, 1), (1, 1): (254, 0)}
        expected = [(0, 144, 60), (960, 128, 60), (960, 144, 60),
                    (1920, 128, 60), (1920, 144, 64), (2040, 128, 64)]
        for order in ([0, 0, 1], [0, 65534, 0, 1, 65535, 0]):
            self.assertEqual(export(order, cells), (expected, 2880))

    def test_end(self):
        self.assertEqual(export([0, 1], {(0, 0): (49, 1)}),
                         ([(0, 144, 60), (1920, 128, 60)], 1920))


if __name__ == "__main__":
    dll = c.CDLL(str(Path(sys.argv.pop(1)).resolve()))
    unittest.main(testRunner=unittest.TextTestRunner(stream=sys.stdout, verbosity=2))
