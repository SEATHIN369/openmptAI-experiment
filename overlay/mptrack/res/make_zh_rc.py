#!/usr/bin/env python3
# Generates mptrack/mptrack_zh-CN.rc (Simplified Chinese satellite resources)
# from the English mptrack/mptrack.rc plus index-based translations in res/zh/part*.txt.
# Run from anywhere.

import glob
import hashlib
import os
import re
import sys

from zh_variant import variant_zh as _variant_zh

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '..', 'mptrack.rc')
DST = os.path.join(HERE, '..', 'mptrack_zh-CN.rc')
ZH_DIR = os.path.join(HERE, 'zh')

# magic = 魔改版特制汉化（Pattern=主题、theme=外观、圆体）；
# plain = 普通汉化版（Pattern 保留英文、theme=主题、默认字体）。
VARIANT = 'magic'
for _a in sys.argv[1:]:
    if _a.startswith('--variant='):
        VARIANT = _a.split('=', 1)[1]
if VARIANT not in ('magic', 'plain'):
    raise SystemExit('unknown variant %r (magic|plain)' % VARIANT)

def variant_zh(en, zh):
    return _variant_zh(en, zh, VARIANT)


EXPECTED_UNIQUE = 839
EXPECTED_HASH = '1ace7f120d13'

# Menu entries containing accelerators are skipped by the extractor (backslash),
# so they are translated separately by exact text.
MENU = {
    'AI Session': 'AI 会话',
    '&File': '文件(&F)',
    '&New\\tCtrl+N': '新建(&N)\\tCtrl+N',
    '&Open...\\tCtrl+O': '打开(&O)...\\tCtrl+O',
    'Open template': '打开模板',
    'Appen&d Module...': '追加模块(&D)...',
    '&Close': '关闭(&C)',
    'C&lose All': '关闭全部(&L)',
    '&Save\\tCtrl+S': '保存(&S)\\tCtrl+S',
    'Save &As...': '另存为(&A)...',
    'Save Cop&y...': '保存副本(&Y)...',
    'Save as Template...': '保存为模板...',
    'Compatibility &Export...': '兼容性导出(&E)...',
    'Stream Export...': '导出音频流...',
    'Export as M&IDI...': '导出为 MIDI(&I)...',
    'Export O&PL Register Dump...': '导出 OPL 寄存器转储(&P)...',
    'Import &MIDI Library...': '导入 MIDI 库(&M)...',
    'Add Sound &Bank...': '添加音色库(&B)...',
    'Recent File': '最近文件',
    'E&xit': '退出(&X)',
    'P&layer': '播放(&L)',
    '&Play\\tF5': '播放(&P)\\tF5',
    'P&lay from start\\tF6': '从头播放(&L)\\tF6',
    '&Stop\\tESC': '停止(&S)\\tESC',
    'P&ause\\tF8': '暂停(&A)\\tF8',
    '&MIDI Record\\tF9': 'MIDI 录制(&M)\\tF9',
    '&Estimate song length': '估计歌曲长度(&E)',
    'Approx. real &BPM': '约实际 BPM(&B)',
    '&Edit': '编辑(&E)',
    '&Undo\\tCtrl+Z': '撤销(&U)\\tCtrl+Z',
    '&Redo': '重做(&R)',
    'Cu&t\\tCtrl+X': '剪切(&T)\\tCtrl+X',
    '&Copy\\tCtrl+C': '复制(&C)\\tCtrl+C',
    '&Paste\\tCtrl+V': '粘贴(&V)\\tCtrl+V',
    'Paste &Special': '特殊粘贴(&S)',
    '&Mix Paste\\tCtrl+M': '混合粘贴(&M)\\tCtrl+M',
    'Mix Paste (IT Style)': '混合粘贴（IT 风格）',
    'Paste &Flood': '溢出粘贴(&F)',
    '&Push Forward Paste (Insert)': '前推粘贴（插入）(&P)',
    'Select &All\\tCtrl+5': '全选(&A)\\tCtrl+5',
    'C&leanup...': '清理(&L)...',
    'Auto&matic Sample Trimmer': '自动采样修剪器(&M)',
    '&Find\\tCtrl+F': '查找(&F)\\tCtrl+F',
    'Find &Next\\tF3': '查找下一个(&N)\\tF3',
    '&Goto': '转到(&G)',
    'Split &Keyboard Settings': '分割键盘设置(&K)',
    '&View': '视图(&V)',
    '&Globals\\tAlt+G': '全局设置(&G)\\tAlt+G',
    '&Patterns\\tAlt+P': '模式(&P)\\tAlt+P',
    '&Samples\\tAlt+S': '采样(&S)\\tAlt+S',
    '&Instruments\\tAlt+N': '乐器(&N)\\tAlt+N',
    '&Comments\\tShift+F9': '注释(&C)\\tShift+F9',
    '&Toolbars': '工具栏(&T)',
    '&Main': '主工具栏(&M)',
    'S&etup...': '设置(&E)...',
    'Pl&ugin Manager': '插件管理器(&U)',
    'Ch&annel Manager': '通道管理器(&A)',
    'Clipboard Manager': '剪贴板管理器',
    'Song P&roperties': '歌曲属性(&R)',
    '&Zxx Macro Configuration': 'Zxx 宏配置(&Z)',
    '&MIDI Mapping': 'MIDI 映射(&M)',
    'Edit &History': '编辑历史(&H)',
    '&Find MPT Hacks in Song': '查找歌曲中的 MPT 兼容性技巧(&F)',
    '&Window': '窗口(&W)',
    '&New Window': '新建窗口(&N)',
    '&Cascade': '层叠(&C)',
    '&Tile Horizontal': '水平平铺(&T)',
    'Tile &Vertical': '垂直平铺(&V)',
    '&Arrange Icons': '排列图标(&A)',
    'S&plit': '拆分(&P)',
    '&Help': '帮助(&H)',
    '&Help...': '帮助(&H)...',
    '&Report a Bug': '报告错误(&R)',
    '&Example Modules': '示例模块(&E)',
    'Show Settings Folder': '显示设置文件夹(&S)',
    '&OpenMPT Website': 'OpenMPT 网站(&O)',
    '&Web Resources': '网络资源(&W)',
    'Check for &Updates...': '检查更新(&U)...',
    '&About OpenMPT': '关于 OpenMPT(&A)',
}

