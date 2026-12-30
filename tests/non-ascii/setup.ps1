<#
Prepares a Windows 11 test VM for run.ps1, as its administrator (over SSH), in two steps with a restart between them.
Only on a VM with a checkpoint to go back to: nothing here is undone.

  powershell -NoProfile -ExecutionPolicy Bypass -File C:\wk\german\setup.ps1 -Step language
      Installs the German language pack (a download from Windows Update, several minutes) and makes German the
      display language, the system locale (non-Unicode programs: code pages 1252 and 850), and the language of the
      sign-in screen and of new accounts. Then restart the VM: the system locale needs it.
  powershell -NoProfile -ExecutionPolicy Bypass -File C:\wk\german\setup.ps1 -Step account
      After the restart: makes the local account Juergen (spelt with u-umlaut, U+00FC), a standard user (Users, and
      Performance Log Users for the batch logon its scheduled task needs; both by SID, as their names are German now),
      with a random password that is never shown. It is kept only in C:\wk\german\account.xml, which Windows encrypts (DPAPI) so that only this
      administrator, on this machine, can read it. Gives the account read access to C:\wk\german and write access to
      its out folder.
#>
param([Parameter(Mandatory)][ValidateSet('language', 'account')][string]$Step)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

if ($Step -eq 'language') {
    Install-Language -Language de-DE -CopyToSettings # also the user's display language, then copied to the system
    Set-SystemPreferredUILanguage -Language de-DE
    Set-WinSystemLocale -SystemLocale de-DE
    Set-WinUserLanguageList -LanguageList de-DE -Force
    Set-Culture -CultureInfo de-DE
    Set-WinHomeLocation -GeoId 94 # Germany
    Copy-UserInternationalSettingsToSystem -WelcomeScreen $true -NewUser $true
    "done: system locale after the restart $((Get-WinSystemLocale).Name), UI $(Get-SystemPreferredUILanguage); restart now"
    return
}

if ((Get-WinSystemLocale).Name -ne 'de-DE') { throw 'The system locale is not de-DE: run -Step language and restart first.' }
$name = 'J' + [char]0xFC + 'rgen'
$bytes = New-Object byte[] 24
[Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
$secure = [securestring]::new()
foreach ($c in ('Wk!' + [Convert]::ToBase64String($bytes)).ToCharArray()) { $secure.AppendChar($c) }
New-LocalUser -Name $name -Password $secure -AccountNeverExpires -PasswordNeverExpires -Description 'windows-kill test' | Out-Null
Add-LocalGroupMember -SID 'S-1-5-32-545' -Member $name # Users
Add-LocalGroupMember -SID 'S-1-5-32-559' -Member $name # Performance Log Users: SeBatchLogonRight on Windows client
[pscredential]::new($name, $secure) | Export-Clixml "$root\account.xml"
icacls.exe "$root\account.xml" /inheritance:r /grant:r '*S-1-5-32-544:F' | Out-Null
New-Item -ItemType Directory -Force "$root\out" | Out-Null
icacls.exe $root /grant "${name}:(OI)(CI)RX" | Out-Null
icacls.exe "$root\out" /grant "${name}:(OI)(CI)M" | Out-Null
"done: account made, profile on its first logon"
