# openmptAI试验

基于 OpenMPT 的 Windows 开源协作项目。宿主通过原生 DLL 和本机命名管道提供 ROP 接口，自动化脚本与 MCP 客户端共用同一套工程校验。中文界面把 Pattern 称为“主题”。

[开发路线图](ROADMAP.md) 记录了如何让协议测试和内置 AI 面板独立于特定客户端运行，以及各阶段的验收标准。

本项目的 ROP 取自 Reform and Opening-up Policy，与 Return-Oriented Programming 无关。

## 开发现状（2027-01-01）

当前进度为 1G-7。已能在授权测试副本上预览修改、提交、回读，再用一次 MCP 调用导出新模块、渲染 WAV 并检查音频。原开发环境于 2026-12-30 通过构建和回归。

2027-01-01 在 Windows 11 x64 上使用固定上游提交完成构建与完整回归。11 个宿主场景、主窗口重连、离线诊断、MIDI 时序、五种音频格式和七通道分轨均通过。测试进程的 PATH 中没有 Codex 和 Qoder，可选客户端检查已跳过。

| 能力 | 当前范围 |
| --- | --- |
| 工程读取 | 顺序、主题、选区、格子、乐器、采样 PCM、插件参数及声部。支持快照和按修订号分页 |
| 编辑 | 普通音符子列、备注、组合计划以及原生撤销和重做。单个音符操作限定同一主题，最多 32 格 |
| 输出 | `edit.export` 将内存版本写到新文件，保留当前路径和修改标志。`edit_export_render_review` 串联导出、WAV 渲染和技术检查 |
| 隔离渲染 | 独立渲染器支持 WAV、FLAC、MP3、Ogg Vorbis 和 Opus。源通道分轨仍在试验，无法复现宿主 VST 处理 |
| 调试与会话 | AI-Debug 提供事件时间线、状态和离线崩溃报告。宿主 AI 面板可连接本地只读会话代理。外部 MCP 暴露 20 项工具，其中 4 项有写入或导出能力 |

尚未实现原位保存、播放控制、完整的乐器与效果列编辑、增建主题及顺序编排。面板尚未内置模型作曲服务。音频检查用于发现削波、静音等技术问题，旋律与编排仍需试听。

## MIDI 曲谱导出

乐器右键菜单的“导出为 MIDI 谱面”按当前顺序表逐项导出，保留重复主题和跨主题延音，跳过 `+++`，遇到 `---` 停止。导出使用当前 BPM 和行时长估算固定网格（480 PPQ），不跟踪速度变化、效果跳转或循环。宿主没有提供可靠的拍号信息，文件省略拍号事件。非 4/4 工程请在记谱软件中核对拍号。

## Windows 本地构建

安装 Git for Windows、Python 3（`python.exe` 加入 PATH）和 Visual Studio 2026 或 Build Tools。在 Visual Studio Installer 中选择“使用 C++ 的桌面开发”，并检查以下组件。

- MSBuild 和 MSVC v145 x64/x86 工具集
- 与所选工具集版本匹配的 x64/x86 MFC
- 对应版本支持 Spectre 缓解的 x64/x86 C++、ATL 和 MFC 库（在“单个组件”中搜索 Spectre）
- Windows SDK 10.0.28000.0

已在 Windows 11 x64 上使用 MSVC 14.51.36231。脚本会查找装有 MFC 的工具集。Python 用于生成中文资源和测试工程，构建无需安装 Python 第三方包、模型客户端、VST 或音色库。

在 PowerShell 中运行以下命令。建议使用较短的本地路径。

```powershell
git clone https://github.com/SEATHIN369/openmptAI-experiment.git
Set-Location openmptAI-experiment
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Build-Local.ps1
```

首次构建从 [OpenMPT 固定提交](https://github.com/OpenMPT/OpenMPT/commit/8ec17a9c2084ac43720fec0f5c973cb7a9ab3b53) 获取上游源码和库，应用定制文件，生成简体中文资源，再编译宿主、原生模组、调试工具、libopenmpt、openmpt123 和独立渲染器。上游项目引用负责构建音频设备库及编解码器。无需运行上游安装包制作脚本。

| 路径 | 用途 |
| --- | --- |
| `overlay/` | 在这里编辑、评审和提交宿主与模组改动。新增文件先用 Git 跟踪 |
| `.build/OpenMPT-src/` | 自动生成的编译工作区。同步会覆盖同名定制文件。自首次记录清单后，移除或改名的定制文件会自动清理，覆盖过的上游文件恢复到固定版本。勿在此维护改动 |
| `.build/OpenMPT-ROP-dev/run/OpenMPT.exe` | 便携开发版入口。ROP 与 AI-Debug 首次安装时默认关闭 |
| `.build/OpenMPT-ROP-dev/` | MCP 客户端、会话代理、渲染器和配套编解码器 |

重复运行同一命令可增量编译，先退出该副本。组装脚本保留已有的便携配置和模组开关。若网络较慢且本地已有包含指定提交的上游 Git 仓库，可以用 `-Upstream ..\OpenMPT-src` 完成首次准备。脚本只读取已提交的上游版本。

```powershell
# 只检查编译环境，不下载源码
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\overlay\module-rop\Build.ps1 -CheckOnly

# 只准备编译工作区
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Build-Local.ps1 -PrepareOnly

# 降低并行编译数量，必要时显式指定已安装的工具集版本
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Build-Local.ps1 -Jobs 2 -Toolset 14.51.36231
```

## 验证与许可

关闭开发副本后，可用以下命令验证空窗口启动、模组加载、只读请求、时间线与退出监测。它会临时启用开发副本的两个调试模组，无需私人测试工程。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\.build\OpenMPT-src\module-rop\Test-Instance.ps1 -Mode Empty
```

协议回归直接使用本地标准输入输出和命名管道。默认不检查 Codex 或 Qoder，也无需模型账号和密钥。首次运行会用 [Python 标准库生成测试工程](overlay/module-rop/New-TestFixtures.py)，只补缺，保留已有的同名文件。

```powershell
# 运行协议、编辑、重连和诊断回归
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\overlay\module-rop\Test-All.ps1

# 在已组装的开发副本上重建并运行完整回归，分轨检查需要 ffprobe.exe
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\.build\OpenMPT-src\module-rop\Build-Test.ps1
```

更多细节见[开发说明](overlay/module-rop/DEVELOPMENT.md)。仓库不包含作品、私人图片、音源、插件或个人配置。上游代码遵循 [LICENSE](LICENSE)。第三方库的许可见固定版本源码，分发二进制前请逐项核对。