# Full resource lines that contain embedded quotes or newlines cannot be
# translated by the token-based pass, so they are replaced verbatim.
LINE_TEXT = {
    r'"The following external samples could not be found.\nDouble-click an entry to set its new file location.\nClick ""Scan Folder"" to search for matching filenames of all missing samples in a folder."':
    r'"找不到以下外部采样。\n双击条目以设置其新的文件位置。\n点击“扫描文件夹”以在文件夹中搜索所有缺失采样的匹配文件名。"',
    r'"The following plugins could not be found.\nYou can remove the checked plugins by pressing ""Remove"".\nPressing ""OK"" keeps the plugins in your library."':
    r'"找不到以下插件。\n你可以按“移除”来移除勾选的插件。\n按“确定”将插件保留在库中。"',
    r'"The following external samples have been modified or are missing on disk.\nYou can either update the external files or choose to embed them in the module instead.\nCheck the samples to which you would like to apply this action."':
    r'"以下外部采样已修改或磁盘上缺失。\n你可以更新外部文件，或选择将它们嵌入模块中。\n勾选要应用此操作的采样。"',
    r'"In ""Relative"" Base Key mode, all notes are relative to a previously entered note in the pattern cell where the chord is entered."':
    r'"在“相对”基准音模式下，所有音符都相对于在输入和弦的模式单元格中此前输入的音符。"',
    r'"URL:"':
    r'"网址："',
}

QUOTED = re.compile(r'"((?:[^"\\]|\\.)*)"')
HEADER = re.compile(r'^(?:[A-Za-z_]\w*\s+)?(MENU|DIALOGEX|DIALOG|STRINGTABLE|DLGINIT|AFX_DIALOG_LAYOUT|VERSIONINFO|TEXTINCLUDE)\b')
CLASSES = {
    'MS Shell Dlg', 'Button', 'Static', 'Edit', 'ComboBox', 'ComboBoxEx32', 'SysListView32',
    'SysTabControl32', 'SysTreeView32', 'SysIPAddress32', 'ScrollBar', 'RichEdit20A', 'RichEdit20W',
    'RICHEDIT', 'msctls_trackbar32', 'msctls_updown32', 'msctls_progress32', 'msctls_statusbar32',
}


