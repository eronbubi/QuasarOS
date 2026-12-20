# QuasarOS: sets up Quasar Intelligence. QuasarOS runs this script hidden when the user clicks
# "Set up" on the first start (or in Settings) and shows the progress it writes to -Status.
#
#   -Part ollama   installs Ollama (per user, no dialogs) if it is missing and waits until it answers
#   -Part voice    a Python environment with PyTorch and qwen-tts in -EnvDir (Python itself comes
#                  from uv, nothing has to be installed before), then downloads the voice model
#
# Status file: one line "<percent>|<text>"; percent -1 means failed, 100 means done.
param(
    [ValidateSet('ollama', 'voice')][string]$Part = 'voice',
    [string]$EnvDir = (Join-Path $env:LOCALAPPDATA 'QuasarOS\voice-env'),
    [string]$TtsModel = 'Qwen/Qwen3-TTS-12Hz-0.6B-CustomVoice',
    [ValidateSet('cu128', 'cpu')][string]$Torch = 'cu128',
    [string]$Status = (Join-Path $env:TEMP 'quasaros-ai-setup.txt'),
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is many times faster without it
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

function Report([int]$pct, [string]$text) {
    Set-Content -Path $Status -Value "$pct|$text" -Encoding utf8
}
function Run([string]$exe, [string[]]$arguments) {
    if ($DryRun) { "DRY: $exe $($arguments -join ' ')"; return }
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$([IO.Path]::GetFileName($exe)) failed ($LASTEXITCODE)" }
}
function OllamaUp {
    try { Invoke-RestMethod 'http://127.0.0.1:11434/api/version' -TimeoutSec 2 | Out-Null; return $true } catch { return $false }
}

try {
    if ($Part -eq 'ollama') {
        if (OllamaUp) { Report 100 'Ollama is running'; exit 0 }
        $dir = Join-Path $env:LOCALAPPDATA 'Programs\Ollama'
        if (-not (Test-Path (Join-Path $dir 'ollama.exe'))) {
            Report 5 'Downloading Ollama'
            $setup = Join-Path $env:TEMP 'OllamaSetup.exe'
            if (-not $DryRun) { Invoke-WebRequest 'https://ollama.com/download/OllamaSetup.exe' -OutFile $setup -UseBasicParsing }
            Report 50 'Installing Ollama'
            if (-not $DryRun) {
                $p = Start-Process -FilePath $setup -ArgumentList '/VERYSILENT', '/NORESTART', '/SUPPRESSMSGBOXES' -PassThru -Wait
                if ($p.ExitCode -ne 0) { throw "Ollama setup failed ($($p.ExitCode))" }
                Remove-Item $setup -ErrorAction SilentlyContinue
            }
        }
        Report 85 'Starting Ollama'
        if (-not $DryRun) {
            $app = Join-Path $dir 'ollama app.exe'
            if (-not (OllamaUp) -and (Test-Path $app)) { Start-Process -FilePath $app }
            $t0 = Get-Date
            while (-not (OllamaUp)) {
                if (((Get-Date) - $t0).TotalSeconds -gt 90) { throw 'Ollama does not answer' }
                Start-Sleep -Seconds 2
            }
        }
        Report 100 'Ollama is running'
        exit 0
    }

    # ---- voice ----
    $tools = Join-Path (Split-Path -Parent $EnvDir) 'tools'
    New-Item -ItemType Directory -Force -Path $tools | Out-Null
    $uv = Join-Path $tools 'uv.exe'
    if (-not (Test-Path $uv)) {
        Report 3 'Downloading uv'
        $zip = Join-Path $env:TEMP 'quasaros-uv.zip'
        if (-not $DryRun) {
            Invoke-WebRequest 'https://github.com/astral-sh/uv/releases/latest/download/uv-x86_64-pc-windows-msvc.zip' -OutFile $zip -UseBasicParsing
            $tmp = Join-Path $env:TEMP 'quasaros-uv'
            Expand-Archive -Path $zip -DestinationPath $tmp -Force
            Copy-Item (Get-ChildItem $tmp -Recurse -Filter 'uv.exe' | Select-Object -First 1).FullName $uv -Force
            Remove-Item $zip, $tmp -Recurse -ErrorAction SilentlyContinue
        }
    }
    $env:UV_PYTHON_INSTALL_DIR = Join-Path $tools 'python'
    $env:UV_CACHE_DIR = Join-Path $tools 'uv-cache'
    $py = Join-Path $EnvDir 'Scripts\python.exe'
    if (-not (Test-Path $py)) {
        Report 8 'Getting Python'
        Run $uv @('venv', '--python', '3.12', $EnvDir)
    }
    Report 15 'Installing PyTorch (large download)'
    Run $uv @('pip', 'install', '--python', $py, 'torch', 'torchaudio', '--index-url', "https://download.pytorch.org/whl/$Torch")
    Report 65 'Installing qwen-tts'
    Run $uv @('pip', 'install', '--python', $py, 'qwen-tts', 'soundfile')
    Report 75 "Downloading the voice model ($TtsModel)"
    Run $py @('-c', "from huggingface_hub import snapshot_download; snapshot_download('$TtsModel')")
    Report 97 'Checking the voice'
    Run $py @('-c', 'import torch, qwen_tts, soundfile; print(torch.cuda.is_available())')
    Remove-Item (Join-Path $tools 'uv-cache') -Recurse -ErrorAction SilentlyContinue   # several GB of wheels
    Report 100 'Voice ready'
    exit 0
} catch {
    Report -1 $_.Exception.Message
    exit 1
}
