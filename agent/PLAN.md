# KopiDB 当前计划

## Python SDK 首次发布到 PyPI · 2026-12-18

**目标**　在 Apple Silicon Mac（macOS 18.0 及以上）的标准 arm64 CPython 3.13 虚拟环境中，使用者从官方 PyPI 执行 `pip install kopidb` 即可运行首页示例。

**发布文件**　原样使用 [GitHub v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 的单个 wheel。保留现有版本、接口、C++ SDK 和 GitHub 附件。两端发布同一份文件，避免再次出现 [A26](AUDIT.md#a26) 中的校验差异。

- 文件为 `dist/v0.2.0/kopidb-0.2.0-cp313-cp313-macosx_18_0_arm64.whl`，共 631619 字节。
- SHA-256 为 `076d3834950aa96b3c7a3dd9f0cd79a1b367e177eb10b695671905f7e0bc2ce0`。
- [上一轮 SDK 联合发布计划与验收证据（33/33）](https://github.com/QinWenYan1/KopiDB/blob/614b194657db750ca41a2c6a3971ccfbf1fe79c0/agent/PLAN.md#执行记录) · [本轮分工与后续安排](STATE.md#next-work)

**分工**　助手准备环境、检查产物、复核公开下载及维护文档。维护者自行管理 PyPI 账号和凭据，在本机执行上传及 Git 操作。预计 20～40 分钟，取决于账号准备、网络和包名审核情况。

| 阶段 | 任务与改动 | 验收标准 | 状态 |
| --- | --- | --- | --- |
| ① 发布准备 | 核对包名、已有 wheel 及独立环境中的测试 | 已查公开索引，包与 GitHub 一致，25 项 SDK 测试通过 | 已完成 |
| ② 配置 PyPI | 本地准备 Twine，维护者完成账号及令牌设置 | 已验证邮箱、启用双重验证并备妥临时令牌 | 待维护者操作 |
| ③ 正式发布 | 上传指定 wheel，再从官方索引按包名安装 | PyPI 文件、GitHub 摘要和安装来源一致，线上安装后通过 25 项测试及双语示例 | 待发布 |
| ④ 文档收尾 | 切换双语首页，保留 GitHub 安装方式，记录发布流程 | 首页命令可复制运行，徽章、手册、维护说明及发布记录一致 | 待线上验收 |

<!-- plan-progress: Python SDK 首次发布到 PyPI -->

### ① 发布准备

- [x] **1.1** 查询 [PyPI 公开项目接口](https://pypi.org/pypi/kopidb/json)，核对[包名规则](https://docs.pypi.org/project-management/choosing-a-name/)。若发现来源不明的同名项目，停止发布和按名安装。
- [x] **1.2** 对指定文件运行 [check_wheel.py](../packaging/python/check_wheel.py) 和 `twine check`，核对包名、版本、平台标签、原生库、许可证和 SHA-256。
- [x] **1.3** 在仓库外新建虚拟环境，离线安装该 wheel，确认加载来源，执行 [SDK 测试](../sdk/test_sdk.py) 与中英文首页的读写、事务和重开示例。

### ② 配置 PyPI

- [ ] **2.1** 维护者在 [PyPI 账号设置](https://pypi.org/manage/account/) 验证邮箱，启用双重验证，妥善保存恢复码。
- [ ] **2.2** 助手准备独立 Twine 环境。维护者临近上传时创建临时账户级 API Token，仅在本机的 Twine 隐藏提示中输入。只需确认已就绪。

### ③ 正式发布

- [ ] **3.1** 维护者按[手动发布步骤](../docs/packaging.md#pypi-publish)核对摘要后上传唯一的 wheel，成功后撤销首次发布的临时令牌。若包名被拒或文件已存在，停止并核实归属及发布状态。
- [ ] **3.2** 复核 PyPI 项目页和版本接口。确认文件名、平台、版本、大小与 SHA-256，再独立下载并比对实际字节。出现任何差异先停止安装，保留证据。
- [ ] **3.3** 在仓库外新建标准 CPython 3.13 虚拟环境，仅使用官方 PyPI、禁用缓存，按包名安装。核对安装报告中的下载 URL、摘要、安装路径及版本。验证 CRUD、事务提交和回滚、持久化、双语首页示例及 25 项 SDK 测试。

### ④ 文档收尾

- [ ] **4.1** 线上验收通过后同步[中文首页](../README.md#python-sdk)和[英文首页](../README.en.md#python-sdk)，添加 PyPI 版本徽章，将快速安装改为 `pip install kopidb`，保留平台限制。
- [ ] **4.2** 更新[使用手册](../docs/usage.md#python-install)，保留 GitHub 直链、校验及离线安装。复核[打包与发布说明](../docs/packaging.md#pypi-publish)和文档链接，记录实际发布结果，更新 STATE。

<!-- /plan-progress -->

## 执行记录

2026-12-18 **阶段①已通过。** PyPI 的项目 JSON 接口返回 HTTP 404，未看到公开项目，名称能否注册以实际上传为准。[GitHub 附件元数据](https://api.github.com/repos/QinWenYan1/KopiDB/releases/tags/v0.2.0)、发布说明、本地校验文件与实算的摘要一致。未重新构建。

- `python3.13 -I packaging/python/check_wheel.py <wheel> 18.0` 通过。包名为 `kopidb`，版本为 `0.2.0`，标签为 `cp313-cp313-macosx_18_0_arm64`，5 个许可证文件均存在。
- Twine 7.0.0 检查通过并提示缺少 `long_description` 和 `long_description_content_type`。按本轮约定保留原包，PyPI 页面只有简短介绍。长描述随下次联合发版补充。
- 测试环境为 macOS 27.2 arm64、CPython 3.13.1。通过 `pip install --no-index --no-deps` 安装指定文件，确认虚拟环境包路径和来源摘要。按 unittest 结果统计 25/25 通过，0 失败、0 错误、0 跳过。中英文示例分别运行并用新进程重开，删除和事务写入结果正确。临时测试目录已清理。
- 步骤 2.2 的本地工具已就绪。`.cache/pypi-tools/` 由 Git 忽略，`pip check` 通过。尚未确认维护者账号或令牌状态，尚未上传。
- 已在使用手册保留 GitHub 在线直链和离线步骤。打包文档的上传命令在 Bash 和 Zsh 中用模拟程序验证，匹配时只传递指定 wheel，修改测试副本后会在校验处停止。未连接上传端点，线上复核及首页切换仍待执行。
