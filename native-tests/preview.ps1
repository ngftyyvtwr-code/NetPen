param([string]$Exe=(Join-Path $PSScriptRoot '..\bin\NetPenApp.exe'), [ValidateSet(96,120,144,192)][int]$Dpi=96)
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
$Exe=(Resolve-Path -LiteralPath $Exe).Path
if(![Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($Exe)).Contains("NetPenPreviewWindow")) {throw 'Preview mode missing'}
Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public class ViewTest {
    [DllImport("user32.dll")]public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll",CharSet=CharSet.Unicode)]public static extern IntPtr FindWindowEx(IntPtr parent,IntPtr next,string cls,string title);
    [DllImport("user32.dll")]public static extern int GetWindowThreadProcessId(IntPtr hwnd,out int id);
    [DllImport("user32.dll")]public static extern IntPtr GetDlgItem(IntPtr hwnd,int id);
    [DllImport("user32.dll")]public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")]public static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll")]public static extern bool SetWindowPos(IntPtr hwnd,IntPtr z,int x,int y,int w,int h,int flags);
    [DllImport("user32.dll")]public static extern bool PrintWindow(IntPtr hwnd,IntPtr dc,int flags);
    [DllImport("user32.dll")]public static extern bool GetWindowRect(IntPtr hwnd,[Out] int[] rect);
    [DllImport("user32.dll")]public static extern bool ClientToScreen(IntPtr hwnd,[In,Out] int[] point);
    [DllImport("user32.dll")]public static extern bool GetClientRect(IntPtr hwnd,[Out] int[] rect);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)]public static extern IntPtr SendMessage(IntPtr hwnd,int msg,IntPtr w,IntPtr l);
    [DllImport("user32.dll")]public static extern bool PostMessage(IntPtr hwnd,int msg,IntPtr w,IntPtr l);
    [DllImport("user32.dll",CharSet=CharSet.Unicode,EntryPoint="SendMessageW")]public static extern IntPtr SetValue(IntPtr hwnd,int msg,IntPtr w,string l);
    [DllImport("user32.dll",CharSet=CharSet.Unicode,EntryPoint="SendMessageW")]public static extern IntPtr GetValue(IntPtr hwnd,int msg,int w,StringBuilder l);
    public static string Read(IntPtr h){var b=new StringBuilder(4096);GetValue(h,13,4096,b);return b.ToString();}
    public static IntPtr Find(int pid,string cls) {
        IntPtr p=IntPtr.Zero;
        while((p=FindWindowEx(IntPtr.Zero,p,cls,null))!=IntPtr.Zero){
            int id;GetWindowThreadProcessId(p,out id);if(id==pid)return p;
        }
        return IntPtr.Zero;
    }
}
"@
[void][ViewTest]::SetProcessDPIAware()
$proc=Start-Process -PassThru -FilePath $Exe -ArgumentList @('--preview','--preview-dpi',"$Dpi") -WindowStyle Hidden
function Test-Ui($expr,$reason){if(!$expr){throw $reason};Write-Output "PASS $reason"}
function Get-Ui([int]$Id){[ViewTest]::GetDlgItem($window,$Id)}
function Invoke-Ui([int]$Id){[void][ViewTest]::SendMessage((Get-Ui $Id),245,0,0);Start-Sleep -Milliseconds 150}
function Invoke-PreviewRefresh {
    [void][ViewTest]::SendMessage($window,275,1,0)
    Start-Sleep -Milliseconds 220
    Test-Ui (![ViewTest]::IsWindowVisible((Get-Ui 110))) 'Refreshing cannot expose the process list over another view'
}
function Save-Ui([string]$File){
    $rect=[int[]]::new(4);[void][ViewTest]::GetClientRect($window,$rect)
    $image=[Drawing.Bitmap]::new($rect[2],$rect[3]);$dc=[Drawing.Graphics]::FromImage($image)
    $hdc=$dc.GetHdc();$ok=[ViewTest]::PrintWindow($window,$hdc,3);$dc.ReleaseHdc($hdc)
    if(!$ok){throw 'PrintWindow failed'}
    $suffix=if($Dpi -eq 96){''}else{"-$Dpi"}
    $image.Save((Join-Path $PSScriptRoot ($File+$suffix+'.png')),[Drawing.Imaging.ImageFormat]::Png)
    if($File -eq 'example' -and $rect[2] -eq 1234){
        $panel=$image.Clone([Drawing.Rectangle]::new(14,172,402,604),[Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $panel.Save((Join-Path $PSScriptRoot 'example-panel.png'),[Drawing.Imaging.ImageFormat]::Png)
        $panel.Dispose()
    }
    $dc.Dispose();$image.Dispose()
}
function Get-PreviewDialog {
    for($j=0;$j -lt 50;$j++){
        Start-Sleep -Milliseconds 55
        $d=[ViewTest]::Find($proc.Id,'#32770')
        if($d -ne 0){return $d}
    }
    throw 'Dialog did not open'
}
function Save-SampleRules {
    [void][ViewTest]::PostMessage($window,273,114,0)
    $d=Get-PreviewDialog
    if([ViewTest]::Read([ViewTest]::GetDlgItem($d,65535)) -notmatch '未写入磁盘'){throw 'Sample rule save failed'}
    [void][ViewTest]::PostMessage($d,273,1,0)
    Start-Sleep -Milliseconds 200
}
try{
    for($i=0;$i -lt 100;$i++){
        $window=[ViewTest]::Find($proc.Id,'NetPenPreviewWindow')
        if($window -ne 0 -or $proc.HasExited){break}
        Start-Sleep -Milliseconds 80
    }
    Test-Ui ($window -ne 0) 'Dedicated preview window'
    [void][ViewTest]::SetWindowPos($window,0,-24000,-22000,[int](1250*$Dpi/96),[int](858*$Dpi/96),84)
    Start-Sleep -Milliseconds 450
    Test-Ui (![ViewTest]::IsWindowVisible((Get-Ui 109))) 'Text editor is hidden initially'
    Test-Ui ([ViewTest]::IsWindowVisible((Get-Ui 321)) -and [ViewTest]::IsWindowVisible((Get-Ui 322))) 'Both visual groups are visible'
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 321),395,0,0).ToInt32() -eq 5) 'Five proxy rows'
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 322),395,0,0).ToInt32() -eq 6) 'Six block rows'
    $initial=[ViewTest]::Read((Get-Ui 109))
    Test-Ui ($initial.Contains('@default allow') -and $initial.Contains('@domain browser.exe *.example.org deny')) 'Domain directives preserved outside the two application groups' 
    Invoke-Ui 320
    Test-Ui ([ViewTest]::IsWindowVisible((Get-Ui 109))) 'Text view opens'
    Save-Ui raw
    Invoke-Ui 320
    Test-Ui ([ViewTest]::Read((Get-Ui 109)) -ceq $initial) 'Text roundtrip preserves original order and direct rule'
    if ($env:NETPEN_PREVIEW_FIXTURE) {
        Invoke-Ui 320
        $fixture=[IO.File]::ReadAllText($env:NETPEN_PREVIEW_FIXTURE).Replace("`r`n","`n").Replace("`n","`r`n")
        [void][ViewTest]::SetValue((Get-Ui 109),12,0,$fixture)
        Invoke-Ui 320
        Save-SampleRules
        Save-Ui example
        Invoke-Ui 320
        [void][ViewTest]::SetValue((Get-Ui 109),12,0,$initial)
        Invoke-Ui 320
        Save-SampleRules
    }
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 110),4100,0,0).ToInt32() -eq 10) 'Nine sample processes plus total'
    Save-Ui desktop
    [void][ViewTest]::SendMessage((Get-Ui 321),390,0,0)
    [void][ViewTest]::PostMessage((Get-Ui 321),256,113,1)
    $dialog=Get-PreviewDialog
    $portEdit=[ViewTest]::GetDlgItem($dialog,504)
    Test-Ui ([ViewTest]::Read($portEdit) -eq '1080') 'Port dialog prefills the current value'
    [void][ViewTest]::SetValue($portEdit,12,0,'65536')
    [void][ViewTest]::SendMessage($dialog,273,1,0)
    Test-Ui ([ViewTest]::Find($proc.Id,'#32770') -eq $dialog) 'Port dialog rejects overflow'
    [void][ViewTest]::SetValue($portEdit,12,0,'8118')
    [void][ViewTest]::PostMessage($dialog,273,1,0)
    Start-Sleep -Milliseconds 220
    $portChanged=[ViewTest]::Read((Get-Ui 109))
    Test-Ui ($portChanged -ceq $initial.Replace('browser.exe proxy 1080','browser.exe proxy 8118')) 'Change port on one row without affecting other ports'
    [void][ViewTest]::SendMessage((Get-Ui 109),199,0,0)
    Test-Ui ([ViewTest]::Read((Get-Ui 109)) -ceq $initial) 'Undo port edit'
    [void][ViewTest]::SetValue((Get-Ui 311),12,0,' SYNC ')
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 110),4100,0,0).ToInt32() -eq 2) 'Process filter and subtotal'
    [void][ViewTest]::SendMessage($window,275,1,0)
    Start-Sleep -Milliseconds 220
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 110),4100,0,0).ToInt32() -eq 2) 'Process filter survives a statistics refresh'
    Save-Ui filter
    [void][ViewTest]::SetValue((Get-Ui 311),12,0,'nothing-found')
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 110),4100,0,0).ToInt32() -eq 0) 'Empty filter result does not show stale totals'
    [void][ViewTest]::SetValue((Get-Ui 311),12,0,'')
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 110),4100,0,0).ToInt32() -eq 10) 'Clearing filter restores the list'
    Invoke-Ui 302
    Test-Ui (([ViewTest]::IsWindowVisible((Get-Ui 105))) -and ![ViewTest]::IsWindowEnabled((Get-Ui 105))) 'Install disabled in preview'
    Test-Ui (![ViewTest]::IsWindowVisible((Get-Ui 109))) 'Editor hidden on settings page'
    Test-Ui (![ViewTest]::IsWindowVisible((Get-Ui 321)) -and ![ViewTest]::IsWindowVisible((Get-Ui 322))) 'Both groups hidden on settings page' 
    Invoke-PreviewRefresh
    Test-Ui ((![ViewTest]::IsWindowEnabled((Get-Ui 131))) -and (![ViewTest]::IsWindowEnabled((Get-Ui 132)))) 'Preview cannot change login or extension registration'
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 132),240,0,0).ToInt32() -eq 0) 'Extension checkbox off in preview'
    Save-Ui services
    Invoke-Ui 303
    Test-Ui ([ViewTest]::IsWindowVisible((Get-Ui 111))) 'Log page'
    Invoke-PreviewRefresh
    Save-Ui log
    $pauseText=[ViewTest]::Read((Get-Ui 309))
    Invoke-Ui 309
    Test-Ui ([ViewTest]::Read((Get-Ui 309)) -ne $pauseText) 'Pause log updates'
    Invoke-Ui 309
    Test-Ui ([ViewTest]::Read((Get-Ui 309)) -eq $pauseText) 'Resume log updates'
    Invoke-Ui 301
    Invoke-Ui 323
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 129),4100,0,0).ToInt32() -eq 3) 'App picker populates'
    Invoke-PreviewRefresh
    [void][ViewTest]::SetValue((Get-Ui 127),12,0,'sync')
    Invoke-Ui 128
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 129),4100,0,0).ToInt32() -eq 1) 'App picker filters'
    Save-Ui search
    Invoke-Ui 307
    [void][ViewTest]::SetWindowPos($window,0,-24000,-22000,[int](922*$Dpi/96),[int](644*$Dpi/96),84);Start-Sleep -Milliseconds 200
    Save-Ui compact
    Invoke-Ui 302
    $bounds=[int[]]::new(4)
    $origin=[int[]]::new(2)
    $lastRow=[int[]]::new(4)
    [void][ViewTest]::GetClientRect($window,$bounds)
    [void][ViewTest]::ClientToScreen($window,$origin)
    [void][ViewTest]::GetWindowRect((Get-Ui 132),$lastRow)
    Test-Ui ($lastRow[3]-$origin[1] -le $bounds[3]-[int](48*$Dpi/96)) 'Compact settings row clears the bottom status bar'
    Save-Ui compact-settings
    Invoke-Ui 301
    Invoke-Ui 324
    [void][ViewTest]::SendMessage((Get-Ui 129),256,36,1)
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 129),4108,-1,2).ToInt32() -eq 0) 'Keyboard selects the filtered app'
    [void][ViewTest]::PostMessage((Get-Ui 129),256,13,1)
    for($j=0;$j -lt 40;$j++){Start-Sleep -Milliseconds 60;$dlg=[ViewTest]::Find($proc.Id,'#32770');if($dlg -ne 0){break}}
    Test-Ui ($dlg -ne 0) 'Keyboard confirmation opens rule feedback'
    [void][ViewTest]::PostMessage($dlg,273,1,0)
    Start-Sleep -Milliseconds 180
    $updated=[ViewTest]::Read((Get-Ui 109))
    Test-Ui ($updated.Contains('sync.exe block') -and !$updated.Contains('sync.exe proxy') -and $updated.Contains('browser.exe" direct')) 'Switching app policy preserves other rules'
    Invoke-Ui 307
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 321),395,0,0).ToInt32() -eq 4) 'Row removed from proxy group'
    Test-Ui ([ViewTest]::SendMessage((Get-Ui 322),395,0,0).ToInt32() -eq 7) 'Row moved to blocked group'
    Invoke-Ui 320
    foreach ($sample in @('abc.exe proxy 0','abc.exe proxy 1080')) {
        [void][ViewTest]::SetValue((Get-Ui 109),12,0,$sample)
        [void][ViewTest]::PostMessage($window,273,114,0)
        for($j=0;$j -lt 30;$j++){Start-Sleep -Milliseconds 60;$dlg=[ViewTest]::Find($proc.Id,'#32770');if($dlg -ne 0){break}}
        Test-Ui ($dlg -ne 0) "Dialog for $sample"
        $feedback=[ViewTest]::Read([ViewTest]::GetDlgItem($dlg,65535))
        Write-Output $feedback
        if($sample.EndsWith(' 0')){Test-Ui ($feedback -match '1 .*proxy') 'First invalid physical line reported'}
        else{Test-Ui ($feedback -match '未写入磁盘') 'Valid preview change stays in memory'}
        [void][ViewTest]::PostMessage($dlg,273,1,0)
        Start-Sleep -Milliseconds 170
    }
    [void][ViewTest]::PostMessage($window,16,0,0)
    Test-Ui ($proc.WaitForExit(1500) -and $proc.ExitCode -eq 0) 'Clean shutdown'
}finally{if(!$proc.HasExited){$proc.Kill();$proc.WaitForExit()};$proc.Dispose()}
