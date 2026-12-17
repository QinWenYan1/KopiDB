# KopiDB 当前计划

## C++ 与 Python SDK v0.2.0 · 2026-12-16

**目标**　在同一个 GitHub Release 提供 macOS arm64 的 C++ SDK 和标准 CPython 3.13 wheel。两端支持相同的三种隔离级别和无参提交。C++ 用户通过只读接口查询事务信息，Python 用户可选择手动结束事务或使用 `with`。

**完成标准**　从发布页下载的两份包与本轮独立安装通过的文件校验值一致，使用者按双语首页即可运行示例。源码验证、包验证、用户实际发布分别记录。范围依据见 [STATE](STATE.md#next-work)。

**分工**　用户手写 `include/` 与 `src/`，并执行 Git 操作和 GitHub 发布。助手逐函数给出位置与实现，负责测试、Python 绑定与封装、文档、版本配置、打包及发布指引。沿用现有事务算法、WAL 和磁盘格式。

**时间粗估**　① 10～20 分钟，② 15～30 分钟，③ 40～90 分钟，④ 20～40 分钟，⑤～⑦ 合计 1～2 小时。按依赖就绪、常规回归顺利估算，不含等候审阅和手动发布的时间。进度按验收项计数，每项耗时不同。

| 阶段 | 任务与改动 | 验收标准 | 状态 |
| --- | --- | --- | --- |
| ① 统一隔离级别 | 修改 `IsolationLevel`、事务调用点和 Python 绑定，两端使用相同的三个名称。 | 编号 0、1、2 与读取行为保持一致，旧别名不可用，无效编号仍在分配 ID 前拒绝。 | 已完成 |
| ② 简化提交入口 | 公开 `commit()`，将恢复测试开关移到私有 `commit_impl()`。 | 普通用户不能传测试参数。原有写冲突、重启恢复及读未提交的完成标记测试通过。 | 已完成 |
| ③ 封装事务状态 | 新增 `get_tranc_id()`，迁移 `LSM::begin_tran()` 和测试后，将八个成员设为私有。 | 用户可查询 ID 和隔离级别，无法直接改写内部状态。创建线程检查及白盒测试保留。 | 已完成 |
| ④ Python 自动结束事务 | 在 `api.py` 添加 `__enter__()` 和 `__exit__()`，保留手动用法。 | 正常退出提交，业务异常触发回滚，写冲突可见，提交异常不会触发二次结束。 | 已完成 |
| ⑤ 回归与升级说明 | 对齐版本配置，重建并回归两端，同步双语首页和接入文档。 | 常规回归通过，示例与真实 API 一致，旧调用方能找到迁移办法。 | 进行中 |
| ⑥ 构建与独立安装 | 用现有脚本生成 C++ 压缩包和 Python wheel，分别在仓库外接入。 | 两端均能独立运行、提交、回滚和重开。加载的库来自受测包。 | 待开始 |
| ⑦ 联合发布 | 为两个包生成校验文件，准备双语发布说明，由用户发布 `v0.2.0`。 | 同一标签指向对应源码，四个附件可下载，下载文件通过校验及示例复核。 | 待开始 |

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

- [ ] **5.1** 将 [xmake.lua](../xmake.lua#L3) 和 [pyproject.toml](../sdk/kopidb/pyproject.toml#L7) 的版本统一为 `0.2.0`。
- [ ] **5.2** 在独立临时目录重建并运行 12 个 C++ 模块的常规回归和 CPython 3.13 扩展测试。沿用[大规模与基准用例排除清单](../test_coverage.sh#L59-L64)，单列禁用与未执行用例。记录本轮真实结果。
- [ ] **5.3** 同步[中文首页](../README.md)、[英文首页](../README.en.md)和[使用手册](../docs/usage.md#concurrency-and-transactions)。说明枚举迁移、C++ 重编译、成员访问、Python 手动与自动用法，移除面向用户的测试开关教程。核对示例及本地链接。
- [ ] **5.4** 更新[打包文档](../docs/packaging.md)的一次发布、两份包、四个附件流程。核对 [C++ 包内说明](../packaging/cpp/README.md) 和双语首页下载入口，发布前保留可用下载路径，文件名与最低系统版本以实际构建为准。

### ⑥ 构建与独立安装

两个脚本都读取当前工作树。[Python 构建脚本](../sdk/build_python_sdk.sh#L29) 会另外构建引擎。记录同一份源码输入，核对待发布提交与构建内容一致。若输入变化，重新构建并验收受影响的包。

- [ ] **6.1** 运行 [scripts/package_cpp.sh](../scripts/package_cpp.sh)，产出 `kopidb-0.2.0-macos-arm64.tar.gz`，核对头文件、库、架构、依赖许可、接入配置及 `BUILD-INFO.txt`。
- [ ] **6.2** 解压后在仓库外创建 Xmake 和 CMake 项目。按[验收清单](../docs/packaging.md#L125-L129)验证 CRUD、三种隔离级别、提交、回滚、批量、遍历及普通和 WiscKey 模式重开。用户程序只需引入一个 KopiDB 头文件 `<lsm/engine.h>`。
- [ ] **6.3** 运行 [sdk/build_python_sdk.sh](../sdk/build_python_sdk.sh)，生成 `kopidb-0.2.0-cp313-cp313-macosx_*_arm64.whl`。通过 [check_wheel.py](../packaging/python/check_wheel.py) 核对系统标签、动态库、类型声明和许可。
- [ ] **6.4** 在仓库外的新 CPython 3.13 虚拟环境离线安装受测 wheel，清除开发路径影响，确认加载包内引擎，运行 SDK 测试、首页示例和跨进程重开。核对两端下载示例与真实产物。

### ⑦ 联合发布

- [ ] **7.1** 为验收通过的 `.tar.gz` 和 `.whl` 分别生成并复核同名 `.sha256`。记录文件名、校验值和构建对应的提交。
- [ ] **7.2** 准备标签 `v0.2.0`、中英文标题与发布说明、附件清单和操作指引。按两个旧版本分别核对变化，列明接口迁移、实验级别移除、线程约定与[已回滚版本清理](AUDIT.md#a16)。
- [ ] **7.3** 用户完成 GitHub 发布后，复核标签和双语下载入口，从发布页重新下载四个附件，校验两个包并运行示例。记录发布证据与实际复核范围，再更新 [STATE](STATE.md#next-work)。

<!-- /plan-progress -->

## 执行记录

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
