# Benchmark 七课 · 逐知识点来源台账

[课程索引](../../docs/benchmarks.md) · [来源核对规则](../skills/trace-note-sources/SKILL.md) · [交付规则](../skills/deliver-note/SKILL.md)

仅记录 `docs/benchmarks.md` 与 `docs/benchmark-*.md` 的出处、测量口径和资料疑点。已核对[第 2 课](../../docs/benchmark-02-latency-percentiles.md)的 5 个知识点，第 1 课尚未回填。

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

### 第 2 课 · P50、P95 与 P99

2026-12-27 核对。本次仅复算模拟算例和历史记录，未执行新的数据库测试。

| 笔记及锚点 | 待证判断 | 证据类别 | 具体出处与适用条件 | 核对结果与局限 | 自绘图及依据 |
| --- | --- | --- | --- | --- | --- |
| [第 2 课 #id1](../../docs/benchmark-02-latency-percentiles.md#id1) | 单看均值可能遗漏尾延迟 | 公开方法论或标准定义 | [Google SRE 第 4 章，Figure 4-1 及相邻讨论](https://sre.google/sre-book/service-level-objectives/) | 通过。借用解释方法，未引用其样本值 | 无 |
| [第 2 课 #id1](../../docs/benchmark-02-latency-percentiles.md#id1) | 平均延迟均为 3 ms，A 全部 3 ms，B 有两次 85 ms | 模拟算例（教学假设） | 各 100 次。A 的延迟之和为 100 × 3，B 为 90 × 1 + 8 × 5 + 2 × 85，均为 300 ms | 通过。延迟之和不代表并发执行一轮的用时 | [自绘延迟分布图](../../docs/images/benchmarks/latency_distribution.png) · 每次查询占相同横向长度，P 值按 #id2 计算。2160 × 1460，原图及阅读宽度目检通过 |
| [第 2 课 #id2](../../docs/benchmark-02-latency-percentiles.md#id2) | 最近秩法用排序后第 ⌈Np/100⌉ 个观测值 | 公开方法论或标准定义 | [R Sample Quantiles，Types 之 Type 1](https://stat.ethz.ch/R-manual/R-devel/library/stats/html/quantile.html)。样本等权，0 < p ≤ 100，概率为 p/100 | 通过。名次从 1 开始，其他算法可能插值 | 无 |
| [第 2 课 #id2](../../docs/benchmark-02-latency-percentiles.md#id2) | B 的 P50、P95、P99、Max 为 1、5、85、85 ms | 模拟算例（教学假设） | 依 #id1 的 100 个数逐一排序。101 个等权样本的 P99 取第 100 名 | 通过。5 ms 已覆盖 98 次，覆盖率可以高于 95% | 同 #id1，按名次取值 |
| [第 2 课 #id3](../../docs/benchmark-02-latency-percentiles.md#id3) | 至少 99% 的查询在 10 ms 内完成，仅 A 满足 | 模拟算例（教学假设） | 逐个统计延迟 ≤ 10 ms 的数量。A 为 100/100，B 为 98/100 | 通过。仅适用于本组条件 | 同 #id1，底部达标次数 |
| [第 2 课 #id4](../../docs/benchmark-02-latency-percentiles.md#id4) | 整轮均摊耗时为 0.412018 µs/次 | KopiDB 历史实测 | [A16 基线数据](../benchmarks/a16-point-lookup-250k.json#L51-L58) · [实验说明](../../docs/optimizations.md#aborted-versions) · [点查计时](../../test/test_compact.cpp#L701-L734)。取 `round=1`、`workload=hot`、`aborted_pct=50`，详见下方样本条件 | 通过。103.004458 ms × 1,000 ÷ 250,000 = 0.412017832 µs，四舍五入至 6 位小数。只代表该轮 | 无 |
| [第 2 课 #id4](../../docs/benchmark-02-latency-percentiles.md#id4) | `measure_a16()` 对整组计时，无法据此还原单次 P99 | KopiDB 源码路径 | [入口](../../test/test_compact.cpp#L796-L797) · [准备与时钟](../../test/test_compact.cpp#L626-L640) · [预热、循环、均摊](../../test/test_compact.cpp#L701-L734) | 通过。第 247,500 名缺少单次耗时样本。当前函数与历史测试文件的对应函数逐行一致 | 无 |
| [第 2 课 #id4](../../docs/benchmark-02-latency-percentiles.md#id4) | 单表容量、内存表总大小和 L0 文件数分别影响冻结、刷盘和合并 | KopiDB 源码路径 | [`MemTable::put()`](../../src/memtable/memtable.cpp#L44-L61) · [`LSMEngine::put()`](../../src/lsm/engine.cpp#L314-L326) · [`LSMEngine::flush()`](../../src/lsm/engine.cpp#L436-L455) | 通过。说明可能的写入路径，不能据此推断某次写入的延迟来源 | 无 |
| [第 2 课 #id5](../../docs/benchmark-02-latency-percentiles.md#id5) | 慢查询从 1 次增加到 2 次，P99 从 1 ms 变成 1,001 ms | 模拟算例（教学假设） | 各 100 次，快请求 1 ms，慢请求 1,001 ms，按 #id2 取第 99 名 | 通过。均值为 11、21 ms，P50 均为 1 ms，最大值均为 1,001 ms | 无 |

#### A16 样本条件与版本

- **历史输入**　[JSON 元数据](../benchmarks/a16-point-lookup-250k.json#L1-L17) 记录 macOS 27.2 arm64、Apple Clang 16、Release。10,000 个 key、20,000 个输入版本，每个 value 128 B。合并后单线程查 `k100002`。第 0 轮预热排除，热点 50% 回滚组有 5 轮正式记录，本例只取第 1 轮。各组预热一遍，之后每遍 10,000 次，计时 25 遍。
- **历史引擎与测试**　引擎提交 `d243747ad4802947e660ccbc4166f3265baf41cc`。用 JSON 的 `test_sha256` 核对[当时的测试文件及计时段](https://github.com/QinWenYan1/KopiDB/blob/7a9ac66172d470ba3ae665f89d846da20d277077/test/test_compact.cpp#L540-L571)，全文摘要匹配 `e4cca346720a6ec5dfa8e05a9130c875c0e86200528834a886d67ca1309b026a`。
- **本次源码核查**　KopiDB `260eb96f83b90b7b30fb55a10986c94247209670`。测试入口和写入分支的行号均对应该版本。[`measure_a16()`](../../test/test_compact.cpp#L626-L740) 与历史测试文件第 463–577 行一致。当前源码展示测量方法，数值来自历史 JSON。

## 资料分歧与待核对项

| 日期 | 笔记及锚点 | 分歧或缺口 | 适用条件与现有依据 | 下一项核查 | 处理结果 |
| --- | --- | --- | --- | --- | --- |
