# Prepare a PowerShell session for the Windows build: Visual Studio's x64 tools
# and the conda-forge libraries of tools/windows-environment.yml.
#
#   . tools\windows_shell.ps1 CONDA_ENV
#
# Sets $library to the directory of the libraries.
param([Parameter(Mandatory)] [string] $condaEnv)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * `
  -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'
$library = Join-Path $condaEnv 'Library'
$env:PATH = "$library\bin;$env:PATH;$condaEnv"
$env:PKG_CONFIG_PATH = "$library\lib\pkgconfig;$library\share\pkgconfig"
$env:CMAKE_PREFIX_PATH = $library
$env:CC = 'cl'
$env:CXX = 'cl'
