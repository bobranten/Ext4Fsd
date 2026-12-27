# Downloads the installation program of VolFormat, checks that it is the
# expected file and runs it without any windows. Used by ext2fsd.nsi.
#
# Path must be in a directory that only administrators can write to, so that
# the file can't be replaced after it was checked.

param([string]$Url, [string]$Sha256, [string]$Path)

$ErrorActionPreference = 'Stop'

try {
    # GitHub needs TLS 1.2, old versions of Windows don't use it by default
    [Net.ServicePointManager]::SecurityProtocol = 3072
    (New-Object Net.WebClient).DownloadFile($Url, $Path)

    $Stream = [IO.File]::OpenRead($Path)
    try {
        $Bytes = [Security.Cryptography.SHA256]::Create().ComputeHash($Stream)
    } finally {
        $Stream.Close()
    }
    $Hash = [BitConverter]::ToString($Bytes) -replace '-', ''
    if ($Hash -ne $Sha256) {
        throw "Wrong SHA-256: $Hash"
    }

    $Process = Start-Process -FilePath $Path -ArgumentList '/S' -Wait -PassThru
    exit $Process.ExitCode
} catch {
    Write-Output "VolFormat: $_"
    exit 1
}