# Exact-match overrides, applied even for strings rejected by accepted()
# (containing '/') and for entries still missing from res/zh/part*.txt.
EXTRA = {
    'Ticks/Row:': 'Ticks/行：',
    'Tic&ks / Row:': 'Ticks / 行：(&K)',
    '&Load Preset / Bank...': '加载预设 / 音色库(&L)...',
    '&Save Preset / Bank...': '保存预设 / 音色库(&S)...',
    '&ProTracker 1/2 Mode (MOD)': 'ProTracker 1/2 模式（MOD）(&P)',
    '&Respond to Play / Continue / Stop Song messages': '响应播放 / 继续 / 停止歌曲消息(&R)',
    '<a>Show which information would be transmitted to OpenMPT...</a>': '<a>显示将发送到 OpenMPT 的信息...</a>',
    'Add Silence / Create Sample': '添加静音 / 创建采样',
    'Add Silence / Resize': '添加静音 / 调整大小',
    "Creates a copy of the current module not using any of OpenMPT's IT / XM add-ons": '创建当前模块的副本，不使用 OpenMPT 的 IT / XM 扩展功能',
    'Dry/Wet Ratio': '干/湿比',
    'Export file to standard IT/XM.': '将文件导出为标准 IT/XM。',
    'Front/Rear Delay:': '前置/后置延迟：',
    'Go to row / channel / pattern / order': '转到行 / 通道 / 模式 / 顺序',
    'I/O Type:': '输入/输出类型：',
    'MIDI &Program / Percussion:': 'MIDI 音色 / 打击乐(&P)：',
    'MIDI Input / Output': 'MIDI 输入 / 输出',
    'N&ormalize 24-/32-bit Samples on Load': '加载时标准化 24/32 位采样(&O)',
    'Orders / Sequences:': '顺序 / 序列：',
    'Paths / Auto Save': '路径 / 自动保存',
    'Pitch Shifting / &Time Stretching': '变调 / 时间伸缩(&T)',
    'Pitch/Pan Separation': '音高/声像分离',
    'Pitch/Tempo Lock': '音高/速度锁定',
    'Plugin / MIDI': '插件 / MIDI',
    'Plugin/Param:': '插件/参数：',
    'Pre&view Samples / Instruments in File Browser': '在文件浏览器中预览采样 / 乐器(&V)',
    'Remove rows from / Add rows at:': '移除行自 / 添加行于：',
    'Select / Deselect &All': '全选 / 取消全选(&A)',
    'Show Pitch/Filter Envelope': '显示音高/滤波包络',
    'Show/hide row guidelines': '显示/隐藏行参考线',
    'Sample Parameters': '采样参数',
    'Update Channel': '更新通道',
    'Initial Volume:': '初始音量：',
    'Right-click on a band to change its center frequency': '右键单击频段以更改其中心频率',
    'Low': '低',
    '&Reverb': '混响(&R)',
    'Export': '导出',
    'Writing file...': '正在写入文件...',
    'MIDI Recording': 'MIDI 录制',
    'Pattern Si&ze:': '模式大小(&Z)：',
    'Plugin': '插件',
    'Sample': '采样',
    'Length: 000000 (16-bit)': '长度：000000（16 位）',
    '&Name': '名称(&N)',
    '&Mode': '模式(&M)',
    'Mix Settings': '混音设置',
    'MIDI Conversion Setup': 'MIDI 转换设置',
    'Pre-1.17RC3 mixing levels': '1.17RC3 之前的混音级别',
    'Soft &Panning': '柔和声像(&P)',
    'Set release node': '设置释音节点',
    'Row 000, Col 000': '行 000，列 000',
    'Configure the MIDI Mapping': '配置 MIDI 映射',
    'Warning:\\nChanging advanced settings might cause stability problems.\\nYou should only continue if you know what you are doing.': '警告：\\n更改高级设置可能导致稳定性问题。\\n只有在清楚自己在做什么时才应继续。',
}

