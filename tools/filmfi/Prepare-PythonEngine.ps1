[CmdletBinding()]
param([Parameter(Mandatory)][string]$BuildRoot)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$root=[IO.Path]::GetFullPath($BuildRoot)
$destination=Join-Path $root 'filmfi'
$sdk=Join-Path $root 'sdk'
$python=Join-Path $destination 'python'
$headers=Join-Path $sdk 'python-3.13.17'
$null=New-Item -ItemType Directory -Force -Path $sdk,$python,$headers

function Expand-CheckedPackage([string]$url,[string]$file,[string]$hash,[string]$target,[string[]]$members) {
    $path=Join-Path $sdk $file
    if ($env:VP_FILMFI_DOWNLOADS -and !(Test-Path -LiteralPath $path)) {
        $cached=Join-Path $env:VP_FILMFI_DOWNLOADS ('sdk\'+[IO.Path]::GetFileName($path))
        if (Test-Path -LiteralPath $cached -PathType Leaf) {
            Copy-Item -LiteralPath $cached -Destination $path
        }
    }
    if(!(Test-Path -LiteralPath $path)){
        curl.exe --fail --silent --show-error --location $url --output $path
        if($LASTEXITCODE){throw "Download failed for $url"}
    }
    if((Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash -ne $hash){
        throw "Unexpected SHA-256 for $file"
    }
    tar.exe -xf $path -C $target @members
    if($LASTEXITCODE){throw "Extraction failed for $file"}
}

Expand-CheckedPackage 'https://api.nuget.org/v3-flatcontainer/python/3.13.17/python.3.13.17.nupkg' 'python.3.13.17.nupkg' 'dce409744b088f94c6e37ba41f8100c384c27e029e843237364c602d30d475e5' $headers @('tools/include','tools/libs')
Expand-CheckedPackage 'https://www.python.org/ftp/python/3.13.17/python-3.13.17-embed-amd64.zip' 'python-3.13.17-embed-amd64.zip' '9e35319bffedab8b36ad44d8f377cb4f1733bcec257a0b6d04d94f01486ddb38' $python @('python313.dll','python313.zip','LICENSE.txt')
Move-Item -Force -LiteralPath (Join-Path $python 'python313.dll') -Destination (Join-Path $destination 'python313.dll')
Move-Item -Force -LiteralPath (Join-Path $python 'LICENSE.txt') -Destination (Join-Path $python 'CPython-LICENSE.txt')
Expand-CheckedPackage 'https://files.pythonhosted.org/packages/44/d2/42a37f7ebe8d9c6edf5a4f7397dc9147e0d6f381796d361f017b29449eab/tensorrt_rtx_cu13_bindings-1.8.2.18-cp313-none-win_amd64.whl' 'tensorrt_bindings.whl' '7888e90ea382a32f29b7fcaa36046869cf363b8e41ae4e91592ab783f1188071' $python @('--strip-components','1','tensorrt_rtx_bindings/tensorrt_rtx.cp313-win_amd64.pyd','tensorrt_rtx_cu13_bindings-1.8.2.18.dist-info/LICENSE.txt')
Move-Item -Force -LiteralPath (Join-Path $python 'LICENSE.txt') -Destination (Join-Path $python 'NVIDIA-Bindings-LICENSE.txt')
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'vp_filmfi_engine.py') -Destination $python
foreach($dll in 'tensorrt_rtx_1_8.dll','tensorrt_onnxparser_rtx_1_8.dll'){
    $source=Get-Item -LiteralPath (Join-Path $root "upstream\FilmFI-0.9.6\$dll")
    if($source.VersionInfo.FileVersion -ne '1.8.2.18'){throw "Wrong version of $dll"}
    Copy-Item -LiteralPath $source.FullName -Destination $destination
}
Write-Host "Headers and import libraries under $headers\tools, runtime under $destination"
