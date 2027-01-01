# 本地调试与测试

仓库根目录的 `Build-Local.ps1` 会在 `.build/OpenMPT-ROP-dev` 组装便携副本，首次生成的配置关闭单实例和更新检查。以下是目录布局和手动部署方式。调试时请使用专用副本和适合分享的工程。

1. 将宿主放在 `run/OpenMPT.exe`，创建 `run/OpenMPT.portable`，关闭单实例模式。中文资源 DLL 与宿主同目录。
2. 把 `module-rop/mod.ini` 和 `RopServer.dll` 放到 `run/Mod/rop/`。将 `module-rop/debug/mod.ini`、`AI-Debug.dll` 和 `RopWatch.exe` 放到 `run/Mod/ai-debug/`。需要启用时在开发副本的对应清单设置 `Enabled=1`。
3. 将 `RopClient.exe`、`RopSession.exe` 和 `RopRender.exe` 放在开发目录根部。渲染测试还需要同目录的 `openmpt123.exe`、`openmpt-mpg123.dll` 和 `openmpt-lame.dll`。
4. 启动开发宿主，使用 `RopClient.exe mcp <PID>` 作为本地 MCP 标准输入输出入口。先以 `rop_hello` 核对进程，再用 `editor_get` 获取文档身份。主窗口离线诊断使用 `mcp-dev <宿主绝对路径>`。外部客户端可能把工具返回值发给模型服务。
5. 默认只读。写入实验使用 `Start-WriteSandbox.ps1` 复制开发目录中的 `test-grid.it`，仅授权新进程内的临时副本。提交前核对 `edit_preview` 的差异、共享主题引用及修订号。预览有效期 120 秒，限用一次。导出必须使用新路径。

## 复现回归

先运行仓库根目录的 `Build-Local.ps1`，再关闭开发副本。从仓库执行 `overlay/module-rop/Test-All.ps1` 即可启动独立的测试进程。脚本临时启用所需模组，结束后恢复清单，核对工程和构建产物的哈希。报告和日志位于 `.build/OpenMPT-ROP-dev/回归报告.txt` 和 `automation.log`，每次运行另存到 `History`。

- `Test-Instance.ps1 -Mode Fixture` 通过标准输入输出初始化 MCP、枚举和调用工具，并与只读会话代理核对同一宿主、文档及修订号。`Test-Main.ps1` 在隔离目录重启宿主两次，检查断线和离线时间线。
- 默认跳过外部客户端。如需检查已安装的客户端，可运行 `Test-All.ps1 -CheckClients` 或 `Test-Instance.ps1 -Mode Fixture -CheckClients`。报告中的 `Client Codex` 和 `Client Qoder` 各自标记 `PASS`、`FAIL` 或 `SKIP`。未安装的客户端显示为 `SKIP`。
- 从同步后的源码树运行 `.build/OpenMPT-src/module-rop/Build-Test.ps1` 会先构建并更新便携副本，再验证渲染、分轨、模组、MIDI 时序和协议。将 FFmpeg 的 `ffprobe.exe` 放入 PATH 以核验分轨，同时装有 `ffmpeg.exe` 时还会独立解码批量导出结果。

## 测试工程

`New-TestFixtures.py` 只使用标准库，以整数三角波和固定格子生成以下数据并校验 SHA256。依赖工程的测试自动补缺。也可以执行 `python .\overlay\module-rop\New-TestFixtures.py .\.build\OpenMPT-ROP-dev`。生成器以排他方式新建文件，跳过已有同名文件。如果自备工程不满足固定断言，请另存备份后使用空的测试目录。

| 文件 | 覆盖内容 |
| --- | --- |
| `fixture.it` | 7 通道、4 个主题、28 个长采样、多行备注。Edit 和 Write 使用临时副本构造重复引用，验证共享授权、逐格回读和撤销 |
| `test-grid.it` | 19 通道、7 件乐器、76 个采样、571 个普通音符，以及延迟效果、包络与 PCM 分页 |
| `shared.mptm` | IT 只有一张顺序表，因此另用 MPTM 验证主题 0 同时出现在序列 0 的位置 0 和序列 1 的位置 1 |

`Preview` 场景还使用固定上游源码自带的 `test/test.mptm` 副本，单独验证插件控制格和缺失资源提示。无需提供个人作品或配置。
