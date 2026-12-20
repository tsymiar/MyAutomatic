<h1 align="center">MyAutomatic</h1>

![MyAutomatic](assets/myautomatic-badge.svg)
[![CMake on multiple platforms](https://github.com/tsymiar/MyAutomatic/actions/workflows/cmake-multi-platform.yml/badge.svg?branch=auto-dev)](https://github.com/tsymiar/MyAutomatic/actions/workflows/cmake-multi-platform.yml)
[![Build Status](https://tsymiar.visualstudio.com/MyAutomatic/_apis/build/status%2Ftsymiar.MyAutomatic?branchName=auto-dev)](https://tsymiar.visualstudio.com/MyAutomatic/_build/latest?definitionId=70&branchName=auto-dev)
[![License](https://img.shields.io/badge/License-Apache%202.0-blue.svg)](https://opensource.org/licenses/Apache-2.0)
[![996.icu](https://img.shields.io/badge/link-996.icu-red.svg)](https://996.icu)

[![C++](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus)](https://isocpp.org) [![CMake](https://img.shields.io/badge/CMake-3.x-064F8C?logo=cmake)](https://cmake.org) [![Qt](https://img.shields.io/badge/Qt-5%20%2F%206-41CD52?logo=qt)](https://www.qt.io) [![OpenGL](https://img.shields.io/badge/OpenGL-GL-5586A4)](https://www.opengl.org) [![SDL2](https://img.shields.io/badge/SDL-2-A1C342)](https://www.libsdl.org) [![FFmpeg](https://img.shields.io/badge/FFmpeg-4.x-007808?logo=ffmpeg)](https://ffmpeg.org) [![libevent](https://img.shields.io/badge/libevent-2.x-4C6EF5)](https://libevent.org) [![libwebsockets](https://img.shields.io/badge/libwebsockets-4.x-4C6EF5)](https://libwebsockets.org) [![SQLite](https://img.shields.io/badge/SQLite-3-003B57?logo=sqlite)](https://www.sqlite.org) [![MySQL](https://img.shields.io/badge/MySQL-client-4479A1?logo=mysql)](https://www.mysql.com) [![gSOAP](https://img.shields.io/badge/gSOAP-2.8-6E7F8D)](https://www.genivia.com) [![RDMA](https://img.shields.io/badge/RDMA-librdmacm-0F7DC2)](https://github.com/linux-rdma/rdma-core) [![Python](https://img.shields.io/badge/Python-3.x-3776AB?logo=python)](https://www.python.org) [![Swift](https://img.shields.io/badge/Swift-5.9-F05138?logo=swift)](https://www.swift.org) [![C#](https://img.shields.io/badge/C%23-.NET-512BD4?logo=dotnet)](https://dotnet.microsoft.com)

> A hands-on playground for **systems code**: instant messaging, a `SOAP` service, an `HTTP`/`WebSocket` server, Linux hardware and kernel drivers, `RDMA`, plus `Qt` / `C#` / `Python` / `Swift` side projects — all driven by one script.

```sh
git clone https://github.com/tsymiar/MyAutomatic.git
```

##### _top-level ⇣⇣⇣_

| Directory | Stack | What lives there |
| :-- | :-- | :-- |
| 🐧 [LinxSrvc](#linxsrvc) | C / C++ / Python / Swift | the main project — services, drivers and tools (see the categories below) |
| 🎮 [QtGames](#qtgames) | `Qt` 5/6 Widgets + `SDL2` + `OpenGL` | one desktop app: a flappy-triangle OpenGL scene, the _Echo Resonance_ puzzle game, and optional WPS embedding |
| 🪟 [WinNTKline](#winntkline) | `C#` / `WPF` / `MFC` / `C++` (**Windows**) | K-line desktop apps and their utility libs; its solution also builds several `LinxSrvc` and `QtGames` projects |
| 🛒 Market | prebuilt `.exe` | demo binaries kept as built (`MarketClient.exe`, `vcredist_x86.exe` + the matching debug CRT) |
| 🧰 toolset | Shell / Python | standalone helpers — `similary.py` (comparison backend, symlinked into the VSCode extension as `similarity.py`), `matkline.py` (multi-source K-line chart — Sina / Eastmoney / Frankfurter USDX quotes, period resampling, candle chart with indicators + crosshair, quote dialog, PNG export), `printmd.py`, `openwebui.sh`, plus cache (`clcache.sh`) / git (`gitfast.sh`) helpers |

Windows-only helpers live at the root: `choose.bat` / `choose.ps1` set the dependency environment variables interactively (`BOOST`, `CEFDIR`, `QTDIR`, `OPENCV`, `OPENSSL`, `ZLIB`, `libPNG`, `SDL2`, …), `clean.bat` deletes every artifact directory, and `MyAutomatic.vbs` / `MyAutomatic.lnk` open `WinNTKline/WinNTKline.sln`.

### 🛠️ Build &amp; test

| Goal | Command |
| :-- | :-- |
| 🏗️ Build everything | `./build.sh all -j` |
| 🧪 Unit tests + `lcov` coverage | `./build.sh test` |
| 🧹 Remove caches and artifacts | `./build.sh clean` |
| 🔨 Build a single CMake sub-project | `./build.sh <dir>` — e.g. `./build.sh lookup` |
| 🎨 Build the Qt desktop app | `./build.sh QtGames/` (any argument starting with `Qt` is handed to `qmake`) |

Except for `test` and `clean`, `./build.sh` creates `bin/`, `gen/`, `out/`
(intermediates) and `kos/` (kernel modules) up front. GitHub Actions
(`.github/workflows/cmake-multi-platform.yml`) runs `all -j`, `QtGames`,
`test`, then `clean` after `./ci/checkout-qt5.sh`; Azure Pipelines
(`azure-pipelines.yml`) uses `QtGames/` instead. Both run on pushes to
`auto-dev`; GitHub Actions also runs on pull requests to that branch.

Static analysis of the whole repository is tracked: [![Codacy Badge](https://app.codacy.com/project/badge/Grade/af21f03e75a14429a74a0ec437d41993)](https://app.codacy.com/gh/tsymiar/MyAutomatic/dashboard?utm_source=gh&utm_medium=referral&utm_content=&utm_campaign=Badge_grade).

Third-party sources sit in `LinxSrvc/3rd/` as submodules ([![googletest](https://img.shields.io/badge/3rd-googletest%20v1.17.0-blue)](https://github.com/google/googletest), [![rdma-core](https://img.shields.io/badge/3rd-rdma--core%20v65.0-blue)](https://github.com/linux-rdma/rdma-core), [![rxe-dev](https://img.shields.io/badge/3rd-rxe--dev%20v3.9-blue)](https://github.com/SoftRoCE/rxe-dev), `json` (declared in `.gitmodules` but not checked out), `lcov`); `./build.sh test` fetches the ones it needs (`librdmacm`/`libverbs`, `libevent`, `libwebsockets`, SQLite, `ffmpeg`, `SDL2` and friends are expected on the host and pulled in by the sub-projects when missing).

---

LinxSrvc
--------

`./build.sh all` runs two independent chains — the top-level `Makefile` chain and the top-level `CMakeLists.txt` chain — so artifacts end up in one of two directories:

| Output | Artifacts |
| :-- | :-- |
| `bin/` (Make chain) | `IM.exe`, `client.exe`, `kaics.exe` (`kaics.cfg`), `gSOAPverify` (`myweb.wsdl`), `pthdtest.exe`, `VideoCapture`, `imgfilesnap.exe`<br>`chstest`, `chigpio`, `mes909`, `pipefifo`, `dirtyhack`, `test_phm2f.exe`, `rdma_verifier.exe`, `rdma_writer.exe`<br>`webevs_serve` (built by `make -C webevs build`, binary copied to `gen/`) |
| `gen/` (CMake chain) | `lookup`, `genSeek`, `libseekUtil.so`, `timeTest` (`time.cfg`), `lookup_test_v2`, `diffs`, `gn1`, `e.g`<br>`mocking_main`, `mocking_client`, `dpsk_chat` (`params.txt`), `video_render` (`check.sh`), `sudoku-*.whl`, `similarity-*.vsix` |
| `kos/` | `chsdev.ko`, `virtexdrv.ko`, `phy_mem.ko` — kernel modules copied there by `hdware` (Linux + kernel headers only) |

A module-by-module walkthrough — build chains, key constants and known
defects — lives in [`architecture.html`][arch-raw]. Click the
button to view the rendered page:
[![architecture walkthrough][arch-badge]][arch-preview]

[arch-badge]: https://img.shields.io/badge/architecture-view-blue
[arch-preview]: https://htmlpreview.github.io/?https://raw.githubusercontent.com/tsymiar/MyAutomatic/auto-dev/LinxSrvc/architecture.html
[arch-raw]: https://raw.githubusercontent.com/tsymiar/MyAutomatic/auto-dev/LinxSrvc/architecture.html

### 💬 Messaging &amp; networking

* **IM.exe | client.exe**

    [_`IM.exe`_](https://raw.githubusercontent.com/tsymiar/MyAutomatic/auto-dev/LinxSrvc/IM/IM.cc) is an `instant-messaging` chat room demo: register, login, send commands, and exchange _a small number_ of messages. It forks a child per connection, listens on `argv[1]` (default `8877`), and `-m` / `-x` print / reset the shared-memory online table; per-connection state is `thread_local`, and defining `THREAD_PER_CONN` swaps the fork-per-connection model for one pthread per connection (capped at `THREAD_NUM` 8).

    _client.exe_ is the chat-room peer with its own menus. Its sources live outside this folder (`WinNTKline/KlineUtil/IM/client.cc` and `WinNTKline/IMclient/imclient.cpp`), so it only builds when that sibling project is checked out too.

* **kaics.exe**

    A _sub-pub_ message queue (_`MQ`_) that can penetrate the intranet — the `KaiTest` CLI linked against `KaiSocket` (`-S` / `-C` / `-BK` / `-SS [topic]` / `-PB [topic] [msg]` / `-TF [topic] [file]`, endpoint from `kaics.cfg`, default `127.0.0.1:9999`). The Makefile route is `make IM Kai client` inside `LinxSrvc/IM`; alternatively `./build.sh IM` uses `IM/CMakeLists.txt` and produces the shared library `libkaics.so` plus the `kaics.exe` CLI. On Windows it is compiled by the `Scadup` project of the WinNTKline solution. More in [its readme](https://github.com/tsymiar/MyAutomatic/blob/auto-dev/LinxSrvc/IM/readme.md).

* **webevs_serve**

    HTTP + WebSocket server built on `libevent` (HTTP) and `libwebsockets` (WS).
    Run `./webevs_serve <http_port> [ws_port]`, or set `WEBEV_WS_PORT` for the
    second port; a non-numeric first argument is treated as a URL and issues a
    single `RequestClient` probe instead. Any `WEBEV_*` setting can also be
    passed inline before the port as `WEBEV_NAME=value` (e.g. `WEBEV_FRONTEND=0
    ./webevs_serve 8080`). `GET /architecture.html` serves the built-in
    architecture page (`WEBEV_ARCH_HTML` overrides its path). The HTTP listener
    also serves a static frontend, taken from another git branch —
    `WEBEV_FRONTEND="branch[:dir]"` (default `gh-pages:./webevs-frontend`,
    `0` disables it), with `WEBEV_REPO` pointing at the repository. It is built
    by `make -C webevs build` (passing `-DAPPOINT_EVENT=/usr/local`); without
    `libevent` no target is produced, and without `libwebsockets` the WS half is
    left out.

* **gSOAPverify**

    A `SOAP` server that verifies logins against the contract in `myweb.wsdl`. One acceptor thread plus 8 workers over a 1024-slot ring of sockets; it daemonizes itself (`fork` + `setsid`), shuts down cleanly on `SIGINT` / `SIGTERM`, and exposes three APIs — `trans`, `get-server-status`, `login-by-key`; of these only `get-server-status` doubles as a plain `HTTP GET` (`?get-server-status@req=ram`), `trans` and `login-by-key` are SOAP-only. MySQL 8 on port `3306` is guarded by a reconnect watchdog, with the password taken from `MYAUTO_MYSQL_PSW`; without the MySQL dev package it still links, but every DB call degrades to a stub.

* **mocking_main | mocking_client**

    [_`UDP`_/_`TCP`_/multicast] throughput tool pair in _C++11_. Both come from the same `socket.cpp`, split by the `CLIENT` macro — useful as a baseline when sizing the `Mac/Transfer` and KaiSocket paths.

* **rdma_writer.exe | rdma_verifier.exe**

    _`RDMA`_ pair on _librdmacm.so_: `rdma_verifier.exe [port] [queue_depth]` =
    **receiving end** (default TCP `12345`, queue depth 5, `1..128`, shares
    buffer `rkey`, verifies the write); `rdma_writer.exe [ip] [port]` =
    **sending end**
    (`IBV_WR_RDMA_WRITE`, default `127.0.0.1:12345`). Start the receiver first.

### 🔍 Search, data generation &amp; code analysis

* **lookup | genSeek | libseekUtil.so | timeTest | lookup_test_v2**

    _lookup_ searches recorded streams with `kmp` / `manacher` (`lookup <filePath> [pattern]`, `-h` for help; a `0x`-prefixed pattern is read as hex, otherwise the default run looks for the longest palindrome). _genSeek_ emits synthetic frames to test with. V1 (`seek/`) builds `libseekUtil.so` by default; V2 (`time/`) builds the `timeTest` executable with `BUILD_TIME_SEEK_LIB=0`. Flipping `BUILD_SEEK_TIME_LIB` / `BUILD_TIME_SEEK_LIB` in the sub-directory `CMakeLists.txt` produces `seek_test` or `libtimeUtil.so` (plain `SET`, so `-D…` on the cmake command has no effect). `_lookup_test_v2_` prefers `libtimeUtil.so`, but falls back to V1 and skips `-DTIMESEEK` when only `libseekUtil.so` exists. Index/query use SQLite in `seek/`; that sub-project auto-installs `libsqlite3-dev` when `apt-get` exists, while `lookup/test` only warns and builds a no-op stub without it. `time/` has no SQLite calls.

* **gn1**

    A _cross-platform_, _big/small endian_, _increasing/decreasing_ binary number generator.

* **diffs**

    Compares differences between two same-named files or directories (CMake target renamed from `analyzing` to **`diffs`**). Similarity is computed after stripping comments and whitespace.

    <img src="assets/diff.png" title="diffs" width="50%" height="auto" />

### 🧵 Concurrency

* **pthdtest.exe**

    A thread pool based on `pthread` (`LinxSrvc/thread/pthdpool`).

### 🔌 Hardware &amp; drivers (`LinxSrvc/hdware/`)

| Tool | What it exercises |
| :-- | :-- |
| chstest | sample client for the `chsdev` character device |
| chigpio | `GPIO` lines |
| mes909 | `ME909S-821`, a Huawei `LTE 4G` module |
| pipefifo | `pipe` / `fifo` samples |
| dirtyhack | the classic DirtyCOW write-up in code form |
| test_phm2f | tiny test for `phy_mem.ko`: `test_phm2f.exe <hex phys_addr> <hex total_size> [hex chunk_size] [max files]` against `/dev/phy_mem_drv`, writing `file0.bin`… (defaults: 1 MiB chunk, 1 file); its ioctls require `CAP_SYS_ADMIN` — run as root |
| VideoCapture | video capture with **v4l2** (Linux only) |
| imgfilesnap | snapshot grabber (Linux only) |

Plus three loadable modules — `chsdev.ko`, `virtexdrv.ko` (same namesake dirs)
and `phy_mem.ko` (`phm2f/`) — each built against
`/lib/modules/$(uname -r)/build` and copied into `../kos`. `virtex`
attempts `sudo insmod` during its build and only prints a warning when not
root (the load may then fail); `chsdev` /
`phm2f` only load on an explicit
`make -C <dir> install`. `rdma/` builds the verifier/writer pair above with
`set_sw-rxe.sh` preparing a SoftRoCE link.

### 🎬 Media &amp; AI

* **video_render**

    A video decode / render demo whose CMakeLists picks one of two paths: on
    Jetson (`aarch64` + `/etc/nv_tegra_release`) it links NVIDIA Multimedia plus
    `DRM`/`EGL`/`GLESv2`/`GStreamer`; elsewhere it uses `ffmpeg` + `SDL2`. On
    non-Jetson kernels ≥ `6.8` the config selects `mock/mock.c` and then returns
    early, so **no `video_render` target is emitted** (currently a build gap).
    Dependency auto-install has a condition reversal in `media/CMakeLists.txt`:
    the install branch runs when `ffmpeg` is found and is skipped when missing.
    Without `SDL2` the target is skipped. `check.sh` lands in _gen_ next to
    the binary (when one is produced).

* **dpsk_chat**

    A mini chat tool built on the _`DeepSeek`_ API. Export `DPSK_API_KEY` before launching — otherwise it prints a notice and exits (`dpsk/CurlReqs.cpp`). ⚠️ Key-value pairs such as model or stream live in `params.txt`, which must sit in the working directory (a copy lands in _gen_).

    <img src="assets/dpsk.jpg" title="DeepSeek" onclick="javascript:location.href='https://www.deepseek.com'" width="70%" height="auto" />

### 📦 Projects outside the top-level CMake chain

Mac/Transfer, `pyex` and `vs-extension` are still triggered by `./build.sh all`
through the Make chain; the rest are standalone.

| Project | What it is | How to build / run |
| :-- | :-- | :-- |
| [Mac/Transfer](LinxSrvc/Mac/Transfer/README.md) | macOS `SwiftUI` client over a C++17 `FTF` transfer engine (`Sources/FileTransferCore`), one 64-byte big-endian header, port `8800`; plus a `KCP`-over-UDP LAN chat stack (UDP discovery `39001` / chat `39000`, text / compressed-image / voice-memo bubbles with ACK-retry, peer-capped sessions, truncated packets dropped) — the same protocol is implemented by the Android `Device2Device` client (`app/src/main/cpp/socket/LanMessenger`), so phone ↔ Mac chat directly; tabs: Server / Client / Chat / History | needs macOS 13 + Swift 5.9: `./build_app.sh` produces `FileTransferMac.app` (plain `swift build` also works) |
| cyber | `LoRA` fine-tuning pipeline (`PEFT`, 4-bit capable) over chat exports: `import_chat.py` (txt/csv/json + optional OCR) → `prepare_data.py` → `llm_train.py` → `inference.py`; `training.sh` drives the one-shot stages; `ollama_to_hf.py` converts Ollama/GGUF ↔ HF (`--to-ollama` for the reverse) | `pip install -r LinxSrvc/cyber/requirements.txt`, then the scripts under `cyber/scripts` — see [its readme](LinxSrvc/cyber/readme.md) |
| trade | single-file quantitative system (`dual_ma_strategy.py` + `strategy.yaml`): market feeds with token-free Sina fallback, `simulated` / CTP / QMT / REST broker gateways, account-field mapping, MA/RSI/MACD/ATR, risk control, Backtrader backtest, an optional TensorFlow LSTM predictor (falls back to a placeholder when absent), Greeks and a `Rich` dashboard | `pip install -r trade/requirements.txt`, then `python trade/dual_ma_strategy.py` |
| vs-extension | VSCode "Files Comparison" extension (`src/extension.ts`), multi-select aware, with folder pickers, last-pair reuse, a keybinding/icon and a 4-stat summary view; the Python backend is symlinked in as `scripts/similarity.py` → `../../../toolset/similary.py` | `make.sh` inside the folder (also reachable via `make -C LinxSrvc/vs-extension`), packages `similarity-*.vsix` into _gen_ |
| pyex | the `sudoku` CPython C extension, built from `extend.c` + `sudoku.c` | `./make.sh` (PEP 668 aware `python -m build`), wheel into _gen_ |
| test | `GoogleTest` + `lcov` harness, depends on `3rd/googletest` and the shared `LinxSrvc/include/Utils.h` | `./build.sh test` (or `./test.sh` inside the folder — it is not part of the top-level build) |
| shell | ops helpers: `x64mk/` builds an amd64 APK under QEMU (`env.sh` is pure configuration, overridable by `env.local`), `expect/` automates logins and `shadowsocks.sh` bootstraps a proxy — both keep credentials as in-file placeholders, so keep them private, `blobs.sh` cleans up `.prototxt` files, `gitbase.sh` rewrites git history (token inside the URL), `cudaturch` installs PyTorch nightly, `del_mac_icon.sh` / `sign_gdb.sh` are macOS helpers (codesigning `gdb`), plus the Windows launchers `StartProcess.bat` / `RunsAutomaticly.vbs` | run each script directly |

QtGames
-------

One Qt Widgets desktop app ([_`QtGames`_](https://github.com/tsymiar/MyAutomatic/tree/auto-dev/QtGames)) mixing `Qt` 5/6, `SDL2` and `OpenGL`, split into:

| Directory | What it holds |
| :-- | :-- |
| `app/` | entry point and main window; `--flappy` renders the flappy-triangle scene, `--echo` opens _Echo Resonance_ (on by default in the qmake build), `--office` the WPS view (`CONFIG+=wps_support`) — mode flags are mutually exclusive (first one wins); no flag prints usage |
| `engine/` | `OglMaterial` (the QGLWidget base) and `OglImgShow` for image rendering |
| `echo_resonance/` | the narrative puzzle game — echo fragments, deduction board, `AudioScene` chapter recap, spectrum-fingerprint & silence-tendency meters, floating morse text, mouse-wheel / `Esc` controls and its audio layer (falls back to visual cues without `Qt Multimedia`) |
| `office/` | WPS embedding UI, compiled only when the WPS SDK is available |
| `wpsapi/`, `third_party/wps_sdk/` | vendored Kingsoft WPS headers used by `office/` |
| `resources/` | icons and `.ui` resources |

Use [_mkallcase.sh_](https://github.com/tsymiar/MyAutomatic/blob/auto-dev/QtGames/mkallcase.sh) (`qmake` → `make`, degrading to CMake when no `qmake` slot is found; `install` pulls the apt dependencies) — or `./build.sh QtGames/` from the repository root, which is what CI does. Both place the binary in `QtGames/build/`. Linux needs Qt + `SDL2` (+`_image`/`_ttf`), `libpng`, `freeglut3` and OpenGL; `-DK_LINE=ON` / `-DENABLE_OFFICE=ON` switch the optional parts back on. On Windows use `QtGames.vcxproj`.

WinNTKline
----------

##### [Microsoft .NET Framework 3.5](https://aka.ms/msbuild/developerpacks) is needed to compile WinNTKline

| Project | What it is |
| :-- | :-- |
| CvMlwk | _`OpenCV`_ and some _`Machine Learning`_ learning cases |
| KlineUtil | utils for `cef-browser`, security libs, drawing _K-line_ with GL, simulating `CTP`, etc. |
| IMclient | the Windows chat-room peer that `client.exe` is built from |
| Scadup | the Windows counterpart of `kaics.exe` — compiles `../../LinxSrvc/IM/KaiSocket.cc` + `KaiTest.cxx` |
| MFCKline | the `MFC` dialog flavour of the K-line client (login / register / log windows, OpenGL drawing) |
| WPFKline | a K-line application using _`C#`_ |
| TestUtils | test cases for the _KlineUtil_ interfaces |

The solution is wider than this folder: it also references `LinxSrvc` projects (`IM`, `gSOAPverify`, `hdware`, `webevs`, `thread`) and `QtGames/QtGames.vcxproj`, all grouped under the `Linux` / `Mix` / `K-line` solution folders.

Market
------

Prebuilt demo binaries kept as they were produced; the impact of one of them:

<img src="assets/impact.png" title="impact" height="80%" width="80%" align="middle" />

---

![stack](assets/stack.svg)
