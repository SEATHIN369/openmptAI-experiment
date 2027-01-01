# 本地调试与测试

仓库根目录的 `Build-Local.ps1` 会在 `.build/OpenMPT-ROP-dev` 组装便携副本，首次生成的配置关闭单实例和更新检查。以下是目录布局和手动部署方式。调试时请使用专用副本和适合分享的工程。

1. 将宿主放在 `run/OpenMPT.exe`，创建 `run/OpenMPT.portable`，关闭单实例模式。中文资源 DLL 与宿主同目录。
2. 把 `module-rop/mod.ini` 和 `RopServer.dll` 放到 `run/Mod/rop/`。将 `module-rop/debug/mod.ini`、`AI-Debug.dll` 和 `RopWatch.exe` 放到 `run/Mod/ai-debug/`。需要启用时在开发副本的对应清单设置 `Enabled=1`。
3. 将 `RopClient.exe`、`RopSession.exe` 和 `RopRender.exe` 放在开发目录根部。渲染测试还需要同目录的 `openmpt123.exe`、`openmpt-mpg123.dll` 和 `openmpt-lame.dll`。
4. 启动开发宿主，使用 `RopClient.exe mcp <PID>` 作为本地 MCP 标准输入输出入口。先以 `rop_hello` 核对进程，再用 `editor_get` 获取文档身份。主窗口离线诊断使用 `mcp-dev <宿主绝对路径>`。外部客户端可能把工具返回值发给模型服务。
5. 默认只读。写入实验使用 `Start-WriteSandbox.ps1` 复制开发目录中的 `test-grid.it`，仅授权新进程内的临时副本。提交前核对 `edit_preview` 的差异、共享主题引用及修订号。预览有效期 120 秒，限用一次。导出必须使用新路径。

`Build-Test.ps1` 会替换开发副本的构建产物并启动测试进程。运行前须按脚本中的文件清单准备完整的便携环境、配套模组、固定的 `fixture.it` 与 `test-grid.it`，如需验证特定客户端的配置，再安装对应的 Codex 或 Qoder CLI。测试对工程结构和格子内容有固定断言，任意同名文件无法替代。仓库不分发这些工程或本机配置。
