<#
.SYNOPSIS
    一键生成/修复 STM32 Keil 项目的 VS Code clangd 代码跳转配置 (PowerShell 入口)
.DESCRIPTION
    调用同目录下的 generate_navigation.py 解析 Keil .uvprojx 并生成本地
    compile_commands.json、.clangd 与 .vscode/settings.json（支持安全回滚）。
.PARAMETER Root
    项目根目录路径（默认由脚本位置自动推导）
.PARAMETER Uvprojx
    指定 Keil .uvprojx 工程文件路径
.PARAMETER Target
    指定 Keil Target 名称
.PARAMETER Compiler
    指定 arm-none-eabi-gcc 路径（默认从 PATH 自动探测）
.PARAMETER DryRun
    仅预览变更，不写入磁盘
.PARAMETER Restore
    从备份安全恢复配置并移除新生成文件
.PARAMETER Force
    配合 -Restore 使用，强制覆盖后续手动编辑过的文件
#>

param(
    [string]$Root,
    [string]$Uvprojx,
    [string]$Target,
    [string]$Compiler,
    [string]$KeilRoot,
    [switch]$DryRun,
    [switch]$Restore,
    [switch]$Force
)

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$PythonScript = Join-Path $ScriptDir "generate_navigation.py"

$ArgsList = @()
if ($Root) { $ArgsList += @("--root", $Root) }
if ($Uvprojx) { $ArgsList += @("--uvprojx", $Uvprojx) }
if ($Target) { $ArgsList += @("--target", $Target) }
if ($Compiler) { $ArgsList += @("--compiler", $Compiler) }
if ($KeilRoot) { $ArgsList += @("--keil-root", $KeilRoot) }
if ($DryRun) { $ArgsList += "--dry-run" }
if ($Restore) { $ArgsList += "--restore" }
if ($Force) { $ArgsList += "--force" }

python $PythonScript @ArgsList
exit $LASTEXITCODE
