# Benchmark · 逐知识点来源台账

[课程索引](../../docs/benchmarks.md) · [来源核对规则](../skills/trace-note-sources/SKILL.md) · [交付规则](../skills/deliver-note/SKILL.md)

仅记录 `docs/benchmarks.md` 与 `docs/benchmark-*.md` 的出处、测量口径和资料疑点。已核对[第 1 课《性能指标》](#performance-metrics)与[第 2 课《基准测试设计》](#benchmark-design)。

## 核对口径

| 证据类别 | 每行至少保留 |
| --- | --- |
| 模拟算例（教学假设） | 输入、假设、时间单位、计算步骤、分母与舍入方式，说明适用条件 |
| KopiDB 历史实测 | 原始 JSON 链接、字段、样本选择、平台、提交、构建模式、负载、预热与轮数、统计量、计时区间、报告及测试代码锚点 |
| KopiDB 源码路径 | 当前提交、文件、函数和起止行、进入该路径的条件 |
| 公开方法论或标准定义 | 资料、章节、公式、符号含义、算法选择与限制 |

- 例如核对 A16 时，从[原始记录](../benchmarks/a16-release-comparison.json)追到[实验说明](../../docs/optimizations.md#aborted-versions)和[点查代码](../../test/test_compact.cpp#L701-L734)。区分单次请求、整轮平均和跨轮统计，历史实测不称本轮重测。
- 自绘图登记 `docs/images/benchmarks/` 下的文件、字段或模拟输入、比例、单位和目检结果。混用多种依据时分行记录，图内也注明数据口径。
- 方法定义、笔记推导和证据缺口只记在本页。确有引擎或测量实现疑点时，按[核查流程](../skills/verify-before-fix/SKILL.md)和[问题登记流程](../skills/audit-to-plan/SKILL.md)另行处理。

## 逐课记录

每课按课号与核对日期分组，使用 `文件名#idN` 关联正文，聊天表和下表同源。笔记链接相对于本页写成 `../../docs/benchmark-文件名.md#idN`。同一知识点有多类证据时重复锚点分行记录。

<a id="performance-metrics"></a>

### 第 1 课 · 性能指标

2026-12-28　[返回笔记](../../docs/benchmark-01-performance-metrics.md) · [返回目录](../../docs/benchmarks.md)

本次复算教学数据，核对既有 A16 文件与源码。没有重跑数据库性能测试。两个 C++ 示例按当前数据库接口编写，只展示计时范围。

| 笔记及锚点 | 待证判断 | 证据类别 | 具体出处与适用条件 | 核对结果与局限 | 自绘图及依据 |
| --- | --- | --- | --- | --- | --- |
| [第 1 课 #id1](../../docs/benchmark-01-performance-metrics.md#id1) | 吞吐量统计单位时间内完成的工作量 | 公开方法论或标准定义 | [Google SRE 第 4 章，Indicators](https://sre.google/sre-book/service-level-objectives/) | 按每次操作或每个请求选定计数单位 | 无 |
| [第 1 课 #id1](../../docs/benchmark-01-performance-metrics.md#id1) | 100 万次普通写入，耗时 5 秒 | 模拟算例（教学假设） | 1,000,000 ÷ 5 | 200,000 ops/s，示例包含 key 转换时间 | 无 |
| [第 1 课 #id2](../../docs/benchmark-01-performance-metrics.md#id2) | 单次请求延迟包含调用期间的等待 | 公开方法论或标准定义 | [Google SRE 第 4 章，Indicators](https://sre.google/sre-book/service-level-objectives/) | 取调用者发出请求至收到结果的时间 | 无 |
| [第 1 课 #id2](../../docs/benchmark-01-performance-metrics.md#id2) | 两个示例调用数据库的公开读写接口 | KopiDB 源码路径 | [`LSM::get()` 与 `LSM::put()`](../../include/lsm/engine.h#L105-L118)，提交见下 | 返回值和参数已核对。示例假设查找命中 | 无 |
| [第 1 课 #id2](../../docs/benchmark-01-performance-metrics.md#id2) | 分步延迟相加 | 模拟算例（教学假设） | 四段不重叠，2 + 3 + 4 + 1 µs | 共 10 µs，无法从外层读钟反推分步耗时 | 无 |
| [第 1 课 #id3](../../docs/benchmark-01-performance-metrics.md#id3) | 并发时整轮均摊耗时与平均延迟可以不同 | 模拟算例（教学假设） | 每组 60 ms，线程连续发起查询，各完成 6、12、8 次。练习中 10 线程各连续工作 10 秒 | 吞吐量为 100、200、约 133 ops/s。练习中两种耗时为 10、100 µs | [图 01](../../docs/images/benchmarks/concurrent_queries.png) · 共用 0–60 ms 线性时间轴，2160 × 1492，已目检 |
| [第 1 课 #id4](../../docs/benchmark-01-performance-metrics.md#id4) | 均值会隐藏尾延迟 | 公开方法论或标准定义 | [Google SRE 第 4 章，图 4-1](https://sre.google/sre-book/service-level-objectives/) | 仅参考统计方法 | 无 |
| [第 1 课 #id4](../../docs/benchmark-01-performance-metrics.md#id4) | A 和 B 平均延迟相同 | 模拟算例（教学假设） | A 为 100 × 3，B 为 90 × 1 + 8 × 5 + 2 × 85，单位为 ms | 两组延迟之和均为 300 ms，均值 3 ms | 作为图 02 的输入 |
| [第 1 课 #id5](../../docs/benchmark-01-performance-metrics.md#id5) | 最近秩法取第 ⌈Np/100⌉ 名 | 公开方法论或标准定义 | [R Sample Quantiles，Type 1](https://stat.ethz.ch/R-manual/R-devel/library/stats/html/quantile.html) | 等权样本、名次从 1 开始。插值算法可能得到其他数值 | 无 |
| [第 1 课 #id5](../../docs/benchmark-01-performance-metrics.md#id5) | B 的 P50、P95、P99 分别为 1、5、85 ms | 模拟算例（教学假设） | 按第 4 节的频数排序，第 91～98 名均为 5 ms | 98% 的请求 ≤ 5 ms。101 个样本的 P99 取第 100 名 | 作为图 02 的统计依据 |
| [第 1 课 #id6](../../docs/benchmark-01-performance-metrics.md#id6) | 在 10 ms 内完成 99% 的查询 | 模拟算例（教学假设） | 同一批 100 次查询，逐一检查延迟 ≤ 10 ms | A 100 次，B 98 次。练习中第 99 名由 1 ms 变为 1,001 ms，两组最大值均为 1,001 ms | [图 02](../../docs/images/benchmarks/latency_distribution.png) · 按次数线性绘制，2160 × 1460，沿用原图 |
| [第 1 课 #id6](../../docs/benchmark-01-performance-metrics.md#id6) | A16 的 25 万次查询只留下整轮统计，缺少单次 P99 | KopiDB 历史实测 | [样本](../benchmarks/a16-point-lookup-250k.json#L51-L58) · [报告](../../docs/optimizations.md#aborted-versions) · [计时段](../../test/test_compact.cpp#L701-L734) | 该轮按耗时排序的第 247,500 名无法还原 | 无 |
| [第 1 课 #id6](../../docs/benchmark-01-performance-metrics.md#id6) | 计时器包围整轮循环 | KopiDB 源码路径 | [`measure_a16()`](../../test/test_compact.cpp#L626-L740) | 预热在计时外，25 遍查询在计时内 | 无 |

#### A16 样本范围

- [元数据](../benchmarks/a16-point-lookup-250k.json#L1-L17)记录 macOS 27.2 arm64、Apple Clang 16、Release。单线程反复查 `k100002`，10,000 个 key、20,000 个输入版本，每个 value 为 128 B。选取 `round=1`、`aborted_pct=50`、`workload=hot`。第 0 轮预热排除，取 5 个正式样本中的第 1 个。该组先预热 10,000 次，再测 25 × 10,000 次。
- 103.004458 ms × 1,000 ÷ 250,000 ≈ 0.412018 µs/次。这个数只说明整轮均摊耗时。
- 历史引擎提交 `d243747ad4802947e660ccbc4166f3265baf41cc`。按 JSON 的 `test_sha256` 核对[对应测试文件](https://github.com/QinWenYan1/KopiDB/blob/7a9ac66172d470ba3ae665f89d846da20d277077/test/test_compact.cpp#L540-L571)。本次静态核对的 KopiDB 提交为 `3ff5bb28e2fc287ea884e9fc39133fc7f6b6f047`。

<a id="benchmark-design"></a>

### 第 2 课 · 基准测试设计

2027-01-01　[返回笔记](../../docs/benchmark-02-design.md) · [返回目录](../../docs/benchmarks.md)

核对 KopiDB `c88498c81ba0d76f80f0ad626a09a8efd18f4a51` 的配置和调用路径。本次以 4 线程与 8 线程对照实验串联三节，增补缓存顺序、预热与固定总量的算例。两张图与全部性能数字均为模拟算例，未运行新的数据库性能实验。

| 笔记及锚点 | 待证判断 | 证据类别 | 具体出处与适用条件 | 核对结果与局限 | 自绘图及依据 |
| --- | --- | --- | --- | --- | --- |
| [第 2 课 #id1](../../docs/benchmark-02-design.md#id1) | 负载需交代操作比例、选取记录的方式和数据规模 | 公开方法论或标准定义 | [YCSB Core Properties](https://github.com/brianfrankcooper/YCSB/wiki/Core-Properties) 的 recordcount、operationcount、fieldlength、readproportion、updateproportion、requestdistribution，与[负载示例](https://github.com/brianfrankcooper/YCSB/wiki/Core-Workloads) | 已核对。课堂选用 90/10 等自定义配比，不代表执行了 YCSB | 无 |
| [1.1](../../docs/benchmark-02-design.md#id1-1) | 固定操作数，混合 P95 可能落在写请求上 | 模拟算例（教学假设） | 每组 GET 与 PUT 共 100 万次。小例中 90 次读均快于 10 次写，按[最近秩法](../../docs/benchmark-01-performance-metrics.md#id5)取第 95 名 | 已复算。第 95 名属于写入，不能推断读 P95 | 无 |
| [1.2](../../docs/benchmark-02-design.md#id1-2) | 请求顺序与选取概率可以分别控制 | 模拟算例（教学假设） | 10 个 key、400 次读。均匀时每个期望 40 次。热点组 2 个 key 各 160 次，其他 8 个各 10 次 | 已复算，两组期望次数之和均为 400。随机访问的实际频数会波动 | [自绘访问分布](../../docs/images/benchmarks/key_access_distribution.png) · 两图同一纵轴，按期望次数线性绘制，2160 × 1480，已目检 |
| [1.2](../../docs/benchmark-02-design.md#id1-2) | 访问次数相同，顺序改变也会影响命中率 | 模拟算例（教学假设） | A、B 分属两块，缓存初始为空且仅容一块，每次未命中都载入所需块 | A A B B 命中 2/4，A B A B 命中 0/4。仅适用于这些条件，未测 KopiDB 的缓存 | 无 |
| [1.3](../../docs/benchmark-02-design.md#id1-3) | 记录数相同，初始数据量可以相差很大 | 模拟算例（教学假设） | 按字节算出 100,000 × (16 + value 长度)，再除以 1,048,576 换算为 MiB，四舍五入到一位小数 | 初始为 13.7 与 99.2 MiB。每次更新 144 B，100 万次累计约 137.3 MiB。未含历史版本、节点和索引，无法推算精确刷盘时刻 | 无 |
| [1.3](../../docs/benchmark-02-design.md#id1-3) | 单表冻结和总量触发刷盘各有条件 | KopiDB 源码路径 | [配置](../../config.toml#L5-L9)与[加载](../../src/config/config.cpp#L71-L76) · [`MemTable::put()`](../../src/memtable/memtable.cpp#L44-L60) · [`LSMEngine::put()`](../../src/lsm/engine.cpp#L314-L326) | 该配置为单表 4 MiB、总量 64 MiB。运行时另核对加载的配置 | 无 |
| [第 2 课 #id2](../../docs/benchmark-02-design.md#id2) | 固定总任务量，比较不同并发度的加速比 | 公开方法论或标准定义 | [HPC Wiki · Scaling](https://hpc-wiki.info/hpc/Scaling) 的 Strong Scaling 与加速比定义 · [Google Benchmark · Multithreaded Benchmarks](https://google.github.io/benchmark/user_guide.html#multithreaded-benchmarks) | 本课按工作线程数分组，统一起跑。固定工作量时，单线程耗时 ÷ 多线程耗时 = 多线程吞吐量 ÷ 单线程吞吐量 | 无 |
| [2.1](../../docs/benchmark-02-design.md#id2-1) | 各组固定总请求数，均分到每个线程 | 模拟算例（教学假设） | 100 万次分别除以 1、2、4、8、16 个线程 | 已复算。各组线程数乘以每线程任务数均为 100 万 | 无 |
| [2.2](../../docs/benchmark-02-design.md#id2-2) | 加线程后总吞吐量可能下降 | 模拟算例（教学假设） | 总量 100 万次。1、2、4、8、16 线程分别为 10、18、30、28、22 万 ops/s。理想参照为每秒 10 万次乘以线程数 | 加速比分别为 1、1.8、3、2.8、2.2。4 到 8 线程下降约 6.7%，未断言原因 | [自绘扩展性曲线](../../docs/images/benchmarks/thread_scaling.png) · 坐标线性，2160 × 1480，已目检 |
| [2.3](../../docs/benchmark-02-design.md#id2-3) | 读写在活跃表上使用同一把共享互斥锁 | KopiDB 源码路径 | [`LSM::get()`](../../src/lsm/engine.cpp#L1153-L1161) · [`LSMEngine::get()`](../../src/lsm/engine.cpp#L138-L152) · [`MemTable::get_record()`](../../src/memtable/memtable.cpp#L177-L194) 与 [`MemTable::put()`](../../src/memtable/memtable.cpp#L44-L60) | 读共享、写独占。保护范围覆盖不同的 key。锁的存在不能证明等待时间占比 | 无 |
| [2.3](../../docs/benchmark-02-design.md#id2-3) | 完整写入另有 WAL 与事务登记开销 | KopiDB 源码路径 | [`LSM::put()`](../../src/lsm/engine.cpp#L1240-L1266) · [`TranManager::write_to_wal()`](../../src/lsm/transation.cpp#L1387-L1405) · [`WAL::log()`](../../src/wal/wal.cpp#L283-L305) | WAL 内另取互斥锁。单测内存表和测整个 DB 的耗时不能直接相减归因 | 无 |
| [第 2 课 #id3](../../docs/benchmark-02-design.md#id3) | 预热、交替安排和重复采样有助于判断波动 | 公开方法论或标准定义 | [Google Benchmark User Guide](https://google.github.io/benchmark/user_guide.html) 的 Runtime and Reporting Considerations、Random Interleaving 和 Reporting Statistics | 已核对。冷启动与重复访问的测量目标不同，5 轮仅为算例 | 无 |
| [3.1](../../docs/benchmark-02-design.md#id3-1) | 对比线程数时固定输入和计时边界 | 公开方法论或标准定义 | [HPC Wiki · Strong Scaling](https://hpc-wiki.info/hpc/Scaling) · [Google Benchmark 的准备与清理](https://google.github.io/benchmark/user_guide.html) | 同一初始库、请求列表、独立副本为本课选取的控制办法，无法固定线程调度 | 无 |
| [3.2](../../docs/benchmark-02-design.md#id3-2) | 预热读与正式计时分开，写入会改变初始状态 | KopiDB 源码路径 | [点查预热及计时](../../test/test_compact.cpp#L714-L729) · [`LSMEngine::put()`](../../src/lsm/engine.cpp#L314-L326) | 仓库点查在读钟前预热一遍。单独用副本预热写入是课堂建议，未执行实验 | 无 |
| [3.2](../../docs/benchmark-02-design.md#id3-2) | 计时前的访问会影响正式结果 | 模拟算例（教学假设） | 沿用 1.2 的单块缓存，先查 A，再从 A A B B 开始计数 | 前两次 A 和第二次 B 命中，3/4。预热那次不计入分母 | 无 |
| [3.3](../../docs/benchmark-02-design.md#id3-3) | 单轮比较和多轮中位数可以方向相反 | 模拟算例（教学假设） | 4 线程为 29、30、31、30、30，8 线程为 28、34、27、29、28，单位万 ops/s。以 4 线程为分母 | 第 2 轮 +13.3%，中位数 −6.7%。两组范围重叠，不推断统计显著性 | 对应图中 4 和 8 线程的两个模拟点 |
| [3.3 练习](../../docs/benchmark-02-design.md#id3-3) | 固定每线程任务量会改变整组累计写入量 | 模拟算例（教学假设） | 每次写 16 B 的 key 与 128 B 的 value。每线程 10 万次，分别乘以 4 和 8，除以 1,048,576 换算成 MiB | 54.9 与 109.9 MiB 是累计原始字节量，不能推算峰值内存或刷盘次数。重测时 4 × 20 万与 8 × 10 万均为 80 万次 | 无 |

## 资料分歧与待核对项

| 日期 | 笔记及锚点 | 分歧或缺口 | 适用条件与现有依据 | 下一项核查 | 处理结果 |
| --- | --- | --- | --- | --- | --- |