# MFC's standard AFX_IDP_*/AFX_IDS_* prompts (normally pulled in via afxres.rc).
# Entries with %Ts placeholders are left out; LoadString cannot format them anyway.
MFC_PROMPTS = [
    ('AFX_IDS_OPENFILE', '打开'),
    ('AFX_IDS_SAVEFILE', '另存为'),
    ('AFX_IDS_ALLFILTER', '所有文件 (*.*)'),
    ('AFX_IDS_UNTITLED', '无标题'),
    ('AFX_IDS_HIDE', '隐藏(&H)'),
    ('AFX_IDS_MEMORY_EXCEPTION', '内存不足。'),
    ('AFX_IDS_NOT_SUPPORTED_EXCEPTION', '尝试执行不支持的操作。'),
    ('AFX_IDS_RESOURCE_EXCEPTION', '所需资源不可用。'),
    ('AFX_IDS_USER_EXCEPTION', '发生未知错误。'),
    ('AFX_IDS_INVALID_ARG_EXCEPTION', '遇到无效参数。'),
    ('AFX_IDP_INVALID_FILENAME', '文件名不正确。'),
    ('AFX_IDP_FAILED_TO_OPEN_DOC', '无法打开文档。'),
    ('AFX_IDP_FAILED_TO_SAVE_DOC', '无法保存文档。'),
    ('AFX_IDP_ASK_TO_SAVE', '是否将更改保存到 %1？'),
    ('AFX_IDP_FAILED_TO_CREATE_DOC', '无法创建空文档。'),
    ('AFX_IDP_FILE_TOO_LARGE', '文件过大，无法打开。'),
    ('AFX_IDP_FAILED_TO_START_PRINT', '无法启动打印作业。'),
    ('AFX_IDP_FAILED_TO_LAUNCH_HELP', '无法启动帮助。'),
    ('AFX_IDP_INTERNAL_FAILURE', '内部应用程序错误。'),
    ('AFX_IDP_COMMAND_FAILURE', '命令失败。'),
    ('AFX_IDP_FAILED_MEMORY_ALLOC', '内存不足，无法完成操作。'),
    ('AFX_IDP_GET_NOT_SUPPORTED', '无法读取只写属性。'),
    ('AFX_IDP_SET_NOT_SUPPORTED', '无法写入只读属性。'),
    ('AFX_IDP_UNREG_DONE', '系统注册表项已删除，INI 文件（如有）也已删除。'),
    ('AFX_IDP_UNREG_FAILURE', '未能删除全部系统注册表项（或 INI 文件）。'),
    ('AFX_IDP_FAILED_INVALID_FORMAT', '文件格式无法识别。'),
    ('AFX_IDP_FAILED_INVALID_PATH', '%1\\n找不到该文件。\\n请确认路径和文件名正确。'),
    ('AFX_IDP_FAILED_DISK_FULL', '目标磁盘已满。'),
    ('AFX_IDP_FAILED_ACCESS_READ', '无法读取 %1，文件正被其他程序打开。'),
    ('AFX_IDP_FAILED_ACCESS_WRITE', '无法写入 %1，文件为只读或正被其他程序打开。'),
    ('AFX_IDP_FAILED_IO_ERROR_READ', '读取 %1 时发生意外错误。'),
    ('AFX_IDP_FAILED_IO_ERROR_WRITE', '写入 %1 时发生意外错误。'),
    ('AFX_IDP_PARSE_INT', '请输入整数。'),
    ('AFX_IDP_PARSE_REAL', '请输入数字。'),
    ('AFX_IDP_PARSE_INT_RANGE', '请输入 %1 到 %2 之间的整数。'),
    ('AFX_IDP_PARSE_REAL_RANGE', '请输入 %1 到 %2 之间的数字。'),
    ('AFX_IDP_PARSE_STRING_SIZE', '最多输入 %1 个字符。'),
    ('AFX_IDP_PARSE_RADIO_BUTTON', '请选择一个按钮。'),
    ('AFX_IDP_PARSE_BYTE', '请输入 0 到 255 之间的整数。'),
    ('AFX_IDP_PARSE_UINT', '请输入正整数。'),
    ('AFX_IDP_PARSE_DATETIME', '请输入日期和/或时间。'),
    ('AFX_IDP_PARSE_CURRENCY', '请输入货币值。'),
    ('AFX_IDP_PARSE_GUID', '请输入 GUID。'),
    ('AFX_IDP_PARSE_TIME', '请输入时间。'),
    ('AFX_IDP_PARSE_DATE', '请输入日期。'),
    ('AFX_IDS_UNKNOWNTYPE', '未知类型'),
    ('AFX_IDP_FAILED_TO_NOTIFY', '%1\\n无法注册文档。\\n该文档可能已打开。'),
    ('AFX_IDS_NOT_DOCOBJECT', '文档对象服务器不支持该文件。'),
    ('AFX_IDP_NO_ERROR_AVAILABLE', '没有可用的错误信息。'),
    ('AFX_IDP_FILE_NONE', '未发生错误。'),
    ('AFX_IDP_FILE_GENERIC', '访问 %1 时发生未知错误。'),
    ('AFX_IDP_FILE_NOT_FOUND', '找不到 %1。'),
    ('AFX_IDP_FILE_BAD_PATH', '%1 包含不正确的路径。'),
    ('AFX_IDP_FILE_TOO_MANY_OPEN', '打开的文件过多，无法打开 %1。'),
    ('AFX_IDP_FILE_ACCESS_DENIED', '拒绝访问 %1。'),
    ('AFX_IDP_FILE_INVALID_FILE', '与 %1 关联的文件句柄无效。'),
    ('AFX_IDP_FILE_REMOVE_CURRENT', '无法删除 %1，因为它是当前目录。'),
    ('AFX_IDP_FILE_DIR_FULL', '目录已满，无法创建 %1。'),
    ('AFX_IDP_FILE_BAD_SEEK', '%1 定位失败。'),
    ('AFX_IDP_FILE_HARD_IO', '访问 %1 时发生硬件 I/O 错误。'),
    ('AFX_IDP_FILE_SHARING', '访问 %1 时发生共享冲突。'),
    ('AFX_IDP_FILE_LOCKING', '访问 %1 时发生锁定冲突。'),
    ('AFX_IDP_FILE_DISKFULL', '访问 %1 时磁盘已满。'),
    ('AFX_IDP_FILE_EOF', '尝试访问 %1 末尾之后的位置。'),
    ('AFX_IDS_UNNAMED_FILE', '未命名文件'),
    ('AFX_IDP_ARCH_NONE', '未发生错误。'),
    ('AFX_IDP_ARCH_GENERIC', '访问 %1 时发生未知错误。'),
    ('AFX_IDP_ARCH_READONLY', '尝试写入正在读取的 %1。'),
    ('AFX_IDP_ARCH_ENDOFFILE', '尝试访问 %1 末尾之后的位置。'),
    ('AFX_IDP_ARCH_WRITEONLY', '尝试读取正在写入的 %1。'),
    ('AFX_IDP_ARCH_BADINDEX', '%1 的格式不正确。'),
    ('AFX_IDP_ARCH_BADCLASS', '%1 包含意外的对象。'),
    ('AFX_IDP_ARCH_BADSCHEMA', '%1 包含不正确的架构。'),
    ('AFX_IDP_FAILED_MAPI_LOAD', '无法加载邮件系统支持。'),
    ('AFX_IDP_INVALID_MAPI_DLL', '邮件系统 DLL 无效。'),
    ('AFX_IDP_FAILED_MAPI_SEND', '发送邮件失败。'),
    ('AFX_IDS_OCC_SCALEUNITS_PIXELS', '像素'),
    ('AFX_IDP_SCRIPT_ERROR', '%1：%2\\n继续运行脚本？'),
    ('AFX_IDP_SCRIPT_DISPATCH_EXCEPTION', '调度异常：%1'),
    ('AFX_IDS_CHECKLISTBOX_UNCHECK', '取消勾选'),
    ('AFX_IDS_CHECKLISTBOX_CHECK', '勾选'),
    ('AFX_IDS_CHECKLISTBOX_MIXED', '混合'),
    ('AFX_IDS_AUTOSAVE_RECOVERY_ASK_1', '找到一个或多个自动保存的文档。'),
    ('AFX_IDS_AUTOSAVE_RECOVERY_ASK_2', '它们的保存时间比当前打开的文档更晚，包含程序关闭前所做的更改。'),
    ('AFX_IDS_AUTOSAVE_RECOVERY_ASK_3', '是否恢复这些自动保存的文档？'),
    ('AFX_IDS_AUTOSAVE_RECOVERY_ASK_4', '注意：如果选择恢复自动保存的文档，必须显式保存才能覆盖原文档；如果选择不恢复，这些自动保存版本将被删除。'),
    ('AFX_IDS_AUTOSAVE_RECOVERY_ASK_5', '恢复自动保存的文档\\n打开自动保存的版本，而不是显式保存的版本'),
    ('AFX_IDS_AUTOSAVE_RECOVERY_ASK_6', '不恢复自动保存的文档\\n使用最近一次显式保存的版本'),
]


