# The key that signs Clipper's updates. Installed copies only install an update signed with it.
#   -New              make the key (once), plus a password-protected backup
#   -Restore <file>   put the key back from a backup, on this PC (asks for the backup's password)
#   -Sign <file> -Version <1.0.0>   write <file>.sig (package.ps1 -Release does this). The version is signed with the file,
#                     so the release on GitHub must carry exactly that version in its tag (v1.0.0).
# The key lives in "Clipper Key" in your user folder, encrypted so only your Windows account on this PC can use it.
# -Folder picks another folder and -NoBackup skips the backup: for tests only.
param([switch]$New, [string]$Restore, [string]$Sign, [string]$Version, [string]$Folder = (Join-Path $env:USERPROFILE 'Clipper Key'), [switch]$NoBackup)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Security
$private = Join-Path $Folder 'update-key.private'
$public = Join-Path $Folder 'update-key-public.xml'
$backup = Join-Path $Folder 'update-key-backup.bin'

function Lock([string]$xml) { [Security.Cryptography.ProtectedData]::Protect([Text.Encoding]::UTF8.GetBytes($xml), $null, 'CurrentUser') }
function Unlock { [Text.Encoding]::UTF8.GetString([Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($private), $null, 'CurrentUser')) }
function Ask-Password([string]$prompt) {
    if ($env:CLIPPER_TEST_KEY_PASSWORD) { return $env:CLIPPER_TEST_KEY_PASSWORD }      # tests only
    $secure = Read-Host -AsSecureString $prompt
    $p = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
    try { [Runtime.InteropServices.Marshal]::PtrToStringBSTR($p) } finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($p) }
}
# AES-256 with a key made from the password (PBKDF2, SHA-256, 600,000 rounds), and an HMAC so a wrong password is noticed.
function Keys([string]$password, [byte[]]$salt) {
    $d = New-Object Security.Cryptography.Rfc2898DeriveBytes($password, $salt, 600000, [Security.Cryptography.HashAlgorithmName]::SHA256)
    , $d.GetBytes(64)
}

if ($New) {
    if (Test-Path $private) { throw "There is already a key in $Folder. Making a new one would stop installed copies from accepting updates." }
    New-Item -ItemType Directory -Force $Folder | Out-Null
    $rsa = New-Object Security.Cryptography.RSACng 3072
    [IO.File]::WriteAllBytes($private, (Lock $rsa.ToXmlString($true)))
    [IO.File]::WriteAllText($public, $rsa.ToXmlString($false))
    if (-not $NoBackup) {
        $password = Ask-Password 'Choose a password for the backup (at least 12 characters, and write it down)'
        if ($password.Length -lt 12) { Remove-Item $private, $public; throw 'That password is too short. Nothing was made. Run this again.' }
        if ((Ask-Password 'Type it again') -ne $password) { Remove-Item $private, $public; throw "The two passwords didn't match. Nothing was made. Run this again." }
        $salt = New-Object byte[] 16; $iv = New-Object byte[] 16
        $rng = [Security.Cryptography.RandomNumberGenerator]::Create(); $rng.GetBytes($salt); $rng.GetBytes($iv)
        $k = Keys $password $salt
        $aes = [Security.Cryptography.Aes]::Create(); $aes.Key = $k[0..31]; $aes.IV = $iv
        $plain = [Text.Encoding]::UTF8.GetBytes($rsa.ToXmlString($true))
        $secret = $aes.CreateEncryptor().TransformFinalBlock($plain, 0, $plain.Length)
        $mac = (New-Object Security.Cryptography.HMACSHA256 (, [byte[]]$k[32..63])).ComputeHash([byte[]]($salt + $iv + $secret))
        [IO.File]::WriteAllBytes($backup, [byte[]]($salt + $iv + $mac + $secret))
        @"
Clipper's update key
====================
update-key.private      the key itself. It only works for this Windows account on this PC.
update-key-public.xml   the half built into Clipper, used to check updates. Not secret.
update-key-backup.bin   a copy protected by the password you chose. Keep a copy of this file
                        somewhere safe away from this PC (a USB stick, your cloud storage).

If this PC is reset or replaced, copy the backup back here and run, from the Clipper folder:
    powershell -NoProfile -ExecutionPolicy Bypass -File signing-key.ps1 -Restore "<the backup file>"
Without the key, installed copies of Clipper can't be updated: friends would have to reinstall.
Never send update-key.private or the backup's password to anyone.
"@ | Set-Content -Encoding UTF8 (Join-Path $Folder 'README.txt')
    }
    Write-Output "Made the key in $Folder."
    if (-not $NoBackup) { Write-Output 'Now copy update-key-backup.bin somewhere safe away from this PC.' }
}
elseif ($Restore) {
    if (Test-Path $private) { throw "There is already a key in $Folder." }
    $all = [IO.File]::ReadAllBytes($Restore)
    $salt = $all[0..15]; $iv = $all[16..31]; $mac = $all[32..63]; $secret = [byte[]]$all[64..($all.Length - 1)]
    $k = Keys (Ask-Password "The backup's password") ([byte[]]$salt)
    $check = (New-Object Security.Cryptography.HMACSHA256 (, [byte[]]$k[32..63])).ComputeHash([byte[]]($salt + $iv + $secret))
    if ([Convert]::ToBase64String($check) -ne [Convert]::ToBase64String([byte[]]$mac)) { throw "That isn't the backup's password (or the file is damaged)." }
    $aes = [Security.Cryptography.Aes]::Create(); $aes.Key = $k[0..31]; $aes.IV = [byte[]]$iv
    $xml = [Text.Encoding]::UTF8.GetString($aes.CreateDecryptor().TransformFinalBlock($secret, 0, $secret.Length))
    New-Item -ItemType Directory -Force $Folder | Out-Null
    $rsa = New-Object Security.Cryptography.RSACng; $rsa.FromXmlString($xml)
    [IO.File]::WriteAllBytes($private, (Lock $xml))
    [IO.File]::WriteAllText($public, $rsa.ToXmlString($false))
    Write-Output "The key is back in $Folder."
}
elseif ($Sign) {
    if (-not (Test-Path $private)) { throw "No update key in $Folder. Make one with -New, or put it back with -Restore." }
    $rsa = New-Object Security.Cryptography.RSACng; $rsa.FromXmlString((Unlock))
    if ($Version -notmatch '^\d+(\.\d+){0,3}$') { throw 'Give the version with -Version, for example 1.0.0.' }
    $head = [Text.Encoding]::UTF8.GetBytes("Clipper-Setup $Version`n"); $body = [IO.File]::ReadAllBytes($Sign)
    $signed = New-Object byte[] ($head.Length + $body.Length); [Buffer]::BlockCopy($head, 0, $signed, 0, $head.Length); [Buffer]::BlockCopy($body, 0, $signed, $head.Length, $body.Length)
    $signature = $rsa.SignData($signed, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pss)
    [IO.File]::WriteAllText("$Sign.sig", [Convert]::ToBase64String($signature))
    Write-Output "Signed $Sign"
}
else { Write-Output 'Use -New, -Restore <backup file> or -Sign <file> -Version <version>.' }
