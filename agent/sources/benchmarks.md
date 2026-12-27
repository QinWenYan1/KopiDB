# Benchmark · 逐知识点来源台账

[课程索引](../../docs/benchmarks.md) · [来源核对规则](../skills/trace-note-sources/SKILL.md) · [交付规则](../skills/deliver-note/SKILL.md)

仅记录 `docs/benchmarks.md` 与 `docs/benchmark-*.md` 的出处、测量口径和资料疑点。已核对[第 1 课《性能指标》](../../docs/benchmark-01-performance-metrics.md)的 6 个知识点。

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

## 资料分歧与待核对项

| 日期 | 笔记及锚点 | 分歧或缺口 | 适用条件与现有依据 | 下一项核查 | 处理结果 |
| --- | --- | --- | --- | --- | --- |