def accepted(token):
    return bool(token) and '\\' not in token and '/' not in token and token not in CLASSES


def extract_unique(text):
    section = None
    order = []
    seen = set()
    for line in text.splitlines():
        s = line.strip()
        m = HEADER.match(s)
        if m:
            section = m.group(1)
            continue
        if s == 'END':
            section = None
            continue
        if s.startswith('FONT'):
            continue
        if section in ('MENU', 'DIALOGEX', 'DIALOG', 'STRINGTABLE'):
            mm = QUOTED.search(line)
            if mm:
                t = mm.group(1)
                if accepted(t) and t not in seen:
                    seen.add(t)
                    order.append(t)
    return order


def load_translations():
    mapping = {}
    for path in sorted(glob.glob(os.path.join(ZH_DIR, 'part*.txt'))):
        with open(path, 'r', encoding='utf-8') as f:
            for lineno, line in enumerate(f, 1):
                line = line.rstrip('\r\n')
                if not line:
                    continue
                parts = line.split('\t', 1)
                if len(parts) != 2 or not parts[0].isdigit():
                    raise SystemExit('bad line %s:%d' % (path, lineno))
                idx = int(parts[0])
                if idx in mapping:
                    raise SystemExit('duplicate index %d in %s:%d' % (idx, path, lineno))
                zh = parts[1]
                if '"' in zh or '\\' in zh:
                    raise SystemExit('unsupported character in translation %s:%d' % (path, lineno))
                mapping[idx] = zh
    return mapping


