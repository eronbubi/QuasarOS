# QuasarOS: sets up Quasar Intelligence. QuasarOS runs this script hidden when the user clicks
# "Set up" on the first start (or in Settings) and shows the progress it writes to -Status.
#
#   -Part ollama   installs Ollama (per user, no dialogs) if it is missing and waits until it answers
#   -Part voice    a Python environment with PyTorch and qwen-tts in -EnvDir (Python itself comes
#                  from uv, nothing has to be installed before), then downloads the voice model
#   -Part piper    the fast voice: Piper for Windows (MIT) and a German and an English voice (CC0 and
#                  public domain) in -PiperDir, about 200 MB, runs on the processor
#
# Status file: one line "<percent>|<text>"; percent -1 means failed, 100 means done.
param(
    [ValidateSet('ollama', 'voice', 'piper')][string]$Part = 'voice',
    [string]$EnvDir = (Join-Path $env:LOCALAPPDATA 'QuasarOS\voice-env'),
    [string]$PiperDir = (Join-Path $env:LOCALAPPDATA 'QuasarOS\piper'),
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

    if ($Part -eq 'piper') {
        # Piper 2023.11.14-2 is the last release with a Windows program (later versions are a Python
        # package). Its voices must be of the older format, so the voice files are pinned to one
        # revision of rhasspy/piper-voices.
        $release = 'https://github.com/rhasspy/piper/releases/download/2023.11.14-2/piper_windows_amd64.zip'
        $zipHash = 'F3C58906402B24F3A96D92145F58ACBA6D86C9B5DB896D207F78DC80811EFCEA'
        $voices = 'https://huggingface.co/rhasspy/piper-voices/resolve/c6f97394e50f7b497d4c739188a49a0f1b532767'
        $wanted = @(
            @{ Name = 'de_DE-thorsten-high'; Path = 'de/de_DE/thorsten/high' },     # CC0
            @{ Name = 'en_US-norman-medium'; Path = 'en/en_US/norman/medium' }      # public domain
        )
        New-Item -ItemType Directory -Force -Path (Join-Path $PiperDir 'voices') | Out-Null
        $exe = Join-Path $PiperDir 'piper.exe'
        if (-not (Test-Path $exe)) {
            Report 5 'Downloading Piper'
            $zip = Join-Path $env:TEMP 'quasaros-piper.zip'
            $tmp = Join-Path $env:TEMP 'quasaros-piper'
            if (-not $DryRun) {
                Invoke-WebRequest $release -OutFile $zip -UseBasicParsing
                if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $zipHash) { throw 'Piper download is damaged (checksum)' }
                Expand-Archive -Path $zip -DestinationPath $tmp -Force
                Copy-Item (Join-Path $tmp 'piper\*') $PiperDir -Recurse -Force
                Remove-Item $zip, $tmp -Recurse -ErrorAction SilentlyContinue
            }
        }
        $i = 0
        foreach ($v in $wanted) {
            $i++
            $onnx = Join-Path $PiperDir "voices\$($v.Name).onnx"
            if (Test-Path $onnx) { continue }
            Report (15 + 40 * ($i - 1)) "Downloading the voice $($v.Name)"
            if (-not $DryRun) {
                Invoke-WebRequest "$voices/$($v.Path)/$($v.Name).onnx.json" -OutFile "$onnx.json" -UseBasicParsing
                Invoke-WebRequest "$voices/$($v.Path)/$($v.Name).onnx" -OutFile "$onnx.part" -UseBasicParsing
                Move-Item "$onnx.part" $onnx -Force
            }
        }
        Report 95 'Checking the fast voice'
        if (-not $DryRun) {
            $test = Join-Path $env:TEMP 'quasaros-piper-test.wav'
            $voice = Join-Path $PiperDir "voices\$($wanted[0].Name).onnx"
            'Hallo.' | & $exe -q -m $voice -f $test | Out-Null   # Piper prints the path of the file
            if ($LASTEXITCODE -ne 0 -or -not (Test-Path $test)) { throw "Piper does not speak ($LASTEXITCODE)" }
            Remove-Item $test -ErrorAction SilentlyContinue
        }
        Report 100 'Fast voice ready'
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
