# QuasarOS voice setup: a Python environment with Qwen3-TTS for the Quasar assistant.
#
# Creates %LOCALAPPDATA%\QuasarOS\voice-env with PyTorch (CUDA 12.8 build, works on NVIDIA GPUs and
# falls back to the CPU) and the qwen-tts package. QuasarOS finds this environment by itself.
# The voice model (about 4 GB) is downloaded from Hugging Face the first time the assistant speaks.
#
# Run in PowerShell:  powershell -ExecutionPolicy Bypass -File setup-voice.ps1
# Needs Python 3.10 to 3.12 (python.org or the Microsoft Store) and about 8 GB of free space.

$ErrorActionPreference = 'Stop'
$envDir = Join-Path $env:LOCALAPPDATA 'QuasarOS\voice-env'

function Find-Python {
    foreach ($v in '3.12', '3.11', '3.10') {
        try { $p = & py "-$v" -c "import sys; print(sys.executable)" 2>$null; if ($LASTEXITCODE -eq 0 -and $p) { return $p.Trim() } } catch {}
    }
    try { $p = & python -c "import sys; print(sys.executable if (3,10) <= sys.version_info[:2] <= (3,12) else '')" 2>$null; if ($p) { return $p.Trim() } } catch {}
    return $null
}

$python = Find-Python
if (-not $python) {
    Write-Host 'Python 3.10, 3.11 or 3.12 was not found. Install it from https://www.python.org/downloads/ and run this script again.' -ForegroundColor Red
    exit 1
}
Write-Host "Python: $python"

if (-not (Test-Path (Join-Path $envDir 'Scripts\python.exe'))) {
    Write-Host "Creating $envDir ..."
    & $python -m venv $envDir
}
$py = Join-Path $envDir 'Scripts\python.exe'
& $py -m pip install --upgrade pip
Write-Host 'Installing PyTorch (this takes a while) ...'
& $py -m pip install torch --index-url https://download.pytorch.org/whl/cu128
Write-Host 'Installing qwen-tts ...'
& $py -m pip install qwen-tts soundfile
& $py -c "import torch, qwen_tts; print('Voice ready. GPU:', torch.cuda.is_available())"
Write-Host 'Done. Restart QuasarOS or open the assistant: it speaks its answers now.' -ForegroundColor Green
