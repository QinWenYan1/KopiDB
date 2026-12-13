# KopiDB 当前计划

## 简化事务接口 · 2026-12-14

**目标**　允许一个线程同时持有多笔独立的显式事务，期间也可以直接写入同一个 DB。调用哪个对象决定操作归属。C++ 和 Python 提供读未提交、读已提交、可重复读三个隔离级别，移除实验性的 `SERIALIZABLE`。

**当前步骤**　计划待审阅，首项为 1.1 `LSM::put()`。用户逐函数写入引擎代码，助手负责相关测试、验证和协作文档。具体的绑定与文档调整随对应接口落地。旧计划在 0/21 时暂缓，本轮按下面 13 项独立计数。[现状与原方案](STATE.md#当前进度)

**预期行为**　同一线程开启 `tx1` 和 `tx2`，分别写不同的 key，再调用一次 `db.put()`。若 `tx1->abort()`、`tx2->commit()` 成功，查询应得到第二笔事务的值与普通写的值。每笔事务由创建线程显式结束。同一个句柄的副本共享同一笔事务。普通批量操作仍按批次分配 ID。

| 阶段 | 任务与改动 | 验收标准 | 状态 |
| --- | --- | --- | --- |
| ① 普通写独立执行 | 放开 `LSM` 四个写入口，清理 `require_direct_write_allowed()`。 | 同线程同库的普通写入和删除独立生效，显式事务回滚后仍可读到其结果。保留空批次、参数校验、版本分配及 WAL 行为。 | 待开始 |
| ② 同线程多笔事务 | 调整 `new_tranc()` 和结束登记，移除单一线程槽。 | 同库和跨库均可交错开启事务。结束其中一笔后，其余事务仍能操作。跨线程误用继续抛错。 | 待开始 |
| ③ 移除实验级别 | 清理 `SERIALIZABLE` 专用分支、C++ 枚举和 Python 导出。 | 三个保留级别能正确创建和查询。无效级别在分配 ID 前被拒绝。可重复读缓存及暂存写冲突检查通过回归。 | 待开始 |
| ④ 文档与回归 | 同步双语首页、使用手册和包内说明，验证 C++ 与 Python 接口。 | 示例、类型声明和运行结果一致。混合读写、回滚、重开、线程归属及剩余三级的对应测试通过。 | 待开始 |

<!-- plan-progress: 简化事务接口 -->

### ① 普通写独立执行

先去掉普通写对单一线程槽的依赖，再开放第二笔事务，避免较早的事务被槽覆盖后导致检查结果前后不一致。[A21](AUDIT.md#a21)

- [ ] **1.1** [LSM::put()](../src/lsm/engine.cpp#L1216) 移除同线程活跃事务检查。保留独立 ID、日志、数据应用、结束登记和完成标记。
- [ ] **1.2** [LSM::put_batch()](../src/lsm/engine.cpp#L1290) 放开整批写入，保留全批参数检查和输入顺序。
- [ ] **1.3** [LSM::remove()](../src/lsm/engine.cpp#L1344) 允许独立删除，仍以本次操作的 ID 写墓碑。
- [ ] **1.4** [LSM::remove_batch()](../src/lsm/engine.cpp#L1409) 允许整批独立删除，验证空批次和整批 ID。
- [ ] **1.5** 调用点清零后删除 [TranManager::require_direct_write_allowed()](../src/lsm/transation.cpp#L1263) 及[声明](../include/lsm/transaction.h#L120)，清理对应注释。

随每项修改迁移原来的拒绝用例，覆盖独立写成功、显式事务回滚、同 key 暂存写冲突和正常重开。单删与批删共用的旧用例拆开验证。[单写](../test/test_lsm.cpp#L1256) · [批写](../test/test_lsm.cpp#L1340) · [删除](../test/test_lsm.cpp#L1462)

### ② 同线程多笔事务

- [ ] **2.1** [TranManager::new_tranc()](../src/lsm/transation.cpp#L1281) 去掉第二笔事务的拒绝和线程槽赋值。每次创建独立上下文，仍由 `activeTrans_` 按 ID 管理。
- [ ] **2.2** [TranManager::add_ready_to_flush_tranc_id()](../src/lsm/transation.cpp#L1164) 只移除对应活跃事务，保留回滚名单、刷盘登记与异常保护。移除 [thread_transaction_](../include/lsm/transaction.h#L189) 及其清理逻辑。

验证同线程交错提交和回滚、同库 ID 唯一、跨库相同数字 ID 互不干扰。保留工厂创建、禁止按值复制和移动、显式结束、创建线程检查，以及有独立价值的并发用例。[同线程用例](../test/test_lsm.cpp#L2537) · [线程归属](../src/lsm/transation.cpp#L257)

### ③ 移除实验级别

以下四项分别计数，作为一次接口变更同步落地。删除 C++ 枚举时一并处理所有依赖，避免中间版本构建失败或把原来的级别静默降为可重复读。

- [ ] **3.1** [TranManager::new_tranc()](../src/lsm/transation.cpp#L1281) 在分配 ID 前仅接受原有三个受支持的级别。建议旧数值 3 和其他无效参数抛出 `std::invalid_argument`。[LSM::begin_tran()](../src/lsm/engine.cpp#L1519) 复用该检查。
- [ ] **3.2** [TranContext::commit()](../src/lsm/transation.cpp#L453) 删除专用读集校验，保留[共用写冲突检查](../src/lsm/transation.cpp#L430)和 [get() 的单键读缓存](../src/lsm/transation.cpp#L319)。
- [ ] **3.3** [isolation_level_to_string()](../src/lsm/transation.cpp#L23) 和 [IsolationLevel](../include/lsm/transaction.h#L22) 删除实验项，保留其余级别的名称与值。清理事务和引擎头文件、源文件中的实验性注释及无用依赖。
- [ ] **3.4** [bind_IsolationLevel()](../sdk/kopidb_pybind.cpp#L66) 和 [Python 类型声明](../sdk/kopidb/kopidb/core/__init__.pyi#L9) 同步删除实验入口，验证三个级别、既有拼写别名和 `get_isolation_level()`。

迁移多级别参数化测试。单独核对实验读集专属用例，移除独有断言，保留适用于其余级别的数据、冲突、回滚和 WAL 覆盖。[LSM 读集用例](../test/test_lsm.cpp#L4001) · [回滚过滤用例](../test/test_lsm.cpp#L5910) · [WAL 用例](../test/test_wal.cpp#L2070) · [Python 用例](../sdk/test_sdk.py#L244)

### ④ 文档与回归

- [ ] **4.1** 更新[中文首页](../README.md)、[英文首页](../README.en.md)、[使用手册](../docs/usage.md#concurrency-and-transactions)、[架构概览](../docs/lsm-overview.md)和 [C++ 包说明](../packaging/cpp/README.md)。说明普通写与事务句柄的边界，标明移除实验枚举对旧调用方的影响，并区分源码和已发布 SDK。
- [ ] **4.2** 独立临时目录运行受影响的 C++ 事务、WAL、存储层回归和基于新构建扩展的 Python 测试。核对三种级别的可见性、版本选择、回滚、跨线程拒绝、普通与批量操作的独立性和重开结果。记录实际运行范围和未验证项。

<!-- /plan-progress -->

## 验证记录

2026-12-14 已核对当前源码、测试、文档与绑定引用。本轮尚在计划阶段。此前隔离副本中的行为实验仅用于确定修改顺序和测试预期。
