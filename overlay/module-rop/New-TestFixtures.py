"""生成可公开复现的测试工程。只使用整数测试信号和 Python 标准库。"""
import argparse
import hashlib
from pathlib import Path
from struct import pack, pack_into


ROWS = (64, 64, 64, 86)
ORDERS = bytes([0, 1, 2, 3, 255])
SHA256 = {
    "fixture.it": "dc962e099e8e1b3965208e17c84f6b6eb1f99dfc28346928756d5c219923bef5",
    "test-grid.it": "f2f418e10097df6de5452fba361a1950e4961bbac9a9a13f3caa27e0a10ca6a8",
    "shared.mptm": "63e342087b4220af19089b9c3e6762b6a0a39a3b55b01ebf6361291351177bb0",
}


def instrument(index):
    data = bytearray(554)
    data[:4] = b"IMPI"
    pack_into("<3B", data, 23, 60, 128, 160)
    pack_into("<HB", data, 28, 0x214, 1)
    pack_into("<26s", data, 32, b"Lead" if index == 1 else b"Instrument %d" % index)
    for key in range(120):
        pack_into("<BB", data, 64 + 2 * key, key, index)
    # 音量包络，三个节点。
    pack_into("<BB", data, 304, 1, 3)
    for i, volume in enumerate((64, 48, 0)):
        pack_into("<BH", data, 310 + 3 * i, volume, 8 * i)
    return data


def pattern(number, grid):
    data = bytearray()
    for row in range(ROWS[number]):
        if not grid and row == 0:
            for channel in range(7):
                data.extend((0x81 + channel, 7, 60, 7 * number + channel + 1, 51))
        elif grid:
            # 每行两格，首行增加 15 格，共 278 * 2 + 15 = 571 个普通音符。
            if number == 0 and row == 20:
                data.extend((0x81, 9, 255, 19, 0xD3))
            for channel in range(1, 18 if number == row == 0 else 3):
                if number == 0 and row == 21 and channel == 1:
                    data.extend((0x81, 7, 71, 1, 33))
                else:
                    data.extend((0x81 + channel, 7, 60, channel % 7 + 1, 40))
        data.append(0)
    return pack("<HHI", len(data), ROWS[number], 0) + data


def module(grid):
    channels, instruments, samples = (19, 7, 76) if grid else (7, 0, 28)
    data = bytearray(192)
    pack_into("<4s26sBB", data, 0, b"IMPM", b"ROP test grid" if grid else b"ROP fixture", 4, 16)
    pack_into("<8H", data, 32, len(ORDERS), instruments, samples, len(ROWS),
              0x214, 0x214, 13 if grid else 9, 1)
    pack_into("<6B", data, 48, 128, 48, 6, 160, 128, 0)
    data[64:128] = bytes([32] * channels + [255] * (64 - channels))
    data[128:192] = bytes([64] * 64)
    data.extend(ORDERS)
    table = len(data)
    data.extend(bytes(4 * (instruments + samples + len(ROWS))))
    if grid:
        names = b"".join(pack("<20s", b"Lead" if i == 0 else b"Channel %d" % (i + 1))
                         for i in range(channels))
        data.extend(pack("<4sI", b"CNAM", len(names)) + names)
    message = b"ROP test module\rSecond line for editing.\0"
    pack_into("<HI", data, 54, len(message), len(data))
    data.extend(message)

    def append_block(block):
        nonlocal table
        pack_into("<I", data, table, len(data))
        table += 4
        data.extend(block)

    for i in range(1, instruments + 1):
        append_block(instrument(i))
    headers = []
    for i in range(1, samples + 1):
        sample = bytearray(80)
        sample[:4] = b"IMPS"
        pack_into("<BBB26sBB", sample, 17, 64, 1, 64, b"Signal %d" % i, 1, 32)
        headers.append(len(data))
        append_block(sample)
    for number in range(len(ROWS)):
        append_block(pattern(number, grid))
    for i, offset in enumerate(headers):
        # 单声道有符号 8 位三角波。长采样用于分轨，短采样用于 PCM 分页。
        length = 1024 if grid else 48000
        cycle = bytes((abs(x - 16) - 8) % 256 for x in range(32))
        pack_into("<I", data, offset + 48, length)
        pack_into("<I", data, offset + 60, 8000 + 32 * (i % 7))
        pack_into("<I", data, offset + 72, len(data))
        data.extend(cycle * (length // len(cycle)))
    return data


def ssb(name, items):
    # OpenMPT 的 SSB 容器，仅写可变长度键、块位置和大小。
    # 自适应整数的低两位为 01，表示采用两字节编码。
    def number(value):
        return pack("<H", (value << 2) | 1)

    header = b"228" + bytes([len(name)]) + name + bytes([12, 8, 0, 1, 1]) + number(len(items))
    offset = len(header) + 2
    blocks = bytearray()
    index = bytearray()
    for key, block in items:
        index.extend(bytes([len(key) << 1]) + key + number(offset) + number(len(block)))
        blocks.extend(block)
        offset += len(block)
    return header + number(offset) + blocks + index


def shared_module():
    # IT 仅有一张顺序表。另建 MPTM，在两个序列的不同位置引用主题 0。
    data = module(True)
    pack_into("<H", data, 40, 0x891)
    sequences = [(b"n", b"\x02"), (b"c", b"\x00")]
    for i, orders in enumerate(((0, 1), (2, 0, 3))):
        sequence = ssb(b"mptSeq", [(b"l", pack("<H", len(orders))),
                                   (b"a", pack("<%dH" % len(orders), *orders))])
        sequences.append((bytes([i]), sequence))
    extension = ssb(b"mptm", [(b"mptSeqC", ssb(b"mptSeqC", sequences))])
    return data + extension + pack("<I", len(data))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    for name, data in (("fixture.it", module(False)), ("test-grid.it", module(True)),
                       ("shared.mptm", shared_module())):
        target = args.directory / name
        digest = hashlib.sha256(data).hexdigest()
        if digest != SHA256[name]:
            raise ValueError("生成内容与测试基线不符 " + name)
        try:
            with target.open("xb") as output:
                output.write(data)
        except FileExistsError:
            print("保留已有文件", name)
            continue
        if hashlib.sha256(target.read_bytes()).hexdigest() != digest:
            raise ValueError("工程回读不符 " + name)
        print(digest, name)


if __name__ == "__main__":
    main()
