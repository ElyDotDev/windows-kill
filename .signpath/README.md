# Code signing (SignPath)

[SignPath](https://signpath.io) signs open source projects for free through the
[SignPath Foundation](https://signpath.org). The release workflow (`.github/workflows/release.yml`) is ready
for it: dry runs are signed with a test certificate. Real releases are not signed until
`SIGNPATH_SIGN_RELEASES` is turned on (below), which waits for the release certificate.

## What gets signed

Every Windows executable the release ships, for x86, x64 and ARM64: `windows-kill.exe`,
`windows_kill.dll`, the `wk-helper-*.exe` helpers and the Node.js addon `windows_kill.node`; and the .NET
package's own `WindowsKill.dll`, one for all three. They are signed after the tests and before anything is
packaged, so the zips and every package carry the signed files.

Each step is a job of its own, and hands its files on as GitHub artifacts of the run:

1. **Build and test** (`build`): `scripts/signing.ps1 -Collect` copies the files to `to-sign/<arch>/`
   (`to-sign/dotnet/` for `WindowsKill.dll`), which is uploaded as the artifact `unsigned`. The addon goes as
   `windows_kill.node.dll`, since SignPath signs PE files by their extension and doesn't list `.node`. The
   rest of the build that packaging needs is the artifact `build`.
2. **Submit the files to SignPath** (`submit-signing`): `signpath/github-action-submit-signing-request`
   submits `unsigned`, and the job ends once SignPath has downloaded it. It doesn't wait for the signing. Its
   log and a notice on the run link to the request.
3. **Collect the signed files** (`collect-signed`): `scripts/signing-request.sh` waits up to 5 hours for
   the request, then uploads the signed files as the artifact `signed`.
4. **Package and draft the release** (`release`): `scripts/signing.ps1 -Apply` checks that every signed file
   has a valid Authenticode signature, copies them over the build, and refreshes the copies made from them
   (the helpers next to the addon, and the x64 zip's `wk-helper-x86.exe`).

With signing off, the jobs in steps 2 and 3 run and do nothing, and the build is packaged as it is.

### Approving a release's request

With the `release-signing` policy, every request waits for a manual approval on signpath.io. Check there that it
comes from the release's tag and this workflow's run, then approve it.

- **Approved within 5 hours:** the release goes on by itself.
- **Later:** *Collect the signed files* fails, as a job on a GitHub-hosted runner can't run for more than 6
  hours. Approve the request, then use **Re-run failed jobs** on the run. The job reads the same request
  again: no new build, no new request, no new approval. GitHub allows this for 30 days after the run started.
- **SignPath never downloaded the files** (the job's error says so): it can't any more, as the submitting job's
  token has ended. Cancel the request on signpath.io, then go on as for a denied one.
- **Denied, canceled or failed:** that request is over. Run the job *Submit the files to SignPath* again (the
  button next to the job, or `gh run rerun --job <job id>`). It sends the same `unsigned` artifact as a new
  request, which needs a new approval.
- **Re-run all jobs** builds again, and the new files need a new request and approval.

`artifact-configuration.xml` here describes the artifact `unsigned` to SignPath: every file must be present, each
must carry the product name `windows-kill` and the release's version (the `version` parameter, which the
workflow passes from the tag, such as `4.0.0-beta.6`) in its version resource, and each is signed with
Authenticode. The SignPath Foundation asks for these metadata restrictions.

## Setting it up

The SignPath Foundation's conditions (signpath.org/terms) that concern this project, and where they are met:

- An OSI-approved license for all of it, no proprietary code: MIT, with no proprietary components.
- Released and documented: the GitHub releases, npm and PyPI, and the READMEs.
- A "Code signing policy" on the home page and the download pages, with the SignPath wording, the team's
  roles and a privacy statement: the README's section, the release notes' link, and the npm and PyPI
  READMEs.
- Built from source in a verifiable way, on GitHub-hosted runners, with manual approval of every release
  signing: the release workflow, and the `release-signing` policy's approval.
- MFA for every team member, on GitHub and on SignPath.

On signpath.org and signpath.io:

1. Turn on two-factor authentication on GitHub if it isn't already, then apply at signpath.org/apply with
   this repository.
2. In the SignPath organization, add the predefined trusted build system **GitHub.com**.
3. Install the [SignPath GitHub App](https://github.com/apps/signpath) on this repository.
4. Create the project `windows-kill`: repository URL `https://github.com/ElyDotDev/windows-kill`, linked to
   the GitHub.com trusted build system.
5. Add the artifact configuration from `artifact-configuration.xml`, as the project's default. It declares
   the `version` parameter. SignPath doesn't read the file here: paste it again whenever it changes.
6. Signing policies: `release-signing` (the Foundation's certificate, with approval, trusted build system
   verification and origin verification, allowing the release tags `v*`), and `test-signing` (a test
   certificate, no approval, any branch), which release dry runs use.
7. Create an API token for a CI user with the submitter role on both policies.

On GitHub, in the repository's settings (Secrets and variables, Actions):

| Name | Kind | Value |
| --- | --- | --- |
| `SIGNPATH_API_TOKEN` | secret | The CI user's API token. |
| `SIGNPATH_ORGANIZATION_ID` | variable | The organization's ID. Setting it turns signing on for dry runs. |
| `SIGNPATH_SIGN_RELEASES` | variable | `true`: sign real releases too. Leave it out until the release certificate is in place. |
| `SIGNPATH_PROJECT_SLUG` | variable | Optional: the project's slug, if not `windows-kill`. |
| `SIGNPATH_SIGNING_POLICY_SLUG` | variable | Optional: the policy's slug, if not `release-signing`. |

A dry run (Actions > Release > Run workflow) signs with `test-signing`. Windows doesn't trust the test
certificate, so `signing.ps1 -Apply -Test` accepts a signature that is there and intact but not Valid; a
file without one still fails. With `SIGNPATH_SIGN_RELEASES`, real releases (a `v*` tag) sign with
`release-signing` and accept Valid only; without it, they go out unsigned. Say in the READMEs that releases are
signed only once a signed one is out.

SignPath requires every job before the signing request to run on GitHub-hosted runners, which the
release workflow does.

## Checking a signature

On Windows, in PowerShell:

```powershell
Get-AuthenticodeSignature .\windows-kill.exe | Format-List Status, SignerCertificate
```
