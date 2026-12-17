# KopiDB 当前计划

## C++ 与 Python SDK v0.2.0 · 2026-12-16

**已完成**　2026-12-18 [v0.2.0 正式发布](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0)，7 个阶段共 33 项全部通过。[发布后验证](#执行记录)

**目标**　在同一个 GitHub Release 提供 macOS arm64 的 C++ SDK 和标准 CPython 3.13 wheel。两端支持相同的三种隔离级别和无参提交。C++ 用户通过只读接口查询事务信息，Python 用户可选择手动结束事务或使用 `with`。

**完成标准**　从发布页下载的两份包与本轮独立安装通过的文件校验值一致，使用者按双语首页即可运行示例。源码验证、包验证、用户实际发布分别记录。接口范围见 [STATE](STATE.md#sdk-v020)。

**分工**　用户手写 `include/` 与 `src/`，并执行 Git 操作和 GitHub 发布。助手逐函数给出位置与实现，负责测试、Python 绑定与封装、文档、版本配置、打包及发布指引。沿用现有事务算法、WAL 和磁盘格式。

**时间粗估**　① 10～20 分钟，② 15～30 分钟，③ 40～90 分钟，④ 20～40 分钟，⑤～⑦ 合计 1～2 小时。按依赖就绪、常规回归顺利估算，不含等候审阅和手动发布的时间。进度按验收项计数，每项耗时不同。

| 阶段 | 任务与改动 | 验收标准 | 状态 |
| --- | --- | --- | --- |
| ① 统一隔离级别 | 修改 `IsolationLevel`、事务调用点和 Python 绑定，两端使用相同的三个名称。 | 编号 0、1、2 与读取行为保持一致，旧别名不可用，无效编号仍在分配 ID 前拒绝。 | 已完成 |
| ② 简化提交入口 | 公开 `commit()`，将恢复测试开关移到私有 `commit_impl()`。 | 普通用户不能传测试参数。原有写冲突、重启恢复及读未提交的完成标记测试通过。 | 已完成 |
| ③ 封装事务状态 | 新增 `get_tranc_id()`，迁移 `LSM::begin_tran()` 和测试后，将八个成员设为私有。 | 用户可查询 ID 和隔离级别，无法直接改写内部状态。创建线程检查及白盒测试保留。 | 已完成 |
| ④ Python 自动结束事务 | 在 `api.py` 添加 `__enter__()` 和 `__exit__()`，保留手动用法。 | 正常退出提交，业务异常触发回滚，写冲突可见，提交异常不会触发二次结束。 | 已完成 |
| ⑤ 回归与升级说明 | 对齐版本配置，重建并回归两端，同步双语首页和接入文档。 | 常规回归通过，示例与真实 API 一致，旧调用方能找到迁移办法。 | 已完成 |
| ⑥ 构建与独立安装 | 用现有脚本生成 C++ 压缩包和 Python wheel，分别在仓库外接入。 | 两端均能独立运行、提交、回滚和重开。加载的库来自受测包。 | 已完成 |
| ⑦ 联合发布 | 为两个包生成校验文件，准备双语发布说明，由用户发布 `v0.2.0`。 | 同一标签指向对应源码，四个附件可下载，下载文件通过校验及示例复核。 | 已完成 |

<!-- plan-progress: C++ 与 Python SDK v0.2.0 -->

### ① 统一隔离级别

按函数记录修改。1.1～1.9 属于同一次改名，逐处核对后统一编译，避免在旧调用点仍引用旧枚举时反复构建。只替换隔离级别，保留 `TransactionState::OP_COMMITTED`。

- [x] **1.1** [IsolationLevel](../include/lsm/transaction.h#L21) 只定义 `READ_UNCOMMITTED = 0`、`READ_COMMITTED = 1`、`REPEATABLE_READ = 2`，不保留旧别名。
- [x] **1.2** [isolation_level_to_string()](../src/lsm/transation.cpp#L24) 同步分支与日志中的名称。
- [x] **1.3** [TranContext::put()](../src/lsm/transation.cpp#L151) 更新读未提交判断，保留立即写入路径。
- [x] **1.4** [TranContext::remove()](../src/lsm/transation.cpp#L220) 更新判断和[删除日志](../src/lsm/transation.cpp#L233)，保留墓碑处理。
- [x] **1.5** [TranContext::get()](../src/lsm/transation.cpp#L291-L297) 更新两个级别的名字，保留已提交过滤和可重复读缓存。
- [x] **1.6** [TranContext::commit()](../src/lsm/transation.cpp#L416-L419) 本步只换立即写入分支的枚举名。
- [x] **1.7** [TranContext::abort()](../src/lsm/transation.cpp#L569-L573) 更新读未提交判断，保留回滚行为。
- [x] **1.8** [TranManager::new_tranc()](../src/lsm/transation.cpp#L1237-L1242) 更新合法级别检查，保持检查顺序。
- [x] **1.9** [bind_IsolationLevel()](../sdk/kopidb_pybind.cpp#L66) 直接绑定新枚举，同步 [Python 类型声明](../sdk/kopidb/kopidb/core/__init__.pyi#L5)，删除两处旧别名。
- [x] **1.10** 迁移 [LSM](../test/test_lsm.cpp)、[WAL](../test/test_wal.cpp)、[Compact](../test/test_compact.cpp)、[WiscKey](../test/test_wisckey.cpp) 及 [Python 枚举用例](../sdk/test_sdk.py#L350)。重建后验证三种级别可创建和查询，旧名不可用，旧编号 3 仍被拒绝。

### ② 简化提交入口

- [x] **2.1** 新增私有 [TranContext::commit_impl(bool test_fail)](../src/lsm/transation.cpp#L349)，承接原提交实现。保留线程检查、冲突判断、写日志和结束登记。仅测试开关开启且事务采用暂存写时，才跳过数据应用与完成标记。
- [x] **2.2** 将[公开声明](../include/lsm/transaction.h#L72)改为 `bool commit()`，[实现](../src/lsm/transation.cpp#L339)只调用 `commit_impl(false)`。与 2.1 一并接通。复核 [bind_TranContext()](../sdk/kopidb_pybind.cpp#L48) 已使用无参入口。
- [x] **2.3** 在 [TranContext](../include/lsm/transaction.h#L50) 声明测试友元。测试目录已添加 [TranContextTestAccess::commit_for_recovery_test()](../test/transaction_test_access.h#L12)，[LSM 的 8 处](../test/test_lsm.cpp#L4353)和 [WAL 的 4 处](../test/test_wal.cpp#L1921)调用已迁移。
- [x] **2.4** 验证外部调用只支持无参提交。覆盖正常提交、重复结束、写冲突、缺失组件、日志失败、暂存数据重启恢复和读未提交正常完成。沿用 [Python 参数检查](../sdk/test_sdk.py#L343-L346)。

### ③ 封装事务状态

直接改写 ID 对回滚登记的影响及复现见 [A25](AUDIT.md#a25)。

- [x] **3.1** 新增 C++ [uint64_t get_tranc_id() const](../include/lsm/transaction.h#L77)，[实现](../src/lsm/transation.cpp#L653-L660)沿用[创建线程检查](../src/lsm/transation.cpp#L249)，只返回本次事务的 ID。
- [x] **3.2** [LSM::begin_tran()](../src/lsm/engine.cpp#L1504-L1511) 用新接口读取日志所需的 ID，仍由管理器创建事务。
- [x] **3.3** 迁移阶段①的四个 C++ 测试文件。优先使用两个只读接口，确需观察内部状态或构造结束状态的用例复用[测试辅助类](../test/transaction_test_access.h#L16-L43)。保留 [SearchItem](../test/test_lsm.cpp#L163-L166) 的同名字段，跨线程用例在[创建线程](../test/transaction_test_thread.h)执行合法调用。
- [x] **3.4** 将 [TranContext 的八个字段](../include/lsm/transaction.h#L79-L93) 改为私有，保留成员顺序。覆盖 `engine_`、`tranManager_`、`tranc_id_`、`operations`、`temp_map_`、`isCommited`、`isAborted` 和 `isolation_level_`。
- [x] **3.5** 检查外部程序无法直接访问八个字段。验证两个事务 ID 独立、同一事务的句柄副本读到相同 ID、其他线程调用被拒绝，迁移后的测试保留原断言含义。

### ④ Python 自动结束事务

- [x] **4.1** [__enter__()](../sdk/kopidb/kopidb/api.py#L64-L71) 检查线程归属，返回 [begin_tran()](../sdk/kopidb/kopidb/api.py#L163) 已创建的事务，不再申请第二个 ID。
- [x] **4.2** [__exit__()](../sdk/kopidb/kopidb/api.py#L73-L95) 正常离开时调用一次 `commit()`，返回 `False` 时明确报错。提交抛出的异常直接传播，不追加回滚。业务异常离开时尝试 `abort()`，保留原异常并附注回滚失败原因。
- [x] **4.3** 在 [sdk/test_sdk.py](../sdk/test_sdk.py#L221-L324) 验证自动提交、业务异常回滚、真实同键写冲突、提交或回滚异常及重开结果。继续验证[手动提交冲突返回 False](../sdk/test_sdk.py#L209)，区分手动和自动两种结束方式。

### ⑤ 回归与升级说明

- [x] **5.1** 将 [xmake.lua](../xmake.lua#L3) 和 [pyproject.toml](../sdk/kopidb/pyproject.toml#L7) 的版本统一为 `0.2.0`。
- [x] **5.2** 在独立临时目录重建并运行 12 个 C++ 模块的常规回归和 CPython 3.13 扩展测试。沿用[大规模与基准用例排除清单](../test_coverage.sh#L59-L64)，单列禁用与未执行用例。记录本轮真实结果。
- [x] **5.3** 同步[中文首页](../README.md)、[英文首页](../README.en.md)和[使用手册](../docs/usage.md#concurrency-and-transactions)。说明枚举迁移、C++ 重编译、成员访问、Python 手动与自动用法，移除面向用户的测试开关教程。核对示例及本地链接。
- [x] **5.4** 更新[打包文档](../docs/packaging.md)的一次发布、两份包、四个附件流程。核对 [C++ 包内说明](../packaging/cpp/README.md) 和双语首页下载入口，发布前保留可用下载路径，文件名与最低系统版本以实际构建为准。

### ⑥ 构建与独立安装

两个脚本都读取当前工作树。[Python 构建脚本](../sdk/build_python_sdk.sh#L29) 会另外构建引擎。记录同一份源码输入，核对待发布提交与构建内容一致。若输入变化，重新构建并验收受影响的包。

- [x] **6.1** 运行 [scripts/package_cpp.sh](../scripts/package_cpp.sh)，产出 `kopidb-0.2.0-macos-arm64.tar.gz`，核对头文件、库、架构、依赖许可、接入配置及 `BUILD-INFO.txt`。
- [x] **6.2** 解压后在仓库外创建 Xmake 和 CMake 项目。按[验收清单](../docs/packaging.md#cpp-validation)验证 CRUD、三种隔离级别、提交、回滚、批量、遍历及普通和 WiscKey 模式重开。用户程序只需引入一个 KopiDB 头文件 `<lsm/engine.h>`。
- [x] **6.3** 运行 [sdk/build_python_sdk.sh](../sdk/build_python_sdk.sh)，生成 `kopidb-0.2.0-cp313-cp313-macosx_18_0_arm64.whl`。通过 [check_wheel.py](../packaging/python/check_wheel.py) 核对系统标签、动态库、类型声明和许可。
- [x] **6.4** 在仓库外的新 CPython 3.13 虚拟环境离线安装受测 wheel，清除开发路径影响，确认加载包内引擎，运行 SDK 测试、首页示例和跨进程重开。核对两端下载示例与真实产物。

### ⑦ 联合发布

- [x] **7.1** 为验收通过的 `.tar.gz` 和 `.whl` 分别生成并复核同名 `.sha256`。记录文件名、校验值和构建对应的提交。
- [x] **7.2** 准备标签 `v0.2.0`、中英文标题与发布说明、附件清单和操作指引。按两个旧版本分别核对变化，列明接口迁移、实验级别移除、线程约定与[已回滚版本清理](AUDIT.md#a16)。
- [x] **7.3** 用户完成 GitHub 发布后，复核标签和双语下载入口，从发布页重新下载四个附件，校验两个包并运行示例。记录发布证据与实际复核范围，再更新 [STATE](STATE.md#next-work)。

<!-- /plan-progress -->

## 执行记录

**2026-12-18 步骤 7.3 已通过。** [GitHub Release v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 是本次核对时的最新正式版。[标签提交 21ca1cf](https://github.com/QinWenYan1/KopiDB/commit/21ca1cf95c6a401038cad001264b768b34689969) 与[受测提交 23f837b](https://github.com/QinWenYan1/KopiDB/commit/23f837b4124fd3c1c0b40621298d3cb63d473551) 仅有 `agent/` 下三份协作文档的差异。

- 从发布说明中的四个公开链接重新下载到独立临时目录。两个包和两个校验文件均与本地验收文件逐字节相同，大小和 SHA-256 与 [GitHub 附件记录](https://api.github.com/repos/QinWenYan1/KopiDB/releases/tags/v0.2.0) 一致。两个包均通过 `shasum -a 256 -c`，摘要与下表一致。
- 在 macOS arm64 创建独立 CPython 3.13.1 虚拟环境，离线安装下载的 wheel。确认从虚拟环境加载 0.2.0，执行发布页示例和 `python -I test_sdk.py -v`，25/25 通过。
- 分别运行中英文首页的 Python 示例，并用下载的 C++ SDK 分别以 Xmake 和 CMake 构建、运行两版首页的 C++ 示例。6 组均输出 `Alice`，另起 Python 进程重开每个示例的数据库，确认 `name` 已删除、`user:1` 和 `user:2` 已提交。Xmake 运行目录按实际生成的 `my-data/` 定位。
- [中文首页](../README.md#python-sdk)、[英文首页](../README.en.md#python-sdk) 和[使用手册](../docs/usage.md) 已切换至正式包。两版首页各 4 个直链与发布附件逐一匹配，安装命令与已执行的发布说明一致。3 份文档中的 79 个本地链接和 12 段 Bash、Zsh 命令语法均已核对。旧版 Python 发布页已有停用提示，校验差异继续保留在 [A26](AUDIT.md#a26)。

2026-12-18 步骤 7.1、7.2 已完成。按下表核对两个原包的字节数和 SHA-256，在 `dist/v0.2.0/` 生成只含摘要和文件名的校验文件。未重新构建。双语说明 `dist/RELEASE_NOTES-v0.2.0.md` 的顶部按 SDK 分行提供安装包和校验文件直链，正文与正式发布页一致。操作详见[联合发布流程](../docs/packaging.md#github-release)。

**发布前复核**　发布说明中的两组命令通过 Bash 和 Zsh 语法检查。在独立临时目录用 Zsh 执行，Python 离线安装成功并运行 `with` 示例，C++ 解压后按包内说明用 CMake 编译运行并输出 `Alice`。用内容不符的测试副本核对两条命令均在校验失败时停止。

2026-12-17 阶段⑥已验收。构建输入来自 `23f837b4124fd3c1c0b40621298d3cb63d473551`。使用 `./scripts/package_cpp.sh dist/v0.2.0` 和 `./sdk/build_python_sdk.sh dist/v0.2.0` 构建。首次构建时 Xmake 无法在沙箱中创建依赖锁，获准使用本机缓存后构建成功。Xmake 提示 `$(buildir)` 已弃用，当前两个构建均可完成。

| 受测文件（`dist/v0.2.0/`） | 字节数 | 验收时 SHA-256 |
| --- | ---: | --- |
| `kopidb-0.2.0-macos-arm64.tar.gz` | 515903 | `b433b0ae7a09d69e8e311d39a4a24b813597b3e0f983e014244621feaa71257f` |
| `kopidb-0.2.0-cp313-cp313-macosx_18_0_arm64.whl` | 631619 | `076d3834950aa96b3c7a3dd9f0cd79a1b367e177eb10b695671905f7e0bc2ce0` |

两包内的 `libkopidb.so` 逐字节一致。实测环境为 macOS 27.2 arm64、Apple Clang 16、标准 CPython 3.13.1，库和 wheel 的最低系统标签为 macOS 18.0，仅在构建主机上运行验证。

- C++ 压缩包 36 个文件，核对头文件、库、接入配置、许可和构建信息。解压到仓库外带空格的路径，在 Xmake、CMake 项目中分别编译并运行双语首页、使用手册、包内示例。每套工程还验证共享库依赖和无依赖目标。
- Python 包通过 `check_wheel.py`。仓库外新虚拟环境执行 `pip install --no-index --no-deps`，确认版本为 0.2.0，`python -I test_sdk.py -v` 通过 25/25。两版首页和使用手册中的 5 个 Python 示例运行通过。
- 清除开发路径变量，核对运行时均加载对应包内的库。Xmake、CMake 和 Python 各在普通模式与 WiscKey 阈值 64 下，独立进程写入再重开，6 组均通过。C++ 覆盖普通读写、三种隔离级别、批量及遍历，Python 覆盖手动和自动提交、回滚。两种模式的 `vlog.data` 分别为 0、194 字节。

2026-12-17 阶段⑤已完成。核对 `xmake.lua` 和 `pyproject.toml` 均为 `0.2.0`。按阶段①的 Apple Clang 构建方式从工作区重建 24 个引擎源文件、12 个 C++ 测试程序和 CPython 3.13 扩展。每组在独立临时目录复制配置后运行，以 GoogleTest JSON 和 `python3.13 test_sdk.py -v` 统计，共 626/626 通过。提交 `23f837b` 的源码和测试与本轮受测输入一致。

| 模块 | 通过 / 执行 | 模块 | 通过 / 执行 |
| --- | --- | --- | --- |
| LSM | 194/194 | WAL | 148/148 |
| Compact | 10/10 | WiscKey | 67/67 |
| MemTable | 53/53 | SkipList | 31/31 |
| SST | 30/30 | Block | 37/37 |
| Block Cache | 7/7 | BlockMeta | 6/6 |
| Config | 3/3 | Utils | 15/15 |
| C++ 合计 | 601/601 | Python | 25/25 |

按[默认清单](../test_coverage.sh#L59-L64)排除 LSM 的 BigPersistence、BigPersistence2，Compact 的 TombstoneDefaultConfig 和 WiscKey 的 MeasuresReferenceCompactionCost。另有 5 项显式禁用的 Compact 基准或准备任务，均未计入通过数量。

双语 README、使用手册和 C++ 包内说明中的 4 段 C++、5 段 Python 示例均在独立目录运行成功。两个首页的 C++ 示例也通过旧版 v0.0.1 头文件的语法检查。核对 115 个本地路径与锚点，包内生成的 BUILD-INFO.txt 留到阶段⑥。16 段 shell 命令通过 Bash 与 Zsh 语法检查，临时样本验证两个校验文件均能通过且内容变化会被拒绝。旧版 Python 附件校验差异见 [A26](AUDIT.md#a26)，发布前首页提供源码构建入口。

2026-12-17 阶段④已验收。在 `8246f33` 重建的原生扩展上加载当前 Python 封装，独立临时目录运行 `python3.13 -B -s test_sdk.py -v`，25/25 通过。新增 7 个用例，覆盖正常提交、三种隔离级别的业务异常回滚、重开、真实同键写冲突及重复结束保护。提交和回滚本身出错的分支用模拟方法验证，真实写冲突使用引擎。既有跨线程用例补测进入 `with` 前的拒绝。首次模拟回滚失败时测试异常持有句柄过久，修正测试后退出无文件错误。

同一事务的手动结束和自动结束必须分开。试验发现块内手动提交成功后，退出时第二次提交返回 False，导致调用方看到失败但数据已写入。现在由 `with` 管理时会在进入引擎前拒绝该句柄的手动提交、手动回滚及重复进入。不同事务仍可嵌套使用。

2026-12-17 步骤 3.4、3.5 已验收。提交 `8246f33` 的八个字段均为私有。以外部 C++ 程序执行 `clang++ -std=c++20 -Iinclude -fsyntax-only`，两个查询方法签名正确，八个字段均不可直接访问，A25 的 ID 赋值语句因私有成员编译失败。按阶段①方式重新构建并测试，LSM 194/194、WAL 148/148、Compact 10/10、WiscKey 67/67 共 419/419 通过，沿用四项大型或基准用例排除清单，另有 5 项禁用。原 Python 测试 18/18 通过。

2026-12-17 步骤 3.2、3.3 已验收。核对 `fb2b2f0` 的 `LSM::begin_tran()` 并在格式化后的 `f7c47cd` 工作区迁移四个测试文件中 378 处事务字段访问。147 处事务 ID 和 3 处隔离级别改用公开方法，其余通过测试辅助类处理。核对迁移前后每个用例的断言宏及顺序一致。

按阶段①的独立目录构建和筛选方式，迁移后四个模块 419/419 通过。另在临时副本中仅将八个字段前的 `public:` 改为 `private:`，同一批 419 项也通过。正式验证见步骤 3.4、3.5。

2026-12-17 步骤 3.1 已验收。复核 `0253de4` 的事务 ID 查询，新增[同一事务的句柄与不同事务的 ID](../test/test_lsm.cpp#L2622)和[跨线程拒绝后仍可正常提交](../test/test_lsm.cpp#L2637)两项测试，含只读上下文按值返回 `uint64_t` 的编译检查。按阶段①方式从工作区重建引擎与 `test_lsm`，独立目录执行 `test_lsm --gtest_filter=-LSMTest.BigPersistence:LSMTest.BigPersistence2` 对应的常规用例，194/194 通过，未运行这两项大型持久化测试。临时目录已清理。

2026-12-17 步骤 2.3、2.4 已验收。直接从仓库提交 `106129f` 重建 24 个引擎源文件、两个 C++ 测试程序和 CPython 3.13 扩展。使用 `clang++ -std=c++20 -Iinclude -fsyntax-only` 检查包含 `lsm/engine.h` 的外部调用方，确认 `commit()` 返回布尔值，`commit(true)`、`commit(false)` 和直接调用 `commit_impl(true)` 均不可用。

独立临时目录运行 `test_lsm` 192/192、`test_wal` 148/148 和 `python3.13 test_sdk.py -v` 18/18，合计 358/358。仅排除 `LSMTest.BigPersistence` 和 `LSMTest.BigPersistence2`。覆盖写冲突、跨线程拒绝、WAL 写入失败、恢复测试分支和重启重放。已清理本轮临时目录。

2026-12-16 步骤 2.1、2.2 已验收。对比 `d191495` 与上一提交，线程检查保留公开方法名，之后的提交逻辑未变。用 `clang++ -std=c++20 -fsyntax-only` 检查引擎实现和外部调用，确认公开的无参 `commit()` 返回布尔值，外部不能传入测试参数或调用私有实现。Python 绑定仍调用无参入口。

2026-12-16 步骤 2.3、2.4 预验证。仅在临时源码副本中增加测试友元声明，常规用例 LSM 192/192、WAL 148/148、Python 18/18 通过。仓库源码的正式验收见 12 月 17 日记录。

2026-12-16 阶段①已验收。步骤 1.8 复核 `65bb5e9`，非法编号仍在加锁和分配 ID 前拒绝。步骤 1.9、1.10 同步绑定、类型声明和四个测试文件的 212 处引用。新增 [C++ 编号用例](../test/test_lsm.cpp#L2853)，保留[非法编号不消耗 ID](../test/test_lsm.cpp#L2868)的断言。用新扩展检查 Python 枚举成员与类型声明逐项一致，旧别名及实验级别均未导出。

在 macOS arm64 独立临时目录使用 Apple Clang（`-std=c++20 -O1 -DLSM_DEBUG -fPIC`）重建 24 个引擎源文件、四个测试程序和 CPython 3.13 扩展。各模块单独复制 `config.toml`，以绝对路径运行，按 GoogleTest JSON 统计。LSM 192/192、WAL 148/148、Compact 10/10、WiscKey 67/67，合计 417/417。沿用[默认排除清单](../test_coverage.sh#L59-L64)，未执行 4 项大型或基准用例及 5 项禁用用例。用临时包执行 `python3.13 test_sdk.py -v`，18/18 通过。全库回归和正式包安装验证分别安排在阶段⑤、⑥。

2026-12-16 步骤 1.7 已通过源码检查。对比 `34f92cc` 与 `fc23a86`，`abort()` 已使用 `READ_UNCOMMITTED`，追加 ROLLBACK 的条件及回滚登记逻辑未变。联编及单元测试待步骤 1.10。

2026-12-16 步骤 1.6 已通过源码检查。`34f92cc` 中的 `commit()` 已用 `READ_UNCOMMITTED` 判断立即写入，并补充说明。写冲突检查和 `test_fail && !write_immediately` 保持不变。联编及单元测试待步骤 1.10。

2026-12-16 步骤 1.5 已通过源码检查。对比 `72e728c`，`get()` 仅替换三处枚举引用。读未提交、读已提交仍每次重新查询，仅前者允许读取未提交版本。可重复读的版本上限与首次读取结果缓存未变。联编及单元测试待步骤 1.10。

2026-12-16 步骤 1.4 已通过源码检查。对比 `72e728c` 与上一提交，`remove()` 已改用 `READ_UNCOMMITTED`，日志按隔离级别和 key 顺序传参。写 WAL、立即删除及暂存墓碑的逻辑未变。联编及单元测试待步骤 1.10。

2026-12-16 步骤 1.2、1.3 已通过源码检查。复核 `1d1ff3f`，两处旧日志拼写已修正，三个分支均返回对应名称，默认值仍为 `UNKNOWN`。对比上一提交，`put()` 只替换了读未提交的枚举名，写入逻辑不变。联编及单元测试待步骤 1.10。

2026-12-16 步骤 1.1 已验收。直接引入 `lsm/transaction.h`，用 `c++ -std=c++20 -Iinclude -x c++ -fsyntax-only -` 验证三个枚举值为 0、1、2，两个旧名均不可用。`TransactionState` 未变。完整构建和两端测试待阶段①调用点迁移后执行。
