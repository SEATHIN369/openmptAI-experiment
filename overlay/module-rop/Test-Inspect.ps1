# 1E 从真实宿主读取两种编排，对比主窗口数据及原始格子。只读，不依赖主题页可见。
param([string]$Client,[int]$ProcessId,[ValidateSet('Fixture','Grid','Empty','Preview')][string]$Scenario)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\McpProbe.ps1"
$hello=Invoke-McpProbe rop_hello
if ('project.inspect' -notin $hello.methods -or !$hello.readOnly) { throw '1E 只读能力未就绪' }
if ($Scenario -eq 'Empty') {
    $null=Invoke-McpProbe project_inspect @{} -32001
    return
}
$info=Invoke-McpProbe project_inspect
$state=Invoke-McpProbe editor_get
if ($info.pid -ne $ProcessId -or $info.documentId -ne $state.active.documentId -or $info.revision -ne $state.active.revision) { throw '文档快照不符' }
$guard=@{pid=$ProcessId;documentId=$info.documentId;revision=$info.revision}
function Read-View([string]$View,[hashtable]$Options=@{}) {
    return Invoke-McpProbe project_inspect ($guard + @{view=$View} + $Options)
}
if ($Scenario -eq 'Preview') {
    if ((Read-View sequences).total -ne 2 -or !(Read-View plugins).total) { throw '多序列或缺失插件未列出' }
    $plugin=(Read-View plugins).items[0]
    $parameterPage=Read-View pluginParameters @{index=$plugin.index}
    if ($parameterPage.plugin -ne $plugin.index -or $null -eq $parameterPage.missing) { throw '插件参数视图缺失' }
    return
}
if ($info.format -ne 'it' -or $info.patternSlots -ne 4 -or (Read-View limits).channels -lt $info.channels) { throw '格式或主题数异常' }
if ($info.tempoMode -ne 'classic' -or $info.tempoModeRaw -ne 0 -or 'SONG_LINEARSLIDES' -notin $info.songFlags.names) { throw '播放语义字段异常' }
if ($null -eq $info.createdWithVersionRaw -or 'createdWithVersion' -notin $info.PSObject.Properties.Name) { throw '文件创建版本字段异常' }
if ($Scenario -eq 'Fixture') {
    $stats=Read-View stats @{index=0}
    if ($stats.nonEmpty -ne 7 -or $stats.notes -ne 7 -or $stats.rowZeroNonEmpty -ne 7 -or
        (Read-View sample @{index=1}).secondsAtC5 -lt 5 -or (Read-View instruments).total) { throw '未能识别长分轨工程' }
    '1E PASS 7 triggers on first row, long samples'
    return
}
if ($info.instruments -ne 7 -or $info.samples -ne 76 -or $info.channels -ne 19 -or $info.tempo -ne 160) { throw '逐音符版概况错误' }
$notes=0
$cells=0
foreach ($pat in (Read-View patterns).items) {
    if ($null -eq $pat.rowsPerBeat -or $null -eq $pat.rowsPerMeasure -or $null -eq $pat.overrideSignature) { throw '主题拍号字段缺失' }
    $stats=Read-View stats @{index=$pat.index}
    if ($stats.rows -ne $pat.rows -or $null -ne $stats.next) { throw '统计范围异常' }
    $notes+=$stats.notes
    $cells+=$stats.cells
}
if ($notes -ne 571 -or $cells -ne 5282) { throw "主题统计异常 $notes / $cells" }
$a=Read-View channels @{count=16}
$b=Read-View channels @{start=$a.next}
if ($a.items[0].name -ne 'Lead' -or $b.items[2].index -ne 18 -or $null -ne $b.next) { throw '通道目录分页错误' }
$s=Read-View samples @{start=75;count=16}
if ($s.items.Count -ne 1 -or $s.items[0].index -ne 76 -or !$s.items[0].loaded) { throw '末页异常' }
$lead=Read-View cell @{index=0;row=21;channel=0}
$delay=Read-View cell @{index=0;row=20;channel=0}
$map=Read-View map @{index=1;start=71;count=1}
if ($lead.note -ne 72 -or $lead.volume -ne 33 -or $lead.instrument -ne 1 -or $lead.sample -ne $map.items[0][2] -or
    !$lead.pitch -or $delay.delayTicks -ne 3 -or !$delay.effect -or $delay.special -ne 'off') { throw "音符或效果解释异常 $($delay | ConvertTo-Json -Compress)" }
