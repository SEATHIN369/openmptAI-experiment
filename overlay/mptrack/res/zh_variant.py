#!/usr/bin/env python3
# 变体术语转换（UI 资源与手册共用，保证两边译名一致）。
#   magic = 魔改版：Pattern=主题（音乐语义）、theme=外观、圆体
#   plain = 普通汉化版：Pattern 保留英文、theme=主题、默认字体
# 判定以英文原文为准：只有英文里出现 pattern 的条目才改写「模式」，
# 且「模式」若对应英文 mode 短语则原样保留。

import re

# (中文短语, 英文里可能出现的 mode 说法)。命中任一英文说法才保护该中文短语。
MODE_GUARDS = sorted([
    ('现代速度模式', ['modern tempo mode']),
    ('经典速度模式', ['classic tempo mode']),
    ('替代速度模式', ['alternative tempo mode']),
    ('溢出粘贴模式', ['overflow paste mode']),
    ('兼容播放模式', ['compatible playback mode']),
    ('混音级别模式', ['mix level mode']),
    ('采样绘制模式', ['sample drawing mode']),
    ('合成运行模式', ['operation mode']),
    ('回声处理模式', ['echo processing mode']),
    ('四声道环绕模式', ['quad surround mode']),
    ('声道环绕模式', ['surround mode']),
    ('光标跟随模式', ['follow mode']),
    ('跟随模式', ['follow mode']),
    ('重采样模式', ['resampling mode']),
    ('放大模式', ['upscaling mode']),
    ('感知模式', ['awareness mode']),
    ('便携模式', ['portable mode']),
    ('声像模式', ['panning mode']),
    ('共享模式', ['shared mode']),
    ('独占模式', ['exclusive mode']),
    ('直接模式', ['direct mode']),
    ('绘制模式', ['draw mode', 'drawing mode']),
    ('滤波模式', ['filter mode']),
    ('滤波器模式', ['filter mode']),
    ('低保真模式', ['lo-fi mode']),
    ('混音模式', ['mix mode']),
    ('乐器模式', ['instrument mode']),
    ('采样模式', ['sample mode']),
    ('通道模式', ['channel mode']),
    ('排队模式', ['queue mode']),
    ('精细模式', ['fine mode']),
    ('加法模式', ['additive mode']),
    ('合成模式', ['synthesis mode']),
    ('运行模式', ['operation mode']),
    ('溢出模式', ['overflow mode']),
    ('深色模式', ['dark mode']),
    ('浅色模式', ['light mode']),
    ('录制模式', ['record mode']),
    ('速度模式', ['tempo mode']),
    ('释音模式', ['release mode']),
    ('兼容模式', ['compatibility mode', 'compatible mode']),
    ('播放模式', ['play mode']),
    ('循环模式', ['loop mode']),
    ('粘贴模式', ['paste mode']),
    ('经典模式', ['classic mode']),
    ('现代模式', ['modern mode']),
    ('单声道模式', ['mono mode']),
    ('立体声模式', ['stereo mode']),
    ('环绕模式', ['surround mode']),
    ('基准音模式', ['base key mode']),
    ('默认模式', ['default mode']),
    ('直观的模式', ['intuitive mode']),
    ('两种模式', ['two possible modes', 'two modes']),
    ('多种模式', ['different modes', 'many modes', 'various modes']),
    ('几种模式', ['several modes']),
    ('此模式', ['this mode']),
    ('该模式', ['that mode', 'this mode']),
    ('”模式', ['" mode', '” mode']),
    ('Gxx 模式', ['gxx mode']),
    ('1/2 模式', ['1/2 mode']),
], key=lambda kv: len(kv[0]), reverse=True)

# 「模式」在这些短语里确实是 Pattern。{T} 由变体决定（主题 / Pattern）。
PATTERN_PHRASES = [
    ('模式编辑器', '{T}编辑器'),
    ('模式单元格', '{T}单元格'),
    ('模式循环', '{T}循环'),
    ('模式命令', '{T}命令'),
    ('模式数据', '{T}数据'),
    ('模式字体', '{T}字体'),
    ('模式大小', '{T}大小'),
    ('模式行', '{T}行'),
    ('模式通道', '{T}通道'),
    ('模式滚动', '{T}滚动'),
    ('模式视图', '{T}视图'),
    ('模式标签', '{T}标签'),
    ('模式编号', '{T}编号'),
    ('模式长度', '{T}长度'),
    ('模式末尾', '{T}末尾'),
    ('模式开头', '{T}开头'),
    ('模式顺序', '{T}顺序'),
    ('上一个模式', '上一个{T}'),
    ('下一个模式', '下一个{T}'),
    ('当前模式', '当前{T}'),
    ('空白模式', '空白{T}'),
    ('新模式', '新{T}'),
    ('每个模式', '每个{T}'),
    ('各模式', '各{T}'),
    ('该模式', '该{T}'),
    ('此模式', '此{T}'),
]

# magic 版里 theme 一律称「外观」，避免与 Pattern=主题 撞名。
THEME_PHRASES = [
    ('深色主题', '深色外观'),
    ('浅色主题', '浅色外观'),
    ('皮肤或主题', '皮肤或外观'),
    ('换肤 / 主题', '换肤 / 外观'),
    ('换肤/主题', '换肤/外观'),
]

CJK = '一-鿿'


def variant_zh(en, zh, variant):
    if variant == 'magic':
        for src, dst in THEME_PHRASES:
            zh = zh.replace(src, dst)
    if 'pattern' not in en.lower():
        return zh
    t = '主题' if variant == 'magic' else 'Pattern'
    enl = en.lower()
    guards = {}
    for i, (p, enps) in enumerate(MODE_GUARDS):
        if p in zh and any(e in enl for e in enps):
            key = '\x00%d\x00' % i
            guards[key] = p
            zh = zh.replace(p, key)
    zh = zh.replace('模式中断', '主题中断' if variant == 'magic' else 'Pattern Break')
    for src, dst in PATTERN_PHRASES:
        zh = zh.replace(src, dst.replace('{T}', t))
    zh = zh.replace('模式', t)
    for key, p in guards.items():
        zh = zh.replace(key, p)
    if variant == 'plain':
        zh = re.sub('(?<=[%s])Pattern' % CJK, ' Pattern', zh)
        zh = re.sub('Pattern(?=[%s])' % CJK, 'Pattern ', zh)
    return zh