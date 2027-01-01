# 只补齐缺失的测试工程。已有文件由调用方的内容断言检查，绝不覆盖。
param([Parameter(Mandatory=$true)][string]$Directory)
$ErrorActionPreference = 'Stop'
foreach ($name in 'fixture.it','test-grid.it','shared.mptm') {
    if (!(Test-Path -LiteralPath "$Directory\$name" -PathType Leaf)) {
        & python "$PSScriptRoot\New-TestFixtures.py" $Directory | Out-Null
        if ($LASTEXITCODE) { throw '生成测试工程失败，请检查 Python 3 和开发目录写入权限。' }
        break
    }
}
