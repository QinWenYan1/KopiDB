# KopiDB 当前计划

## Python SDK 首次发布到 PyPI · 2026-12-18

**已完成**　2026-12-18 [KopiDB 0.2.0 已发布](https://pypi.org/project/kopidb/0.2.0/)，官方索引安装和回归验证通过。维护者已确认撤销临时令牌。4 个阶段共 10 项全部完成。

**目标**　在支持的 Apple Silicon Mac 的标准 arm64 CPython 3.13 虚拟环境中，使用者从官方 PyPI 执行 `pip install kopidb` 即可运行首页示例。

**补发方案**　保留 [GitHub v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 原始四个附件。因[平台标签问题 A27](AUDIT.md#a27)，在原 Release 中增加 15.0 目标的 wheel 与校验文件。正文推荐新包，18.0 包保留供旧链接使用，PyPI 只上传同一份 15.0 文件。

- 原包 `dist/v0.2.0/kopidb-0.2.0-cp313-cp313-macosx_18_0_arm64.whl` 仅作历史对照，SHA-256 为 `076d3834950aa96b3c7a3dd9f0cd79a1b367e177eb10b695671905f7e0bc2ce0`。
- [GitHub 已验证的新包](https://github.com/QinWenYan1/KopiDB/releases/download/v0.2.0/kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl) 对应本机 `dist/pypi-candidate/kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl`，共 631625 字节，SHA-256 为 `4c5f05606d41cacfc3a35e8c34b7ccc42b62b7b0b4f9b7813c8b832668ed1f96`。
- [上一轮 SDK 联合发布计划与验收证据（33/33）](https://github.com/QinWenYan1/KopiDB/blob/614b194657db750ca41a2c6a3971ccfbf1fe79c0/agent/PLAN.md#执行记录) · [本轮分工与后续安排](STATE.md#next-work)

**分工**　助手准备环境、检查产物、复核公开下载及维护文档。维护者自行管理 PyPI 账号和凭据，在本机执行上传及 Git 操作。预计 20～40 分钟，取决于账号准备、网络和包名审核情况。

| 阶段 | 任务与改动 | 验收标准 | 状态 |
| --- | --- | --- | --- |
| ① 发布准备 | 核对包名、已有 wheel 及独立环境中的测试 | 已查公开索引，包与 GitHub 一致，25 项 SDK 测试通过 | 已完成 |
| ② 配置 PyPI | 本地准备 Twine，维护者完成账号及令牌设置 | 已验证邮箱、启用双重验证并备妥临时令牌 | 已完成 |
| ③ 正式发布 | 补发 GitHub 附件，上传相同 wheel 到 PyPI，再按包名安装 | 两端文件和安装来源一致，线上安装后通过 25 项测试及双语示例，临时令牌已撤销 | 已完成 |
| ④ 文档收尾 | 切换双语首页，保留 GitHub 安装方式，记录发布流程 | 首页命令可复制运行，徽章、手册、维护说明及发布记录一致 | 已完成 |

<!-- plan-progress: Python SDK 首次发布到 PyPI -->

### ① 发布准备

- [x] **1.1** 查询 [PyPI 公开项目接口](https://pypi.org/pypi/kopidb/json)，核对[包名规则](https://docs.pypi.org/project-management/choosing-a-name/)。若发现来源不明的同名项目，停止发布和按名安装。
- [x] **1.2** 对指定文件运行 [check_wheel.py](../packaging/python/check_wheel.py) 和 `twine check`，核对包名、版本、平台标签、原生库、许可证和 SHA-256。
- [x] **1.3** 在仓库外新建虚拟环境，离线安装该 wheel，确认加载来源，执行 [SDK 测试](../sdk/test_sdk.py) 与中英文首页的读写、事务和重开示例。

### ② 配置 PyPI

- [x] **2.1** 维护者在 [PyPI 账号设置](https://pypi.org/manage/account/) 验证邮箱，启用双重验证，妥善保存恢复码。
- [x] **2.2** 助手准备独立 Twine 环境。维护者临近上传时创建临时账户级 API Token，仅在本机的 Twine 隐藏提示中输入。只需确认已就绪。

### ③ 正式发布

- [x] **3.1** GitHub 六个附件和下载表已验收，维护者上传 PyPI 收到 HTTP 200，并已确认撤销首次发布的临时令牌。
- [x] **3.2** 复核 PyPI 项目和版本接口。确认文件名、平台、版本、大小与 SHA-256，再独立下载并比对实际字节。
- [x] **3.3** 在仓库外新建标准 CPython 3.13 虚拟环境，仅使用官方 PyPI、禁用缓存，按包名安装。核对安装报告中的下载 URL、摘要、安装路径及版本。验证 CRUD、事务提交和回滚、持久化、双语首页示例及 25 项 SDK 测试。

### ④ 文档收尾

- [x] **4.1** 线上验收通过后同步[中文首页](../README.md#python-sdk)和[英文首页](../README.en.md#python-sdk)，添加 PyPI 版本徽章，将快速安装改为 `pip install kopidb`，保留平台限制。
- [x] **4.2** 更新[使用手册](../docs/usage.md#python-install)，保留 GitHub 直链、校验及离线安装。复核[打包与发布说明](../docs/packaging.md#pypi-publish)和文档链接，记录实际发布结果，更新 STATE。

<!-- /plan-progress -->

## 执行记录

2026-12-18 **PyPI 发布及线上验收通过。** 维护者使用 Twine 和 API Token 上传成功，随后确认已删除临时账号级令牌。撤销状态依据维护者反馈记录。

- [PyPI 版本接口](https://pypi.org/pypi/kopidb/0.2.0/json) 和 [安装索引](https://pypi.org/simple/kopidb/) 均列出同一份 15.0 wheel。分别从 PyPI 和 GitHub 重新下载，`cmp` 确认两端与本地文件逐字节相同，大小和 SHA-256 均符合上方记录。项目网页返回浏览器验证页，未检查页面排版。
- 使用标准 CPython 3.13.1、macOS 27.2 arm64，在仓库外空虚拟环境中禁用缓存，仅指定官方索引并执行 `pip install kopidb`。pip 24.3.1 的安装报告确认下载来自 `files.pythonhosted.org`，版本 0.2.0，摘要一致，安装路径属于新环境，`pip check` 通过。
- 对线上安装的包运行 `python -I test_sdk.py -v`，25/25 通过。双语首页的基础示例、事务示例和跨进程重开共 4 组通过。使用手册的 3 段 Python 示例均运行成功。
- 双语首页、使用手册、打包说明的 116 个本地链接检查通过。24 段命令通过 Bash 和 Zsh 语法检查。[徽章](https://img.shields.io/pypi/v/kopidb.svg) 实际返回 v0.2.0。保留 GitHub 校验直链及离线安装。
- 补充验证了两种无需激活环境的运行方式。在独立临时目录中，直接调用 `.venv/bin/python demo.py`，以及用 `pip install --target` 将包安装在脚本旁后调用非虚拟环境的 `python3.13 demo.py`，均成功写入并读回 `Alice`。未修改全局 Python。

### 发布前记录

2026-12-18 **3.1 GitHub 补发通过。** [v0.2.0 发布页](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 的正文与本地新版说明一致。六个附件的 SHA-256 与本地逐一匹配，原四个文件保留。Python 下载表指向 15.0 wheel 和校验文件。已从公开直链重新下载两份新增附件，均与候选文件逐字节一致，`shasum -a 256 -c` 与平台检查通过。

发布页离线安装命令、独立环境的 25/25 项 SDK 测试、中英文首页和发布页示例的重开检查通过。另在新环境用带 SHA-256 的 GitHub 直链通过 pip 在线安装，核对来源、版本 0.2.0 和读写结果。双语首页及手册已指向 15.0 包，C++ 入口不变。本次复核时 PyPI 项目 JSON 仍返回 404，按包名安装尚未验收。

2026-12-18 **3.1 本地修正已验证，待补发。** [C++ 打包脚本](../scripts/package_cpp.sh)固定 Xmake 的最低部署目标并检查二进制中的版本。[wheel 检查](../packaging/python/check_wheel.py)拒绝未核实的平台主版本。原始 18.0 包、只改文件名的副本、同时改文件名和内部标签但保留原二进制的副本均被拒绝。

在隔离目录重新构建，两份 15.0 wheel 解压后的 17 个文件逐字节一致。压缩时间戳不同，正式上传只选上方记录的候选包。两份均在 macOS 27.2 arm64、标准 CPython 3.13.1 独立环境中通过 25/25 项 SDK 测试、双语首页和补发说明示例及重开检查。未在 macOS 15 真机测试。打包修正属于步骤 3.1 的返修，总数仍为 10 项。

2026-12-18 **3.1 上传返回 HTTP 400。** 原包在本地可安装，但平台标签不满足 PyPI 的公开校验条件。排查与证据见 [A27](AUDIT.md#a27)。临时副本将 Xmake 部署目标设为 15.0 后生成了上述候选文件，已通过包内检查、Twine 检查（相同两项警告）、独立安装、25 项测试和双语示例重开。线上发布、校验和入口切换仍未完成。

2026-12-18 **阶段①已通过。** PyPI 的项目 JSON 接口返回 HTTP 404，未看到公开项目，名称能否注册以实际上传为准。[GitHub 附件元数据](https://api.github.com/repos/QinWenYan1/KopiDB/releases/tags/v0.2.0)、发布说明、本地校验文件与实算的摘要一致。未重新构建。

- `python3.13 -I packaging/python/check_wheel.py <wheel> 18.0` 通过。包名为 `kopidb`，版本为 `0.2.0`，标签为 `cp313-cp313-macosx_18_0_arm64`，5 个许可证文件均存在。
- Twine 7.0.0 检查通过并提示缺少 `long_description` 和 `long_description_content_type`。按本轮约定保留原包，PyPI 页面只有简短介绍。长描述随下次联合发版补充。
- 测试环境为 macOS 27.2 arm64、CPython 3.13.1。通过 `pip install --no-index --no-deps` 安装指定文件，确认虚拟环境包路径和来源摘要。按 unittest 结果统计 25/25 通过，0 失败、0 错误、0 跳过。中英文示例分别运行并用新进程重开，删除和事务写入结果正确。临时测试目录已清理。
- 阶段②按维护者确认已取得 PyPI 令牌记录。账号和恢复码由维护者管理，未读取任何凭据。本地 Twine 已就绪，`.cache/pypi-tools/` 由 Git 忽略，`pip check` 通过。已建议撤销本次临时令牌。
- 已在使用手册保留 GitHub 在线直链和离线步骤。打包文档的上传命令在 Bash 和 Zsh 中用模拟程序验证，匹配时只传递指定 wheel，修改测试副本后会在校验处停止。线上复核及首页切换仍待执行。
