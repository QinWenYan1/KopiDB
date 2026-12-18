# KopiDB SDK 打包与维护

从 v0.2.0 起，C++ SDK 和 Python wheel 共用一个版本号、同一份源码和一次 GitHub Release。两个包均面向 **macOS arm64**，Python wheel 需要标准 **CPython 3.13**。[PyPI 0.2.0](https://pypi.org/project/kopidb/0.2.0/) 与 [GitHub v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 提供同一份 `macosx_15_0_arm64` wheel。应用接入见[使用手册](usage.md)，下载后可直接跳到[校验步骤](#verify-download)。

[从源码构建 wheel](#python-wheel) · [发布 GitHub Release](#github-release) · [将已有 wheel 发布到 PyPI](#pypi-publish)

## 📦 构建两个发布包

以 v0.2.0 为例。先确认 [xmake.lua](../xmake.lua#L3) 的 `set_version` 与 [pyproject.toml](../sdk/kopidb/pyproject.toml#L7) 的 `project.version` 一致。以下命令用于新构建。在仓库根目录执行，使用空目录，避免覆盖任何已验收的文件。0.2.0 已发布，无需重复上传。

```bash
mkdir -p dist
out=$(mktemp -d "$PWD/dist/build.XXXXXXXX") &&
  ./scripts/package_cpp.sh "$out" &&
  ./sdk/build_python_sdk.sh "$out"
```

| 需要的附件 | 生成方式 | 检查重点 |
| --- | --- | --- |
| `kopidb-0.2.0-macos-arm64.tar.gz` | C++ 打包脚本 | 头文件、共享库、Xmake 和 CMake 接入配置、许可、`BUILD-INFO.txt` |
| `kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl` | Python 打包脚本 | 解释器与平台标签、包内引擎和 Python 扩展、类型声明、许可 |

两个脚本都会读取当前工作树，包括尚未提交的源码。Python 脚本会在临时目录再次构建 C++ 引擎，结束时只保留 wheel。需要两个发布包时，两条命令都要执行。记录对应的提交，在两次构建之间保持输入一致。

新构建由 [C++ 打包脚本](../scripts/package_cpp.sh) 向 Xmake 指定 `--target_minver=15.0` 并核对共享库中的 `minos`。Python 扩展从 `BUILD-INFO.txt` 继承实测值。调整目标前先核对 PyPI 支持的主版本，再复核两个二进制。原 v0.2.0 C++ 发布包仍是 18.0 部署目标，此次只补发 Python 包。

发布说明按实际 wheel 文件名和 C++ 包中的 `BUILD-INFO.txt` 填写。完成两端的独立安装验证后，再[生成两个校验文件并发布](#github-release)。

<a id="python-wheel"></a>

## 🐍 Python wheel 的构建与验证

在 Apple Silicon Mac 上准备标准 CPython 3.13 及 C++ SDK 所需构建工具，从仓库运行 `./sdk/build_python_sdk.sh`。可用 `PYTHON=/path/to/python3.13` 选择解释器。pip 会在隔离构建环境安装 setuptools 和 pybind11。

1. [构建脚本](../sdk/build_python_sdk.sh) 调用 C++ 打包流程，从临时 SDK 中取出配套头文件、Release 引擎及许可证。
2. [Python 包配置](../sdk/kopidb/pyproject.toml)给出 SDK 版本和构建依赖。[扩展构建](../sdk/kopidb/setup.py)使用选定解释器的头文件编译绑定。扩展通过 `@loader_path` 加载同目录的引擎。
3. [产物检查](../packaging/python/check_wheel.py)先检查 macOS 主版本是否在已核对的 PyPI 平台列表中，再核对 wheel 文件名、内部标签、两个二进制的架构和最低系统版本、依赖路径及许可证。通过后将 wheel 放入指定目录，默认是 `dist/`。
4. 将该 wheel 和 [SDK 测试](../sdk/test_sdk.py) 复制到仓库外的空目录。进入这个目录，用全新的虚拟环境离线安装。示例假设目录内只有一个受测 wheel。

```bash
unset PYTHONPATH DYLD_LIBRARY_PATH DYLD_FALLBACK_LIBRARY_PATH
python3.13 -m venv .venv
.venv/bin/python -m pip install --no-index --no-deps ./kopidb-0.2.0-*.whl
.venv/bin/python -c 'import kopidb; print(kopidb.__file__)'
.venv/bin/python test_sdk.py -v
```

确认包路径位于新虚拟环境中，原生扩展加载随 wheel 分发的引擎。运行[首页示例](../README.md#python-sdk)，并在两个独立进程中验证手动和 `with` 事务的提交、回滚及重开结果。

## C++ SDK 文件分工

| 文件 | 职责 |
| --- | --- |
| [根 xmake.lua](../xmake.lua) | 构建引擎、测试和示例；`kopidb_shared` 生成共享库，`on_install` 组织 SDK 安装目录。 |
| [scripts/package_cpp.sh](../scripts/package_cpp.sh) | 创建源码快照，调用构建与安装，补齐版本、许可和构建信息，检查并压缩产物。 |
| [packaging/cpp/xmake.lua](../packaging/cpp/xmake.lua) | 供使用者导入预编译库，公开传递头文件、链接和运行路径等配置。 |
| [packaging/cpp/KopiDBConfig.cmake](../packaging/cpp/KopiDBConfig.cmake) | 供使用者通过 `find_package(KopiDB CONFIG REQUIRED)` 获得 `KopiDB::KopiDB` 导入目标。 |
| [packaging/cpp/README.md](../packaging/cpp/README.md) | 随 SDK 分发的接入说明，由打包脚本复制为包内 `README.md`。 |

两份 SDK 接入配置都不编译数据库源码。引擎的构建入口仍是根 Xmake 配置，SDK 中的 CMake 配置并不意味着仓库另有一套 CMake 引擎构建流程。安装时必须复制 `packaging/cpp/xmake.lua`，不能用同名的根配置替代。

## 从源码到发布附件

```text
当前工作树 → 临时源码快照 → Release 共享库 → SDK 安装目录
           → 补版本、许可和 BUILD-INFO → 临时压缩包 → 正式 .tar.gz
```

在仓库根目录执行：

```bash
./scripts/package_cpp.sh                  # 默认输出到 dist/
./scripts/package_cpp.sh "./release files" # 也可指定带空格的输出目录
```

脚本从自身位置查找仓库，因此也可以在其他工作目录调用。传入相对输出目录时，路径相对于调用者的工作目录。运行前需要 Xmake、`rsync`、`tar`、`lipo`、`otool` 和 `xcrun` 等构建及检查工具。

1. **复制输入。** 脚本复制当前工作树的构建输入，包含尚未提交的改动；不使用 `git archive`。临时副本不会复用仓库的 `build/`、`.xmake` 或旧 Python SDK 二进制，因此不会切换原仓库的构建模式。它仍会使用 Xmake 管理的工具链与依赖，这不是完全离线、无缓存的构建。
2. **构建与读取元信息。** 在副本执行 `xmake f -y -p macosx -a arm64 -m release` 和 `xmake build -y kopidb_shared`。临时 Lua 脚本通过 Xmake 查询项目版本、编译器和该目标实际使用的依赖。
3. **安装与补齐文件。** `xmake install -o <安装目录> kopidb_shared` 触发根配置的 `on_install`，复制项目头文件、当前构建的共享库及两份接入配置。打包脚本再补入项目许可、依赖许可、包内说明和 `BUILD-INFO.txt`。
4. **检查与压缩。** 脚本检查必要文件、arm64 架构、动态库依赖及最低 macOS 标签，然后压缩并读取归档目录。全部成功后，将临时归档替换为正式文件。

发布前应确认工作树内容与准备发布的提交一致。构建使用本次复制的输入，脚本不会自动提交改动、创建版本标签或发布 GitHub Release。

## 包内布局与单入口头文件

```text
kopidb-<版本>-macos-arm64/
├── include/kopidb/        # 项目头文件及入口依赖的其他头文件
├── lib/libkopidb.so       # 已编译的 macOS 共享库
├── xmake.lua             # SDK 接入配置
├── KopiDBConfig.cmake    # SDK 接入配置
├── README.md
├── LICENSE
├── licenses/             # 第三方依赖许可
└── BUILD-INFO.txt
```

当前 macOS 产物也使用 `.so` 后缀；它是共享库，不应仅根据后缀推断二进制平台。包名为 `kopidb-<版本>-macos-arm64.tar.gz`，版本来自根配置的 `set_version`，不在脚本内重复维护。

使用者只需要写一个 KopiDB 入口：

```cpp
#include <lsm/engine.h>
```

接入配置会把 `include/kopidb` 加入头文件搜索路径。这个入口继续包含其他项目头文件，因此应保留完整 `include/` 目录。“一个 include”不代表单文件分发或 header-only：程序仍需链接 `libkopidb.so`，运行时也需要找到它。

Xmake 使用者在项目中 `includes("SDK目录")`，再为程序目标添加 `add_deps("kopidb")`；SDK 的 `kopidb` 是只传播配置的 `phony` 目标。CMake 使用者通过 `KopiDB_DIR` 指向 SDK 根目录，查找包后链接 `KopiDB::KopiDB`；该目标是 `SHARED IMPORTED`。两种方式都只编译使用者自己的源文件。

## 路径、运行时查找与语言标准

SDK 不写死维护者的安装前缀：Xmake 从 `os.scriptdir()` 定位自身，CMake 从 `CMAKE_CURRENT_LIST_DIR` 定位自身，然后拼出 `include/kopidb` 和 `lib`。整个 SDK 换一个解压位置后，可以重新配置并构建用户项目。

链接器能找到库，并不代表程序启动时能找到库。当前 macOS 库的 install name 是 `@rpath/libkopidb.so`；Xmake 接入配置显式传递 SDK 库目录的 rpath，CMake 根据导入库位置生成构建运行路径。这样构建出的程序可直接运行，无需依赖开发机的 `DYLD_LIBRARY_PATH`。

这些路径依据配置时的 SDK 位置生成，并非保证已编译的程序可随 SDK 任意移动。移动 SDK 后应重新配置和链接；发布应用自身时也要安排其共享库位置和运行路径。

Xmake 配置保留了针对 **3.1.0** 实测行为的处理，维护时不要只因写法特殊就删除：

- 库目录通过 `add_linkdirs` 传递，库名通过 `add_links("kopidb")` 传递，避免完整库文件路径中的空格被拆开。
- 无空白字符的目录使用 `add_rpathdirs`。路径含空白字符时，3.1.0 的 rpath 自动探测可能拆开路径、漏掉运行路径，因此改用 `-Xlinker` 参数组，把整个目录作为独立参数保留。
- 参数同时加入 `ldflags` 和 `shflags`，分别覆盖可执行目标和共享库目标；`force = true` 跳过失败的参数探测，`expand = false` 保持参数组。
- 参数组后额外的空字符串会被忽略，但能避开 3.1.0 对单组参数的解包问题。移除它时，第一个消费目标可能正常，后续目标却丢失参数，所以验收必须包含多个消费目标。

C++ 标准同样属于接入配置：CMake 的 `cxx_std_20` 表示至少需要 C++20；Xmake 3.1.0 的公开 `set_languages("c++20")` 会将依赖它的目标固定为 C++20，不能承诺保留使用者指定的更高标准。这些要求只传给使用 KopiDB 的目标，不修改无依赖目标的全局配置。线程依赖也由配置传递，分别使用 `pthread` 和 `Threads::Threads`。

## 版本、许可与构建信息

`BUILD-INFO.txt` 记录项目版本、平台、Release 模式、C++ 标准、编译器及其版本、实际依赖版本、构建主机 macOS、Apple SDK、共享库最低 macOS 标签和动态依赖。最低系统标签来自生成的库，发布说明应以该包记录为准；它不能代替在相应系统上实际运行的兼容性验证。

许可文件与本次构建使用的依赖配套：

- 项目 `LICENSE` 复制到包根目录。
- `toml11` 的完整 MIT 许可从实际安装的 `toml.hpp` 提取。
- `spdlog` 的完整许可使用仓库内[已核对的许可文本](../packaging/cpp/licenses/spdlog-LICENSE)；升级版本时需重新核对。
- 使用 spdlog 内置 fmt 时，从实际安装目录复制 `fmt.license.rst`，并从头文件读取 fmt 版本。

收集范围来自 `kopidb_shared` 的实际包依赖，不把测试的 gtest 或 Python 绑定的 pybind11 算入 C++ SDK 分发内容。脚本遇到未知依赖、声明的许可证类型变化或新增传递库依赖会停止，维护者需先补齐收集规则。动态依赖检查也会拒绝未打包的额外动态库，避免把依赖开发机绝对路径的产物发布出去。

<a id="cpp-validation"></a>

## 失败处理与维护验收

源码副本、安装树和中间文件放在本次创建的临时工作目录。待发布归档则先写入最终输出目录中的临时文件，确保最终替换在同一文件系统内完成；`tar` 写入及目录读取成功后，才通过 `mv` 替换同名正式归档。

正式归档替换前发生失败或捕获到中断信号时，退出清理只删除本次临时工作目录和临时归档，保留上一次成功生成的正式包。归档清单可读只是打包检查，不能代替消费者运行验收。

改动打包流程或准备发布时，至少检查：

- [ ] 版本、包名、说明与待发布提交一致；最终附件由当前输入重新生成。
- [ ] 解压检查头文件、库、接入配置、许可和 `BUILD-INFO.txt`，没有混入构建缓存或旧二进制。
- [ ] 用真实压缩包建立独立 CMake 和 Xmake 用户项目，只编译自己的源文件；核对实际头文件及加载库均来自解压目录。
- [ ] 从新位置及带空格目录接入，覆盖多个可执行目标、共享库目标和无依赖目标；清除动态库搜索环境变量后直接运行。
- [ ] 验证 CRUD、事务提交与回滚、批量操作、有序遍历及跨进程重开；普通模式与启用 WiscKey 的模式分别检查。
- [ ] 修改失败处理时注入归档写入失败，确认旧包内容未变、临时归档和工作目录已清理。

<a id="github-release"></a>

## 🚀 GitHub Release 联合发布

### 🔐 为已验收的包生成校验文件

确保每种格式只有一份受测产物。下面的命令沿用本次新构建的 `out`，在该目录中生成校验文件，记录的文件名不带本机路径。

```bash
(
  set -e
  cd "${out:?请先指定本次验收通过的构建目录}"
  set -- kopidb-0.2.0-macos-arm64.tar.gz kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl
  [ "$#" -eq 2 ] && [ -f "$1" ] && [ -f "$2" ] || exit 1
  for file in "$@"; do
    shasum -a 256 "$file" > "$file.sha256"
    shasum -a 256 -c "$file.sha256"
  done
)
```

**生成校验文件后，保留这两份已验收的原文件。** 即使源码和版本号没有变化，重新打包也可能改变压缩包的字节内容。如果替换任何一个包，须重新验证该包、生成对应校验文件并同步更新发布说明中的校验值。

### 🏷️ 新版联合发布

1. 由维护者提交并推送源码和文档。核对标签 `v0.2.0` 指向与上述打包输入一致的提交。
2. 在 [GitHub Releases](https://github.com/QinWenYan1/KopiDB/releases) 创建一份草稿。填写两端的升级要点、平台要求、安装入口和实际测试环境。
3. 同时上传 **`.tar.gz`、`.tar.gz.sha256`、`.whl`、`.whl.sha256`**。GitHub 自动生成的 Source code 归档仅含源码。核对草稿中的文件名和校验值后由维护者发布。
4. 从发布页将四个附件下载到一个新目录，按下节核验。把两个包的 SHA-256 与发布前保存的值逐一比较，再用下载的包运行双语首页示例。确认无误后更新 C++ 下载入口和 Python 的 GitHub 直链。按包名安装的入口须等 [PyPI 复核](#pypi-publish)通过后再更新。

### 🐍 v0.2.0 补发 Python wheel

[v0.2.0 Release](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 保留了原标签和四个附件，另补发了 `macosx_15_0_arm64` wheel 及其校验文件。原 18.0 包仅供历史链接使用。两个渠道的 15.0 wheel 已重新下载并逐字节比对，均为 631625 字节，SHA-256 为 `4c5f05606d41cacfc3a35e8c34b7ccc42b62b7b0b4f9b7813c8b832668ed1f96`。

<a id="verify-download"></a>

### ✅ 校验下载的 SDK

把所需的包和同一版本的同名 `.sha256` 文件放在一起。在仅包含本次下载文件的目录中执行以下命令。只使用一种 SDK 时，下载该包和对应校验文件即可。

```bash
shasum -a 256 -c ./kopidb-*.sha256
```

确认每个包都显示 `OK` 后再使用。若显示 `FAILED`，请停止安装并检查附件是否来自同一次发布。不要用自行生成的校验文件替代发布方提供的文件。

发布操作详见 [GitHub 发布说明](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository)。`dist/` 是本地输出目录，发布包无需提交到 Git 仓库。

<a id="pypi-publish"></a>

## 🐍 将已有 wheel 发布到 PyPI

> **请勿向 PyPI 上传 v0.2.0 的原始 `macosx_18_0_arm64` 文件。** 该文件在构建主机可安装，但 18 不在 [PyPI 接受的 macOS 版本列表](https://github.com/pypi/warehouse/blob/84aa1bb72ef968ef4a54b2025cada8bd0ccbf601/warehouse/utils/wheel.py#L157-L166)中。引擎与 Python 扩展均需按有效部署目标重新编译，不能只修改文件名。

以下步骤供维护者在仓库根目录执行。先核对 [PyPI 的平台标签检查](https://github.com/pypi/warehouse/blob/84aa1bb72ef968ef4a54b2025cada8bd0ccbf601/warehouse/forklift/legacy.py#L1496-L1522)。两个渠道分发同一份受测文件，各自使用相同的 SHA-256。

### 1. 🔍 准备与检查

发布工具使用独立环境，首次使用时执行以下两行。已有可用的 Twine 环境时跳过。

```bash
python3.13 -m venv .cache/pypi-tools
.cache/pypi-tools/bin/python -m pip install twine
```

先用 `check_wheel.py` 检查包内原生库、平台标签和许可，再用 `twine check` 检查项目说明，完成[独立安装测试](#python-wheel)。下方用 0.2.0 演示只读检查。发布新版本时，把 `wheel` 换成该次受测文件路径。

```bash
wheel=dist/pypi-candidate/kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl
python3.13 packaging/python/check_wheel.py "$wheel" 15.0 &&
  .cache/pypi-tools/bin/python -m twine check "$wheel"
```

v0.2.0 的两个已知警告都与项目长描述有关。其他错误或新增警告需先核实。首次发布还需核对[项目名称](https://docs.pypi.org/project-management/choosing-a-name/)，公开查询返回 404 仍可能遇到名称限制。

### 2. 🔐 由维护者手动上传

1. 在 [PyPI 账号设置](https://pypi.org/manage/account/) 验证邮箱，启用[双重验证](https://docs.pypi.org/your-account/two-factor-authentication/)，妥善保存恢复码。
2. 准备好上传时再[创建 API Token](https://docs.pypi.org/publishing/publishing-to-pypi/#using-an-api-token)。首次创建项目时使用临时账号级令牌。已有项目时仅授权对应项目。
3. 下面的模板会上传到正式 PyPI。填写新版本的受测文件路径和验收摘要。只有校验通过才会上传指定的一个 wheel。在 Twine 的隐藏输入提示中粘贴带 `pypi-` 前缀的完整令牌。勿将令牌放入命令行、仓库或聊天。
4. 确认上传成功后，在 [API tokens](https://pypi.org/manage/account/#api-tokens) 按名称和最近使用时间找到临时令牌，依次点击 **Options → Remove token → Remove API token**。按提示完成验证，刷新后确认临时令牌已从列表消失。

```bash
wheel='<新版本的受测 wheel 路径>'
expected='<发布前记录的 SHA-256>'
printf '%s  %s\n' "$expected" "$wheel" | shasum -a 256 -c - &&
  .cache/pypi-tools/bin/python -m twine upload --verbose --repository-url https://upload.pypi.org/legacy/ "$wheel"
```

如果名称冲突、文件已存在或网络中断，先核实项目归属和线上文件状态。避免重复上传或覆盖本地受测文件。排错时只分享已脱敏的服务器错误原因，勿发送整份详细日志。

### 3. ✅ 复核公开安装

核对 PyPI 项目归属及[版本接口](https://pypi.org/pypi/kopidb/0.2.0/json)中的文件名、平台和 SHA-256。分别下载 PyPI 与 GitHub 的同名文件，用 `cmp` 比较文件内容。发现差异立即停止。

将 [SDK 测试](../sdk/test_sdk.py) 复制到仓库外的空目录。进入该目录，用全新的虚拟环境验证用户按包名安装的结果。

```bash
python3.13 -m venv .venv
PIP_CONFIG_FILE=/dev/null .venv/bin/python -I -m pip --isolated install \
  --index-url https://pypi.org/simple --no-cache-dir --report report.json kopidb
```

核对 `report.json` 中的版本、下载地址和 SHA-256，确认来自 PyPI，且与本次受测文件相同。再执行 `.venv/bin/python -I test_sdk.py -v`，运行双语首页示例并重开数据库核对数据。全部通过后更新首页的安装命令和版本徽章，在使用手册中保留 GitHub 直链与离线步骤。

[使用手册](usage.md#download-and-use) · [包内说明](../packaging/cpp/README.md) · [返回项目首页](../README.md#tools-and-docs)