def load_multiline():
    # "description\ntooltip" string table entries (toolbar hints, status bar text).
    # Keys/values are kept as raw rc text, i.e. a newline is the two characters
    # backslash + n, so they can be matched against the token from mptrack.rc.
    mapping = {}
    path = os.path.join(ZH_DIR, 'multiline.txt')
    if not os.path.exists(path):
        return mapping
    with open(path, 'r', encoding='utf-8') as f:
        for lineno, line in enumerate(f, 1):
            line = line.rstrip('\r\n')
            if not line:
                continue
            parts = line.split('\t', 1)
            if len(parts) != 2 or not parts[0] or not parts[1]:
                raise SystemExit('bad line %s:%d' % (path, lineno))
            if '"' in parts[0] or '"' in parts[1]:
                raise SystemExit('unsupported quote in %s:%d' % (path, lineno))
            if parts[0] in mapping:
                raise SystemExit('duplicate entry %s:%d' % (path, lineno))
            mapping[parts[0]] = parts[1]
    return mapping


def translate_menu(text):
    begin = text.index('IDR_MAINFRAME MENU\r\n')
    end = text.index('\r\nEND\r\n', begin) + len('\r\nEND\r\n')
    b = text[begin:end]
    for en, zh in MENU.items():
        quoted = '"' + en + '"'
        if b.count(quoted) != 1:
            raise SystemExit('expected exactly one occurrence of %r in main menu' % quoted)
        b = b.replace(quoted, '"' + variant_zh(en, zh) + '"')
    return text[:begin] + b + text[end:]


