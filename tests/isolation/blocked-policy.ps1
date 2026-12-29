<#
Adds or takes away the policies of blocked-helper.ps1's cases, each for one file only: <this folder>\<case>\
wk-helper-x86.exe. Elevated, on a test VM only, after a checkpoint to go back to. See README.md in this folder.

  powershell -ExecutionPolicy Bypass -File blocked-policy.ps1 apply applocker|wdac ...
  powershell -ExecutionPolicy Bypass -File blocked-policy.ps1 remove
  powershell -ExecutionPolicy Bypass -File blocked-policy.ps1 status

  applocker  the local AppLocker policy: Exe rules that allow everything (*) and deny the helper, then AppIDSvc
             started. Refused if the local policy has rules already.
  wdac       an App Control for Business base policy from Windows' AllowAll example, enforced, with a deny rule for
             the helper's path, deployed with CiTool (Windows 11 22H2 or later; no restart).

apply writes each case it applied to applied.txt here, for the driver. remove takes away only what this script added,
found by its name, so it needs no state: the AppLocker rules named for this test, any others kept (a rule collection
left with none is not configured again, so the local policy is empty again when only these were there, as apply needs
it; AppIDSvc is left running), and the WDAC policy. status shows both.
#>
param(
    [Parameter(Mandatory)][ValidateSet('apply', 'remove', 'status')][string]$Action,
    [Parameter(ValueFromRemainingArguments)][ValidateSet('applocker', 'wdac')][string[]]$Cases = @()
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$name = 'windows-kill blocked-helper test'
function Get-Helper([string]$case) { Join-Path $here "$case\wk-helper-x86.exe" }

function Get-AppLockerRule { ([xml](Get-AppLockerPolicy -Local -Xml)).SelectNodes('//*[@Action]') }
function Set-AppLocker([string]$policy) {
    $file = Join-Path $env:TEMP 'wk-blocked-applocker.xml'
    Set-Content -Path $file -Value $policy -Encoding UTF8 # other rules' paths may not be ASCII
    Set-AppLockerPolicy -XmlPolicy $file
    Remove-Item $file
}
function Get-Wdac { (CiTool.exe --list-policies --json | ConvertFrom-Json).Policies | Where-Object FriendlyName -EQ $name }

if ($Action -eq 'status') {
    "AppLocker local rules: $(@(Get-AppLockerRule | ForEach-Object Name) -join '; '); AppIDSvc: $((Get-Service AppIDSvc).Status)"
    "WDAC: $(@(Get-Wdac | ForEach-Object { "$($_.PolicyID) enforced=$($_.IsEnforced)" }) -join '; ')"
    exit 0
}

if ($Action -eq 'remove') {
    $policy = [xml](Get-AppLockerPolicy -Local -Xml)
    $ours = @($policy.SelectNodes('//*[@Action]') | Where-Object Name -Like "$name*")
    if ($ours.Count) {
        foreach ($rule in $ours) {
            $collection = $rule.ParentNode
            [void]$collection.RemoveChild($rule)
            # Enforced with no rules left, a collection would block every program: not configured, as before apply.
            if (-not $collection.SelectNodes('*[@Action]').Count) { $collection.SetAttribute('EnforcementMode', 'NotConfigured') }
        }
        Set-AppLocker $policy.DocumentElement.OuterXml # any other rules kept
        "AppLocker: $($ours.Count) rule(s) removed"
    }
    foreach ($policy in Get-Wdac) {
        CiTool.exe --remove-policy $policy.PolicyID --json | Out-Null
        if ($LASTEXITCODE) { throw "CiTool --remove-policy $($policy.PolicyID): exit $LASTEXITCODE" }
        "WDAC: policy $($policy.PolicyID) removed"
    }
    Remove-Item (Join-Path $here 'applied.txt') -ErrorAction SilentlyContinue
    exit 0
}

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
            CiTool.exe --update-policy $cip --json | Out-Null
            if ($LASTEXITCODE) { throw "CiTool --update-policy: exit $LASTEXITCODE" }
            Remove-Item $xml, $cip
        }
    }
    Add-Content -Path (Join-Path $here 'applied.txt') -Value $case
    "${case}: applied, blocking $helper"
}
