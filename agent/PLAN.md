# KopiDB 当前计划

## 简化事务接口 · 2026-12-14

**目标**　允许一个线程同时持有多笔独立的显式事务，期间也可以直接写入同一个 DB。调用哪个对象决定操作归属。C++ 和 Python 提供读未提交、读已提交、可重复读三个隔离级别，移除实验性的 `SERIALIZABLE`。

**当前步骤**　已验收 12/13 项。4.2 常规回归已完成。3.3 剩余 `TranContext::put()` 和 `get()` 的两处旧注释，由用户手动清理后复核。旧计划在 0/21 时暂缓，本轮独立计数。[现状与原方案](STATE.md#当前进度)

**预期行为**　同一线程开启 `tx1` 和 `tx2`，用两个事务和一次 `db.put()` 分别写入三个不同的 key。若 `tx1->abort()`、`tx2->commit()` 成功，重开后只能读到第二笔事务和普通写的值。每笔事务由创建线程显式结束。同一个句柄的副本共享同一笔事务。普通批量写入仍按批次分配 ID。

| 阶段 | 任务与改动 | 验收标准 | 状态 |
| --- | --- | --- | --- |
| ① 普通写独立执行 | 放开 `LSM` 四个写入口，清理 `require_direct_write_allowed()`。 | 同线程同库的普通写入和删除独立生效，显式事务回滚后仍可读到其结果。保留空批次、参数校验、版本分配及 WAL 行为。 | 已完成 |
| ② 同线程多笔事务 | 调整 `new_tranc()` 和结束登记，移除单一线程槽。 | 同库和跨库均可交错开启事务。结束其中一笔后，其余事务仍能操作。跨线程误用继续抛错。 | 已完成 |
| ③ 移除实验级别 | 清理 `SERIALIZABLE` 专用分支、C++ 枚举和 Python 导出。 | 三个保留级别能正确创建和查询。无效级别在分配 ID 前被拒绝。可重复读缓存及暂存写冲突检查通过回归。 | 进行中 |
| ④ 文档与回归 | 同步双语首页、使用手册和包内说明，验证 C++ 与 Python 接口。 | 示例、类型声明和运行结果一致。混合读写、回滚、重开、线程归属及剩余三级的对应测试通过。 | 已完成 |

<!-- plan-progress: 简化事务接口 -->

### ① 普通写独立执行

先去掉普通写对单一线程槽的依赖，再开放第二笔事务，避免较早的事务被槽覆盖后导致检查结果前后不一致。[A21](AUDIT.md#a21)

- [x] **1.1** [LSM::put()](../src/lsm/engine.cpp#L1204) 移除同线程活跃事务检查。保留独立 ID、日志、数据应用、结束登记和完成标记。
- [x] **1.2** [LSM::put_batch()](../src/lsm/engine.cpp#L1269) 放开整批写入，保留全批参数检查和输入顺序。
- [x] **1.3** [LSM::remove()](../src/lsm/engine.cpp#L1332) 允许独立删除，仍以本次操作的 ID 写墓碑。
- [x] **1.4** [LSM::remove_batch()](../src/lsm/engine.cpp#L1385) 允许整批独立删除，验证空批次和整批 ID。
- [x] **1.5** 删除 `TranManager::require_direct_write_allowed()` 的声明和定义。保留 `thread_transaction_` 至阶段②清理其余引用。

随每项修改迁移原来的拒绝用例，保留非法参数、空批次及 WAL 检查。单删与批删已拆开验证。[单写](../test/test_lsm.cpp#L1255) · [批写](../test/test_lsm.cpp#L1381) · [单删](../test/test_lsm.cpp#L1539) · [批删](../test/test_lsm.cpp#L1589)

同 key 对照沿用[已有跨线程用例](../test/test_lsm.cpp#L1321)。同线程下，较早的读已提交事务暂存 `k=A` 和 `extra`，随后 `db.put("k", "B")` 成功。旧事务提交应返回 `false`，重开后 `k=B` 且 `extra` 不存在。读未提交仍按最大可见版本读取，沿用 [A23](AUDIT.md#a23) 的判断。

### ② 同线程多笔事务

- [x] **2.1** [TranManager::new_tranc()](../src/lsm/transation.cpp#L1222) 去掉第二笔事务的拒绝和线程槽赋值。每次创建独立上下文，仍由 `activeTrans_` 按 ID 管理。
- [x] **2.2** [TranManager::add_ready_to_flush_tranc_id()](../src/lsm/transation.cpp#L1095) 只移除对应活跃事务，保留回滚名单、刷盘登记与异常保护。已移除 `thread_transaction_` 及其清理逻辑。

- 迁移[同库](../test/test_lsm.cpp#L2693)与[跨库](../test/test_lsm.cpp#L2723)两个用例，允许同一线程交错使用独立事务。同库 ID 唯一，跨库相同数字 ID 互不干扰。分别验证先结束较早和较晚的事务。
- [同库交错结束](../test/test_lsm.cpp#L2745)用例先存入 `k=old`。A 用读未提交写入 `k=new`，B 结束后 A 仍在[活跃表](../src/lsm/transation.cpp#L1090)中。此时用读已提交查询应得到 `old`，[清空数据库](../src/lsm/transation.cpp#L721)仍须拒绝。所有事务结束后才允许清空。保留[创建线程检查](../src/lsm/transation.cpp#L250)、句柄共享规则和已有并发用例。
- 本阶段就从当前源码重建 Python 扩展，原样运行 [test_transaction_write_conflict](../sdk/test_sdk.py#L208)。确认第二笔能创建，较新的事务先提交成功，较早的事务因同 key 冲突整笔失败。修改前的失败见 [A24](AUDIT.md#a24)。

### ③ 移除实验级别

以下四项分别计数，作为一次接口变更同步落地。删除 C++ 枚举时一并处理所有依赖，避免中间版本构建失败或把原来的级别静默降为可重复读。

- [x] **3.1** [TranManager::new_tranc()](../src/lsm/transation.cpp#L1222) 在分配 ID 前仅接受原有三个受支持的级别。旧数值 3 和其他无效参数抛出 `std::invalid_argument`。[LSM::begin_tran()](../src/lsm/engine.cpp#L1503) 复用该检查。
- [x] **3.2** [TranContext::commit()](../src/lsm/transation.cpp#L342) 删除专用读集校验，保留[共用写冲突检查](../src/lsm/transation.cpp#L421)和 [get() 的单键读缓存](../src/lsm/transation.cpp#L310)。
- [ ] **3.3** [isolation_level_to_string()](../src/lsm/transation.cpp#L23) 和 [IsolationLevel](../include/lsm/transaction.h#L21) 已删除实验项，原有三个级别的名称与编号保持不变。剩余两行旧注释待删除，分别是 [put() 中断开的后半句](../src/lsm/transation.cpp#L174) 和 [get() 中已失效的提交校验说明](../src/lsm/transation.cpp#L327)。
- [x] **3.4** [bind_IsolationLevel()](../sdk/kopidb_pybind.cpp#L66) 和 [Python 类型声明](../sdk/kopidb/kopidb/core/__init__.pyi#L5) 同步删除实验入口，验证三个级别、既有拼写别名和 `get_isolation_level()`。

基线中有 38 个 C++ 测试函数引用实验枚举（LSM 29 个，WAL 9 个）。3.1 已调整经 `new_tranc()` 创建事务的 19 个共用用例，将 [WAL 读集用例](../test/test_wal.cpp#L2061) 改为核对可重复读只写 B 时，A 的更新不阻止提交，日志按提交顺序保留两笔记录。3.2 已迁移 5 个提交用例，覆盖[写入冲突](../test/test_lsm.cpp#L4145)、[首次读取结果不变](../test/test_lsm.cpp#L4190)和[刷盘后回滚](../test/test_lsm.cpp#L6094)。3.3 已迁移其余 13 个 C++ 用例。3.4 同步[Python 枚举用例](../sdk/test_sdk.py#L244)。

### ④ 文档与回归

- [x] **4.1** 更新[中文首页](../README.md)、[英文首页](../README.en.md)、[使用手册](../docs/usage.md#concurrency-and-transactions)、[架构概览](../docs/lsm-overview.md)和 [C++ 包说明](../packaging/cpp/README.md)。说明普通写与事务句柄的边界，标明移除实验枚举对旧调用方的影响，并区分源码和已发布 SDK。
- [x] **4.2** 独立临时目录运行受影响的 C++ 事务、WAL、存储层回归和基于新构建扩展的 Python 测试。核对三种级别的可见性、版本选择、回滚、跨线程拒绝、普通与批量操作的独立性和重开结果。记录实际运行范围和未验证项。

<!-- /plan-progress -->

## 验证记录

2026-12-15 步骤 4.2 已验收。在独立临时目录用 Apple Clang（C++20、`-O1`、`LSM_DEBUG`）从工作区 24 个源文件重建引擎，12 个 C++ 测试程序分别在独立目录中执行，使用仓库的 `config.toml`。按 [test_coverage.sh 默认排除清单](../test_coverage.sh#L59-L64) 选择常规用例，按 GoogleTest JSON 统计实际执行结果。

| 模块 | 通过 / 执行 | 模块 | 通过 / 执行 |
| --- | --- | --- | --- |
| LSM | 191 / 191 | WAL | 148 / 148 |
| Compact | 10 / 10 | WiscKey | 67 / 67 |
| MemTable | 53 / 53 | SkipList | 31 / 31 |
| SST | 30 / 30 | Block | 37 / 37 |
| Block Cache | 7 / 7 | BlockMeta | 6 / 6 |
| Config | 3 / 3 | Utils | 15 / 15 |

- C++ 共通过 598/598，未执行 `LSMTest.BigPersistence`、`LSMTest.BigPersistence2`、`CompactTest.TombstoneDefaultConfig` 和 `WiscKeyCompactionBenchmarkDeathTest.MeasuresReferenceCompactionCost`。另有 5 项显式禁用的 Compact 基准及准备任务未执行。
- 重新构建 CPython 3.13 扩展，`sdk/test_sdk.py` 通过 18/18。新增[同线程多事务和独立写入后的重开](../sdk/test_sdk.py#L267)、[其他线程误用事务句柄后由创建线程继续提交](../sdk/test_sdk.py#L287)两个用例。测试结束后已清理本轮临时构建和数据目录。
- 步骤 3.3 复查。四个引擎文件的非注释代码与 `e73aef5` 一致。引擎代码和注释均已无 `SERIALIZABLE` 字样。仍有两处旧注释不含该关键字，待手动清理。

2026-12-15 步骤 4.1 已验收。已更新双语首页、使用手册、LSM 概览及包内说明。对照当前源码重建的库和 Python 扩展，五份文档中的 4 段 C++ 和 4 段 Python 示例均执行成功。双事务与直接写入示例输出 `Alice Singapore dark`。核对 81 个本地链接及锚点，未检查外部链接或打包时生成的 `BUILD-INFO.txt`。

2026-12-15 步骤 3.3、3.4 联合检查。`aeeaef4` 实际源码重新构建后，定向 LSM 71/71、WAL 24/24、Python 16/16 通过。Python 枚举、编号、两个别名与类型声明一致。C++ 功能通过，3.3 仍有 15 条引用旧级别的源码注释，`get()` 中还有一处已过时的提交读集说明。

2026-12-15 步骤 3.2 已验收。用 `41ed3a1` 在独立临时目录重建，LSM 62/62、WAL 24/24、Python 16/16 通过。保留写集合冲突检查、冲突时整笔取消、可重复读首次结果缓存和回滚过滤。

2026-12-15 步骤 3.1 已验收。使用 `f9ccdc4` 的源码在独立临时目录重建引擎和 CPython 3.13 扩展，LSM 39/39、WAL 24/24、Python 16/16 通过。[C++ 用例](../test/test_lsm.cpp#L2818)验证拒绝 3、-1、4，不消耗 ID，不遗留活跃事务。[Python 用例](../sdk/test_sdk.py#L263)验证拒绝旧编号 3。

2026-12-15 步骤 2.2 已验收。使用 `da7fe99` 源码在独立临时目录重建并运行阶段②的 C++ 定向测试 39/39、CPython 3.13 测试 16/16。验证结束登记成功后仅移除对应事务，保留读已提交过滤、清库保护和线程归属检查，代码中不再引用线程槽。[A21](AUDIT.md#a21) 已解决。

2026-12-14 步骤 2.1 已验收。使用 `edabcf6` 源码重新构建，38/38 项 C++ 定向测试通过，覆盖同线程多事务、跨库、独立写、线程归属和事务创建。同步重建 CPython 3.13 扩展，Python 测试通过 16/16，含原样运行的 `test_transaction_write_conflict`。[A24](AUDIT.md#a24) 已解决。

2026-12-14 步骤 1.5 已验收，阶段①完成。`fdde5f3` 中已无 `require_direct_write_allowed` 的声明、定义或调用。在独立临时目录重新构建后，阶段①原有定向用例通过 38/38，覆盖 25 项普通写入与删除、6 项创建线程检查，以及活跃事务保护、句柄和事务创建。

2026-12-14 步骤 1.4 已验收。使用 `9df6cfe` 的实际源码在独立临时目录重新构建，运行 `LSMTest.DirectPut*:LSMTest.DirectRemove*` 通过 25/25，覆盖[批量删除独立提交](../test/test_lsm.cpp#L1589)、[回滚后重开](../test/test_lsm.cpp#L1624)、空批次、参数校验和 WAL 顺序。全仓库代码检索确认 `require_direct_write_allowed` 只剩声明和定义。

2026-12-14 步骤 1.3 已验收。使用 `9f2e224` 的源码和当时测试，在独立临时目录重新构建并运行 `LSMTest.DirectPut*:LSMTest.DirectRemove*`，24/24 通过。覆盖[单键删除与回滚](../test/test_lsm.cpp#L1539)、独立删除日志、正常重开和[墓碑写冲突](../test/test_lsm.cpp#L1575)。

2026-12-14 步骤 1.2 已验收。使用 `c1972e7` 的实际源码在独立临时目录重新构建，`LSMTest.DirectPut*` 通过 13/13。覆盖[独立批次的 ID 和 WAL 顺序](../test/test_lsm.cpp#L1381)、[事务回滚及重开](../test/test_lsm.cpp#L1424)、空批次及整批参数校验。

2026-12-14 步骤 1.1 已验收。使用 `d8de912` 的实际代码和当时测试，在独立临时目录重新构建并运行 `LSMTest.DirectPut*`，12/12 通过。覆盖[独立写与回滚](../test/test_lsm.cpp#L1255)、[同键写冲突](../test/test_lsm.cpp#L1287)和[读未提交的版本选择](../test/test_lsm.cpp#L1307)。

2026-12-14 修改前基线（`c934bf1`）。在独立临时目录用 Apple Clang 从当前 24 个 C++ 源文件重建引擎、两个测试程序和 CPython 3.13 扩展。两轮定向测试中，LSM 44 + 46 项有 4 项重复，WAL 39 + 26 项无重复，合计 151 个不同用例全部通过。Python 通过 15/16，失败与对照见 [A24](AUDIT.md#a24)。未运行全库回归，以上不计入实施进度。

复核了 [事务状态保存](../src/lsm/transation.cpp#L835)、[WAL 分组](../src/wal/wal.cpp#L244)、[刷盘](../src/memtable/memtable.cpp#L410)和[点查](../src/lsm/engine.cpp#L124)。这些路径使用事务 ID 和状态，不依赖线程槽或隔离级别枚举的磁盘编码。本轮复用现有版本选择、恢复和文件格式。
