$ErrorActionPreference = 'Stop'
Push-Location (Split-Path $PSScriptRoot -Parent)
try {
    $sdk = 'build/sdkcheck'
    New-Item -ItemType Directory -Force $sdk | Out-Null
    $zip = "$sdk/sdk_v4.zip"
    if (!(Test-Path $zip)) {
        Invoke-WebRequest 'https://wwcdn.weixin.qq.com/node/wwcomm/sdk_win_v4.c01a82f8.zip' -OutFile $zip
    }
    if ((Get-FileHash $zip).Hash -ne '538D0F1A086846EC0A3E34D64F0C54B33ACE19D4BE951F154E1C65A470E43CB6') { throw 'Unexpected SDK archive hash' }
    $py = 'build/archive-env/Scripts/python.exe'
    if (!(Test-Path $py)) { python -m venv build/archive-env }
    & $py -c "import struct,sys,zipfile; assert struct.calcsize('P')==8 and sys.version_info >= (3,11);zipfile.ZipFile('$zip').extract('C_sdk/FinanceSdkDemo/WeWorkFinanceSdk.dll','$sdk')"
    if ($LASTEXITCODE) { throw 'Windows x64 Python 3.13 required' }
    & $py -m pip install --disable-pip-version-check -r archive/requirements.txt
    if ($LASTEXITCODE) { throw 'Install failed' }
    & $py -B -m unittest discover -s tests -p 'test_*.py'
    if ($LASTEXITCODE) { throw 'Tests failed' }
    & $py -m PyInstaller --clean --noconfirm --onefile --windowed --name WeCom-Archive --paths . --distpath build --workpath build/pack --specpath build --add-binary "$(Resolve-Path $sdk/C_sdk/FinanceSdkDemo/WeWorkFinanceSdk.dll);." archive/app.py
    if ($LASTEXITCODE) { throw 'Packaging failed' }
    $test = Start-Process build/WeCom-Archive.exe -ArgumentList '--self-test' -PassThru -Wait
    if ($test.ExitCode -ne 0) { throw 'Packaged GUI or SDK offline test failed' }
    & $py -m PyInstaller --noconfirm --onefile --console --name WeCom-Server --paths . --distpath build --workpath build/pack --specpath build --add-binary "$(Resolve-Path $sdk/C_sdk/FinanceSdkDemo/WeWorkFinanceSdk.dll);." archive/server.py
    if ($LASTEXITCODE) { throw 'Server packaging failed' }
    & ./build/WeCom-Server.exe self-test
    if ($LASTEXITCODE) { throw 'Server self-test failed' }
} finally { Pop-Location }
