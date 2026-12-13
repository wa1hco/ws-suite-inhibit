# ws-suite-inhibit

Low-latency TX Inhibit fork of Uwe DG2YCB's [WS Suite](https://sourceforge.net/projects/wsjt-x-improved/).

This tree tracks WS Suite releases from SourceForge. The current import is WS 3.2.1, snapshot 260926. It adds the sole-writer TX Inhibit path: a dedicated UDP thread is the only writer of the RTS/DTR pin, so a KEY agent can hold transmit without aborting the FT8 sequence.

Official WSJT-X betas with the same inhibit work are in the sister repository [wa1hco/wsjtx-inhibit](https://github.com/wa1hco/wsjtx-inhibit).

The upstream changelog remains in [`README`](README).

## Programs

| CMake target | Binary | Role |
|---|---|---|
| `wsjtx` | `ws` | Main program |
| `map65` | `eme65` | EME65, wideband JT65/Q65 |
| `qmap` | `wsmap` | WS-MAP, wideband Q65 monitor |
| `wsjtx_app_version` | `ws_app_version` | Prints the CMake project version |

`ws_app_version -v` reports `WS` plus the numeric version from `project()` in `CMakeLists.txt` (currently `WS 3.2.1`). Release tags add the SourceForge date or beta number and `-inhibit`.

## CI

Pull requests and pushes to `main` build the suite and run CTest on Linux and Windows. The Windows job builds Hamlib 4.7.2 from source because UCRT64 does not package it. The registered tests include `test_qt_helpers`, `test_pin_combiner`, `test_tx_inhibit_thread_priority`, `test_inhibit_status_datagram`, `test_tx_inhibit_logic`, and `test_tx_inhibit_gate`. A missing or failing test fails the job.

macOS is opt-in: label a pull request `full-ci`, or run the macOS workflow by hand. It needs Homebrew `qt@5`.

## Releases

Pushing one of these tags builds an Ubuntu 24.04 `.deb` and a Windows `.exe`. After these workflows are on `main`, a successful tag build is published as a GitHub release.

| Tag | Example |
|---|---|
| Dated SourceForge snapshot | `v3.2.1-261010-inhibit` |
| Beta | `v3.3.0-beta1-inhibit` |
| Release candidate | `v3.3.0-rc1-inhibit` |

Assets:

| File | Package |
|---|---|
| `ws-<label>-linux-amd64.deb` | Debian package. CPack's own name is `ws_<version>_<arch>.deb`; the release build sets the filename so the asset matches the tag. |
| `WS-<label>-win64.exe` | NSIS installer. CPack names it `WS-<version>-<system>`; the release build forces `WS-<label>-win64.exe` and installs under `C:\WS\<label>`. |

`Build Release Candidate` produces the artifacts. `Build and Publish Public Release` attaches them. `Promote Release` can validate or publish a specific candidate run. The newest `*-inhibit` tag is marked Latest. Older inhibit releases stay available and are marked pre-release.

## License

GNU GPL v3, the same as WS Suite (`COPYING`). Not an official WS Suite or WSJT-X release.
