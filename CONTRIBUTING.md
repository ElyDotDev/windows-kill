# Contributing
Want to contribute to **windows-kill**? Awesome!
There are many ways you can contribute, see below.

Please note we have a code of conduct, please follow it in all your interactions with the project.

## Opening issues
Open an issue to report bugs or to propose new features.

## Proposing pull requests
Pull requests are very welcome. Note that if you are going to propose drastic changes, be sure to open an issue for discussion first, to make sure that your PR will be accepted before you spend effort coding it.

## Reporting security problems
Please don't open a public issue for a vulnerability: see [SECURITY.md](SECURITY.md).

## Working on the npm package
The package is in [bindings/node](bindings/node). Its addon is built with Visual Studio (MSVC) on Windows; its TypeScript and the tests that don't need Windows work anywhere with Node.js 22.12 or newer.

```bash
cd bindings/node
npm ci --ignore-scripts      # dev tools and node-api-headers
npm run build                # TypeScript to dist/
npm test                     # off Windows: the portable tests
npm run typecheck            # the public types (test/types.ts)
npm run lint                 # Oxlint: typescript-eslint's strict and stylistic type-checked rules
npm run check                # the package's shape (publint, Are The Types Wrong)
```

On Windows, build the addon too and put it where the package loads it from, then run the tests:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-msvc.ps1 -Arch x86,x64 -Node
foreach ($pair in @(@('x64', 'x64'), @('x86', 'ia32'))) {
    New-Item -ItemType Directory -Force "bindings\node\prebuilds\win32-$($pair[1])" | Out-Null
    Copy-Item "build-msvc\$($pair[0])\node-prebuild\*" "bindings\node\prebuilds\win32-$($pair[1])"
}
cd bindings\node; npm test
```

The Windows tests start real processes and send them Ctrl+C, so run them from an interactive console. `include/windows_kill.h` holds the version: `package.json` and `src/version.ts` must match it (`npm run version-check`).

## Working on the Python package
The package is in [bindings/python](bindings/python): pure Python, calling `windows_kill.dll` through ctypes. Its lint, types and the tests that don't need Windows work anywhere with Python 3.10 or newer and pip 25.1 or newer.

```bash
cd bindings/python
python -m venv .venv && . .venv/bin/activate
python -m pip install --group dev  # build, pytest, mypy, ruff, twine (pinned)
python scripts/check_version.py    # _version.py matches include/windows_kill.h
ruff check . && ruff format --check .
mypy && mypy --platform win32      # strict, as on Linux and as on Windows
python -m build --wheel            # the pure wheel, for Linux and macOS
python -m pip install dist/*.whl && python -m pytest
```

On Windows, build the library, put one architecture's DLL and helpers in the package (`scripts/stage_bin.py` checks each is built for that machine), and build and test that architecture's wheel:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-msvc.ps1 -Arch x86,x64
cd bindings\python
python scripts\stage_bin.py win_amd64 ..\..\build-msvc\x64\Release
$env:WK_WHEEL_PLATFORM = 'win_amd64'; python -m build --wheel
python -m pip install (Get-Item dist\*win_amd64.whl).FullName; python -m pytest
```

The tests run against the installed wheel, not the source tree. Set `WK_TEST_PYTHON_X86` to a 32-bit `python.exe` to also test a 32-bit target from 64-bit Python. `include/windows_kill.h` holds the version: `_version.py` has it as written (`LIBRARY_VERSION`) and in PEP 440's spelling (`__version__`).

## Code of Conduct

### Our Pledge

In the interest of fostering an open and welcoming environment, we as
contributors and maintainers pledge to making participation in our project and
our community a harassment-free experience for everyone, regardless of age, body
size, disability, ethnicity, gender identity and expression, level of experience,
nationality, personal appearance, race, religion, or sexual identity and
orientation.

### Our Standards

Examples of behavior that contributes to creating a positive environment
include:

* Using welcoming and inclusive language
* Being respectful of differing viewpoints and experiences
* Gracefully accepting constructive criticism
* Focusing on what is best for the community
* Showing empathy towards other community members

Examples of unacceptable behavior by participants include:

* The use of sexualized language or imagery and unwelcome sexual attention or
advances
* Trolling, insulting/derogatory comments, and personal or political attacks
* Public or private harassment
* Publishing others' private information, such as a physical or electronic
  address, without explicit permission
* Other conduct which could reasonably be considered inappropriate in a
  professional setting

### Our Responsibilities

Project maintainers are responsible for clarifying the standards of acceptable
behavior and are expected to take appropriate and fair corrective action in
response to any instances of unacceptable behavior.

Project maintainers have the right and responsibility to remove, edit, or
reject comments, commits, code, wiki edits, issues, and other contributions
that are not aligned to this Code of Conduct, or to ban temporarily or
permanently any contributor for other behaviors that they deem inappropriate,
threatening, offensive, or harmful.

### Scope

This Code of Conduct applies both within project spaces and in public spaces
when an individual is representing the project or its community. Examples of
representing a project or community include using an official project e-mail
address, posting via an official social media account, or acting as an appointed
representative at an online or offline event. Representation of a project may be
further defined and clarified by project maintainers.

### Enforcement

Instances of abusive, harassing, or otherwise unacceptable behavior may be
reported by opening an issue at https://github.com/ElyDotDev/windows-kill/issues.
For a report that shouldn't be public, open an issue that only asks a maintainer
to contact you, without the details. All
complaints will be reviewed and investigated and will result in a response that
is deemed necessary and appropriate to the circumstances. The project team is
obligated to maintain confidentiality with regard to the reporter of an incident.
Further details of specific enforcement policies may be posted separately.

Project maintainers who do not follow or enforce the Code of Conduct in good
faith may face temporary or permanent repercussions as determined by other
members of the project's leadership.

### Attribution

This Code of Conduct is adapted from the [Contributor Covenant][homepage], version 1.4,
available at [http://contributor-covenant.org/version/1/4][version]

[homepage]: http://contributor-covenant.org
[version]: http://contributor-covenant.org/version/1/4/