@echo off
setlocal

cd /d "%~dp0"

set VARIANT=%1
if "%VARIANT%"=="" set VARIANT=magic

python "..\..\..\mptrack\res\make_zh_rc.py" --variant=%VARIANT% || goto err

set MSBUILD=
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do set MSBUILD=%%i
if "%MSBUILD%"=="" (
	echo MSBuild not found.
	goto err
)

"%MSBUILD%" OpenMPT-Language-zh-CN.vcxproj -t:Rebuild -m:1 -nologo -v:minimal -p:Configuration=Release -p:Platform=x64 -p:MptVariant=%VARIANT% || goto err

echo Language DLL built successfully [%VARIANT%].
goto end

:err
echo Build failed.
exit /b 1

:end
endlocal
