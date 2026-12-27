<#
Adds or takes away the policies of blocked-helper.ps1's cases, each for one file only: <this folder>\<case>\
wk-helper-x86.exe. Elevated, on a test VM only, after a checkpoint to go back to. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File blocked-policy.ps1 apply applocker|srp|wdac ...
  powershell -ExecutionPolicy Bypass -File blocked-policy.ps1 remove
  powershell -ExecutionPolicy Bypass -File blocked-policy.ps1 status

  applocker  the local AppLocker policy: Exe rules that allow everything (*) and deny the helper, then AppIDSvc
             started. Refused if the local policy has rules already.
  srp        Software Restriction Policies: unrestricted by default, a Disallowed path rule for the helper, for
             administrators too. Refused if SRP is set up already, or with applocker (AppLocker then wins).
  wdac       an App Control for Business base policy from Windows' AllowAll example, enforced, with a deny rule for
             the helper's path, deployed with CiTool (Windows 11 22H2 or later; no restart).

apply writes each case it applied to applied.txt here, for the driver. remove takes away only what this script added,
found by its name, so it needs no state: the AppLocker rules (the local policy is then empty again, as apply needs
it; AppIDSvc is left running, with nothing to enforce), the SRP keys and the WDAC policy. status shows all three.
#>
param(
    [Parameter(Mandatory)][ValidateSet('apply', 'remove', 'status')][string]$Action,
    [Parameter(ValueFromRemainingArguments)][ValidateSet('applocker', 'srp', 'wdac')][string[]]$Cases = @()
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$name = 'windows-kill blocked-helper test'
$safer = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\Safer'
function Get-Helper([string]$case) { Join-Path $here "$case\wk-helper-x86.exe" }

function Get-AppLockerRule { ([xml](Get-AppLockerPolicy -Local -Xml)).SelectNodes('//*[@Action]') }
function Set-AppLocker([string]$policy) {
    $file = Join-Path $env:TEMP 'wk-blocked-applocker.xml'
    Set-Content -Path $file -Value $policy
    Set-AppLockerPolicy -XmlPolicy $file
    Remove-Item $file
}
function Get-Wdac { (CiTool.exe --list-policies -json | ConvertFrom-Json).Policies | Where-Object FriendlyName -EQ $name }
function Test-Srp { (Test-Path "$safer\CodeIdentifiers") -and (Get-ItemProperty "$safer\CodeIdentifiers").WindowsKillTest -eq 1 }

if ($Action -eq 'status') {
    "AppLocker local rules: $(@(Get-AppLockerRule | ForEach-Object Name) -join '; '); AppIDSvc: $((Get-Service AppIDSvc).Status)"
    "SRP: $(if (Test-Srp) { 'this script''s rule' } elseif (Test-Path "$safer\CodeIdentifiers") { 'set up, not by this script' } else { 'none' })"
    "WDAC: $(@(Get-Wdac | ForEach-Object { "$($_.PolicyID) enforced=$($_.IsEnforced)" }) -join '; ')"
    exit 0
}

if ($Action -eq 'remove') {
    if (@(Get-AppLockerRule | Where-Object Name -Like "$name*").Count) {
        Set-AppLocker '<AppLockerPolicy Version="1"><RuleCollection Type="Exe" EnforcementMode="NotConfigured" /></AppLockerPolicy>'
        'AppLocker: rules removed'
    }
    if (Test-Srp) {
        Remove-Item "$safer\CodeIdentifiers" -Recurse
        if (-not (Get-ChildItem $safer) -and -not (Get-Item $safer).Property) { Remove-Item $safer }
        'SRP: rule removed'
    }
    foreach ($policy in Get-Wdac) {
        CiTool.exe --remove-policy $policy.PolicyID -json | Out-Null
        if ($LASTEXITCODE) { throw "CiTool --remove-policy $($policy.PolicyID): exit $LASTEXITCODE" }
        "WDAC: policy $($policy.PolicyID) removed"
    }
    Remove-Item (Join-Path $here 'applied.txt') -ErrorAction SilentlyContinue
    exit 0
}

if ('applocker' -in $Cases -and 'srp' -in $Cases) { throw 'applocker and srp together: AppLocker rules turn SRP off' }
foreach ($case in $Cases) {
    $helper = Get-Helper $case
    switch ($case) {
        'applocker' {
            if (@(Get-AppLockerRule).Count) { throw 'AppLocker: the local policy has rules already; not changing it' }
            Set-AppLocker @"
<AppLockerPolicy Version="1">
  <RuleCollection Type="Exe" EnforcementMode="Enabled">
    <FilePathRule Id="$(New-Guid)" Name="$name`: allow" Description="" UserOrGroupSid="S-1-1-0" Action="Allow">
      <Conditions><FilePathCondition Path="*" /></Conditions>
    </FilePathRule>
    <FilePathRule Id="$(New-Guid)" Name="$name`: deny" Description="" UserOrGroupSid="S-1-1-0" Action="Deny">
      <Conditions><FilePathCondition Path="$helper" /></Conditions>
    </FilePathRule>
  </RuleCollection>
</AppLockerPolicy>
"@
            Start-Service AppIDSvc
        }
        'srp' {
            if (Test-Path "$safer\CodeIdentifiers") { throw 'SRP: set up already; not changing it' }
            $ids = New-Item "$safer\CodeIdentifiers" -Force
            # Unrestricted by default (0x40000), every user (PolicyScope 0), all programs but DLLs (TransparentEnabled 1).
            foreach ($value in @{ DefaultLevel = 0x40000; PolicyScope = 0; TransparentEnabled = 1; AuthenticodeEnabled = 0; WindowsKillTest = 1 }.GetEnumerator()) {
                New-ItemProperty $ids.PSPath -Name $value.Key -Value $value.Value -PropertyType DWord | Out-Null
            }
            $rule = New-Item "$safer\CodeIdentifiers\0\Paths\{$(New-Guid)}" -Force # level 0: Disallowed
            New-ItemProperty $rule.PSPath -Name ItemData -Value $helper -PropertyType ExpandString | Out-Null
            New-ItemProperty $rule.PSPath -Name SaferFlags -Value 0 -PropertyType DWord | Out-Null
            New-ItemProperty $rule.PSPath -Name Description -Value $name -PropertyType String | Out-Null
        }
        'wdac' {
            if (Get-Wdac) { throw 'WDAC: this script''s policy is there already; remove it first' }
            $xml = Join-Path $env:TEMP 'wk-blocked-wdac.xml'
            $rule = New-CIPolicyRule -FilePathRule $helper -Deny
            Merge-CIPolicy -PolicyPaths "$env:windir\schemas\CodeIntegrity\ExamplePolicies\AllowAll.xml" -OutputFilePath $xml -Rules $rule | Out-Null
            Set-CIPolicyIdInfo -FilePath $xml -PolicyName $name -ResetPolicyID | Out-Null
            # UMCI, scripts left alone (no constrained PowerShell), updates without a restart; enforced, not audited.
            foreach ($option in 0, 11, 16) { Set-RuleOption -FilePath $xml -Option $option }
            Set-RuleOption -FilePath $xml -Option 3 -Delete
            $cip = Join-Path $env:TEMP 'wk-blocked-wdac.cip'
            ConvertFrom-CIPolicy -XmlFilePath $xml -BinaryFilePath $cip | Out-Null
            CiTool.exe --update-policy $cip -json | Out-Null
            if ($LASTEXITCODE) { throw "CiTool --update-policy: exit $LASTEXITCODE" }
            Remove-Item $xml, $cip
        }
    }
    Add-Content -Path (Join-Path $here 'applied.txt') -Value $case
    "${case}: applied, blocking $helper"
}
