# The setup window: pick your disc, install the build tools, build, play.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationFramework, System.Windows.Forms

$Root = $PSScriptRoot
$Log = Join-Path $Root 'setup.log'
$Exe = Join-Path $Root 'play\RadiantDawn.exe'
$script:build = $null
$script:install = $null

[xml]$xaml = @"
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        Title="Radiant Dawn PC Setup" Width="640" SizeToContent="Height" ResizeMode="CanMinimize"
        WindowStartupLocation="CenterScreen" FontSize="14">
  <StackPanel Margin="20">
    <TextBlock FontWeight="Bold" Text="1. Your disc file (USA version: .iso, .wbfs, .rvz or .ciso)"/>
    <DockPanel Margin="0,6,0,16">
      <Button x:Name="Browse" DockPanel.Dock="Right" Content="Browse..." Padding="14,4" Margin="8,0,0,0"/>
      <TextBox x:Name="Disc" Padding="4"/>
    </DockPanel>
    <TextBlock FontWeight="Bold" Text="2. Build tools"/>
    <DockPanel Margin="0,6,0,16">
      <Button x:Name="Install" DockPanel.Dock="Right" Content="Install" Padding="14,4" Margin="8,0,0,0"/>
      <TextBlock x:Name="Tools" VerticalAlignment="Center" TextWrapping="Wrap"/>
    </DockPanel>
    <TextBlock FontWeight="Bold" Text="3. Build the game"/>
    <Button x:Name="Build" Content="Build" HorizontalAlignment="Left" Padding="24,4" Margin="0,6,0,6"/>
    <ProgressBar x:Name="Bar" Height="14" Maximum="9"/>
    <DockPanel Margin="0,4,0,16">
      <Button x:Name="ShowLog" DockPanel.Dock="Right" Content="Show log" Padding="8,2" Margin="8,0,0,0"/>
      <TextBlock x:Name="Status" VerticalAlignment="Center" TextWrapping="Wrap" Text="Not started."/>
    </DockPanel>
    <TextBlock FontWeight="Bold" Text="4. Options"/>
    <CheckBox x:Name="Shortcut" Content="Make a desktop shortcut" IsChecked="True" Margin="0,6,0,0"/>
    <CheckBox x:Name="Fullscreen" Content="Start in fullscreen" IsChecked="True" Margin="0,4,0,12"/>
    <Button x:Name="Play" Content="Play" FontSize="18" Padding="0,8" IsEnabled="False"/>
    <TextBlock Margin="0,14,0,0" FontSize="11" Foreground="Gray" TextWrapping="Wrap"
               Text="Made with NWiiRecomp by Volodymyr Vovchok (BlackLine Interactive), non-commercial use only, and Aurora by Luke Street. No game files are included. Not affiliated with Nintendo or Intelligent Systems."/>
  </StackPanel>
</Window>
"@
$window = [Windows.Markup.XamlReader]::Load((New-Object Xml.XmlNodeReader $xaml))
$ui = @{}
foreach ($n in 'Disc','Browse','Tools','Install','Build','Bar','Status','ShowLog','Shortcut','Fullscreen','Play') { $ui[$n] = $window.FindName($n) }

function Test-Tools {
    $missing = @()
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { $missing += 'Git' }
    if (-not (Get-Command py -ErrorAction SilentlyContinue)) { $missing += 'Python' }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath }
    if (-not $vs) { $missing += 'Visual Studio C++ Build Tools' }
    return $missing
}

function Update-Window {
    $missing = @(Test-Tools)
    $ui.Tools.Text = if ($missing) { "Missing: $($missing -join ', ') (several GB)" } else { 'All installed.' }
    $ui.Install.IsEnabled = [bool]$missing -and -not $script:install
    $ui.Build.IsEnabled = -not $missing -and -not $script:build -and $ui.Disc.Text -ne ''
    $ui.Play.IsEnabled = -not $script:build -and (Test-Path $Exe)
}