def translate_generic(text, index_of, mapping, multiline, order):
    section = None
    out = []
    replaced = 0
    for line in text.split('\r\n'):
        s = line.strip()
        m = HEADER.match(s)
        if m:
            section = m.group(1)
            out.append(line)
            continue
        if s == 'END':
            section = None
            out.append(line)
            continue
        handled = False
        for en, zh in LINE_TEXT.items():
            if en in line:
                out.append(line.replace(en, variant_zh(en, zh)))
                replaced += 1
                handled = True
                break
        if handled:
            continue
        if s.startswith('FONT') or section not in ('MENU', 'DIALOGEX', 'DIALOG', 'STRINGTABLE'):
            out.append(line)
            continue
        mm = QUOTED.search(line)
        if not mm:
            out.append(line)
            continue
        t = mm.group(1)
        if t in EXTRA:
            out.append(line[:mm.start()] + '"' + variant_zh(t, EXTRA[t]) + '"' + line[mm.end():])
            replaced += 1
            continue
        if t in multiline:
            out.append(line[:mm.start()] + '"' + variant_zh(t, multiline[t]) + '"' + line[mm.end():])
            replaced += 1
            continue
        if not accepted(t):
            out.append(line)
            continue
        idx = index_of.get(t)
        if idx is not None and idx in mapping:
            out.append(line[:mm.start()] + '"' + variant_zh(order[idx - 1], mapping[idx]) + '"' + line[mm.end():])
            replaced += 1
        else:
            out.append(line)
    return '\r\n'.join(out), replaced


def main():
    with open(SRC, 'r', encoding='utf-8', newline='') as f:
        text = f.read()

    order = extract_unique(text)
    digest = hashlib.sha1('\n'.join(order).encode('utf-8')).hexdigest()[:12]
    if len(order) != EXPECTED_UNIQUE or digest != EXPECTED_HASH:
        raise SystemExit('string inventory changed: %d/%s (expected %d/%s) - review res/zh/part*.txt'
                         % (len(order), digest, EXPECTED_UNIQUE, EXPECTED_HASH))
    index_of = {t: i for i, t in enumerate(order, 1)}

    mapping = load_translations()
    multiline = load_multiline()

    text = text.replace('LANGUAGE LANG_ENGLISH, SUBLANG_ENGLISH_US', 'LANGUAGE LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED')
    text = text.replace('LANGUAGE LANG_ENGLISH, SUBLANG_ENGLISH_UK', 'LANGUAGE LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED')

    # Drop the trailing TEXTINCLUDE block (version info / MFC standard resources are not needed in the satellite DLL)
    tail = text.rfind('\r\n\r\n#ifndef APSTUDIO_INVOKED')
    if tail < 0:
        raise SystemExit('TEXTINCLUDE tail not found')
    text = text[:tail] + '\r\n'

    text = translate_menu(text)
    text, replaced = translate_generic(text, index_of, mapping, multiline, order)

    # Rounded Chinese UI font is a 魔改版 trait; the plain localization keeps the default.
    if VARIANT == 'magic':
        text = re.sub(r'(?m)^(FONT\s+8,\s*)"MS Shell Dlg"', lambda m: m.group(1) + '"未来圆SC"', text)

    # MFC framework prompt strings. The app calls AfxSetResourceHandle(satellite DLL),
    # so AfxLoadString(AFX_IDP_*) resolves inside the DLL; without these entries the
    # standard prompts (e.g. "Save changes to %1?") come out blank.
    text += '\r\nLANGUAGE LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED\r\n'
    text += 'STRINGTABLE DISCARDABLE\r\nBEGIN\r\n'
    for key, value in MFC_PROMPTS:
        text += '\t%s, "%s"\r\n' % (key, value)
    text += 'END\r\n'

    # Runtime translation table for strings generated in code (see mptrack/Localization.cpp).
    # Each variant gets its own transformed copy of strings.txt.
    strings_name = 'strings.%s.txt' % VARIANT
    with open(os.path.join(ZH_DIR, 'strings.txt'), 'r', encoding='utf-8', newline='') as f:
        raw = f.read()
    lines = []
    for line in raw.split('\n'):
        if '\t' in line:
            en, zh = line.split('\t', 1)
            line = en + '\t' + variant_zh(en, zh)
        lines.append(line)
    with open(os.path.join(ZH_DIR, strings_name), 'w', encoding='utf-8', newline='') as f:
        f.write('\n'.join(lines))
    text += '\r\nIDR_ZH_CN_STRINGS RCDATA "res\\\\zh\\\\%s"\r\n' % strings_name

    with open(DST, 'w', encoding='utf-8', newline='') as f:
        f.write(text)
    print('wrote %s [%s] (%d strings, %d translations applied)' % (os.path.normpath(DST), VARIANT, len(order), replaced))


if __name__ == '__main__':
    main()
