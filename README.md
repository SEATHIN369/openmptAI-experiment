# openmptAI试验

基于 OpenMPT 的 Windows 私有协作项目。宿主通过原生 DLL 和本机命名管道提供 ROP 接口，自动化脚本与 MCP 客户端共用同一套工程校验。中文界面把 Pattern 称为“主题”。

## 开发现状（2027-01-01）

当前进度为 1G-7。已能在授权测试副本上预览修改、提交、回读，再用一次 MCP 调用导出新模块、渲染 WAV 并检查音频。原开发环境于 2026-12-30 通过构建和回归。完整回归依赖单独准备的运行环境与固定测试工程。

| 能力 | 当前范围 |
| --- | --- |
| 工程读取 | 顺序、主题、选区、格子、乐器、采样 PCM、插件参数及声部。支持快照和按修订号分页 |
| 编辑 | 普通音符子列、备注、组合计划以及原生撤销和重做。单个音符操作限定同一主题，最多 32 格 |
| 输出 | `edit.export` 将内存版本写到新文件，保留当前路径和修改标志。`edit_export_render_review` 串联导出、WAV 渲染和技术检查 |
| 隔离渲染 | 独立渲染器支持 WAV、FLAC、MP3、Ogg Vorbis 和 Opus。源通道分轨仍在试验，无法复现宿主 VST 处理 |
| 调试与会话 | AI-Debug 提供事件时间线、状态和离线崩溃报告。宿主 AI 面板可连接本地只读会话代理。外部 MCP 暴露 20 项工具，其中 4 项有写入或导出能力 |

尚未实现原位保存、播放控制、完整的乐器与效果列编辑、增建主题及顺序编排。面板尚未内置模型作曲服务。音频检查用于发现削波、静音等技术问题，旋律与编排仍需试听。

## 还原和构建

本仓库只维护定制文件。`overlay/` 按上游目录排列，包含宿主改动、简体中文资源源文件、ROP、跨实例拖放、主题拖放、收藏夹、乐谱导出及相关构建测试脚本。上游基线为 [OpenMPT 8ec17a9c](https://github.com/OpenMPT/OpenMPT/commit/8ec17a9c2084ac43720fec0f5c973cb7a9ab3b53)。上游代码遵循 [LICENSE](LICENSE)，第三方依赖各自的许可见上游源码。音色库、插件、作品和运行包均需自行准备。

在 Windows 11 的新工作目录中使用 PowerShell。下面的复制操作只用于刚检出的干净源码树。日常修改应同步回本仓库对应的 `overlay/` 文件后再提交。

```powershell
git clone https://github.com/SEATHIN369/openmptAI-experiment.git
git clone --no-checkout https://github.com/OpenMPT/OpenMPT.git OpenMPT-src
if ($LASTEXITCODE) { throw '上游克隆失败，请使用空目录' }
git -C OpenMPT-src checkout --detach 8ec17a9c2084ac43720fec0f5c973cb7a9ab3b53
if ($LASTEXITCODE) { throw '无法检出指定版本' }
Copy-Item -Path .\openmptAI-experiment\overlay\* -Destination .\OpenMPT-src -Recurse -Force -ErrorAction Stop
Set-Location .\OpenMPT-src
python .\mptrack\res\make_zh_rc.py --variant=magic
if ($LASTEXITCODE) { throw '资源生成失败' }
```

使用 VS 2026、MSVC v145、MFC、Windows SDK 10.0.28000.0 和 Python 3。Python 仅用于生成中文资源。下列命令中第一项适合独立验证客户端，完整构建还需要先编译宿主的上游依赖。

```powershell
$ms = 'C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe'
$opts = @('/p:Configuration=Release','/p:Platform=x64','/p:VCToolsVersion=14.51.36231')
& $ms .\module-rop\RopClient.vcxproj @opts
if ($LASTEXITCODE) { throw '客户端构建失败' }
$env:_CL_ = '/std:c++23preview /MP5'
& $ms .\build\vs2026win11\OpenMPT.vcxproj @opts /p:MptVariant=magic /p:MptVariantSuffix=-rop /m:2
if ($LASTEXITCODE) { throw '宿主及依赖构建失败' }
.\module-rop\Build.ps1 -MSBuild $ms -Toolset 14.51.36231
```

在单独的开发终端执行，按本机安装位置和工具集版本调整参数。构建输出位于各模块的 `out/x64/Release` 和宿主的 `bin/release/vs2026-win11-static/amd64-rop`。启动、授权及回归前提见 [开发说明](overlay/module-rop/DEVELOPMENT.md)。