$instrument=Read-View instrument @{index=1}
if ($instrument.name -ne 'Lead' -or $null -eq $instrument.resampling.raw -or $null -eq $instrument.filterMode.name -or
    $null -eq $instrument.pitchToTempoLock.bpm -or $null -eq $instrument.synth.scripts -or
    (Read-View instruments).total -ne 7 -or (Read-View volumeEnv @{index=1}).total -ne 3) { throw '乐器或包络异常' }
$plugins=Read-View plugins
if ($plugins.total) {
    $parameterPage=Read-View pluginParameters @{index=$plugins.items[0].index}
    if ($null -eq $parameterPage.total -or ($parameterPage.total -and $null -eq $parameterPage.items[0].value)) { throw '插件参数视图异常' }
}
foreach ($name in 'pitchEnv','panEnv') { $null=Read-View $name @{index=1} }
$volumeEnv=Read-View volumeEnv @{index=1}
if ($null -eq $volumeEnv.carry -or $null -eq $volumeEnv.filter) { throw '包络语义字段缺失' }
$sequences=Read-View sequences
if ($null -eq $sequences.items[0].restartPos) { throw '序列 restartPos 缺失' }
$channelsPage=Read-View channels @{count=1}
if ($null -eq $channelsPage.items[0].color) { throw '通道颜色字段缺失' }
$playback=Read-View playback
if ($null -eq $playback.sequence) { throw '播放序列字段缺失' }
$macros=Read-View midiMacros
if ($macros.total -le 0 -or $null -eq $macros.items[0].group -or $null -eq $macros.items[0].macro) { throw 'MIDI 宏表读取异常' }
$tunings=Read-View tunings
if ($null -eq $tunings.total -or $null -eq $tunings.items) { throw '调律集合读取异常' }
$timeline=Read-View sequenceTimeline @{index=0}
if ($null -eq $timeline.restartPos -or $null -eq $timeline.items[0].overrideSignature) { throw '序列时间线字段缺失' }
foreach ($name in 'message','plugins','playback','voices') { $null=Read-View $name }
$voices=Read-View voices
if ($null -eq $voices.items[0].active -or $null -eq $voices.items[0].sample -or $null -eq $voices.items[0].frequency -or $null -eq $voices.items[0].position) { throw '声部运行字段缺失' }
$sample=Read-View sample @{index=$lead.sample}
if ($null -eq $sample.rootNote -or $sample.cues.Count -ne 9) { throw '采样根音或 cue 字段缺失' }
$wave=Read-View wave @{index=$lead.sample;count=1}
$pcm=Read-View pcm @{index=$lead.sample;count=256}
$pcmBlock=Read-View pcmBlock @{index=$lead.sample;count=1}
if ($pcmBlock.items[0].frames -gt 512 -or $pcmBlock.items[0].values.Count -ne $pcmBlock.items[0].frames * $pcmBlock.channels) { throw 'PCM 大块读取异常' }
$range=$pcm.items | ForEach-Object { $_[0] } | Measure-Object -Minimum -Maximum
if ($sample.frames -ne $pcm.total -or $sample.channels -ne 1 -or $wave.items[0][0] -ne $range.Minimum -or
    $wave.items[0][1] -ne $range.Maximum -or $range.Maximum -le $range.Minimum) { throw '波形与原始采样不符' }
foreach ($key in 'pid','documentId','revision') {
    $bad=$guard.Clone()
    $bad[$key]++
    $null=Invoke-McpProbe project_inspect $bad -32003
}
foreach ($bad in @(@{view='unknown'},@{view='channels';start=1},@{view='cell';index=0},@{view='samples';count=17},
    @{view='sample';index=0},@{view='pcm';index=77},@{view='patterns';count=0},(@{view='map';index=1;start=128}+$guard),
    @{view='overview';index=1},@{view='cell';index=0;channel=0;row=64},@{view='instrument';index=4294967295})) {
    $null=Invoke-McpProbe project_inspect $bad -32602
}
$end=Invoke-McpProbe editor_get
if ($end.active.modified -or $end.active.revision -ne $info.revision) { throw '只读查询改变了文档' }
"1E PASS $notes notes, $cells cells, sample $($lead.sample), delay $($delay.delayTicks), paging, PCM, revisions, ranges"