$ui.Browse.Add_Click({
    $pick = New-Object System.Windows.Forms.OpenFileDialog
    $pick.Filter = 'Wii disc|*.iso;*.wbfs;*.rvz;*.ciso;*.wia;*.gcz|All files|*.*'
    if ($pick.ShowDialog() -eq 'OK') { $ui.Disc.Text = $pick.FileName }
})
$ui.Disc.Add_TextChanged({ Update-Window })

$ui.Install.Add_Click({
    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
        [Windows.MessageBox]::Show('Windows Package Manager (winget) is missing. Install "App Installer" from the Microsoft Store, then try again.') | Out-Null
        return
    }
    $accept = '--accept-package-agreements --accept-source-agreements'
    $command = "winget install -e --id Git.Git $accept; winget install -e --id Python.Python.3.12 $accept; winget install -e --id Microsoft.VisualStudio.2022.BuildTools $accept --override '--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'"
    $script:install = Start-Process powershell -ArgumentList '-NoProfile', '-Command', "`"$command`"" -PassThru
    Update-Window
})

$ui.Build.Add_Click({
    $disc = $ui.Disc.Text.Trim('"')
    if (-not (Test-Path -LiteralPath $disc -PathType Leaf)) { $ui.Status.Text = 'That disc file was not found.'; return }
    $arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$Root\tools\build.ps1`" -Disc `"$disc`""
    $script:build = Start-Process powershell -ArgumentList $arguments -WindowStyle Hidden -PassThru -RedirectStandardOutput $Log -RedirectStandardError "$Log.err"
    $null = $script:build.Handle   # without this, ExitCode stays empty
    $ui.Bar.Value = 0
    $ui.Status.Text = 'Starting...'
    Update-Window
})

$ui.ShowLog.Add_Click({ if (Test-Path $Log) { Start-Process notepad "`"$Log`"" } })

$ui.Play.Add_Click({
    $settings = Join-Path $Root 'play\por-settings.ini'
    $lines = @(if (Test-Path $settings) { Get-Content $settings | Where-Object { $_ -notmatch '^fullscreen=' } })
    $lines += "fullscreen=$([int][bool]$ui.Fullscreen.IsChecked)"
    Set-Content $settings $lines
    $game = "`"$Root\game`" config.toml"
    if ($ui.Shortcut.IsChecked) {
        $link = (New-Object -ComObject WScript.Shell).CreateShortcut((Join-Path ([Environment]::GetFolderPath('Desktop')) 'Radiant Dawn.lnk'))
        $link.TargetPath = $Exe
        $link.Arguments = $game
        $link.WorkingDirectory = Split-Path $Exe
        $link.Save()
    }
    Start-Process $Exe -ArgumentList $game -WorkingDirectory (Split-Path $Exe)
    $window.Close()
})

$timer = New-Object Windows.Threading.DispatcherTimer
$timer.Interval = [TimeSpan]::FromSeconds(1)
$timer.Add_Tick({
    if ($script:install -and $script:install.HasExited) { $script:install = $null; Update-Window }
    if (-not $script:build) { return }
    $step = Select-String -Path $Log -Pattern '^STEP (\d+)/\d+: (.*)' -ErrorAction SilentlyContinue | Select-Object -Last 1
    if ($step) {
        $ui.Bar.Value = [int]$step.Matches[0].Groups[1].Value - 1
        $ui.Status.Text = $step.Matches[0].Groups[2].Value
    }
    if ($script:build.HasExited) {
        if ($script:build.ExitCode -eq 0) { $ui.Bar.Value = 9; $ui.Status.Text = 'Built. Press Play.' }
        else {
            $problem = Select-String -Path $Log -Pattern '^ERROR: (.*)' | Select-Object -Last 1
            $ui.Status.Text = if ($problem) { 'Failed: ' + $problem.Matches[0].Groups[1].Value } else { 'Failed. See the log.' }
        }
        $script:build = $null
        Update-Window
    }
})
$timer.Start()

$window.Add_Closing({
    if ($script:build -and -not $script:build.HasExited) { & taskkill /t /f /pid $script:build.Id | Out-Null }
})

Update-Window
$window.ShowDialog() | Out-Null
