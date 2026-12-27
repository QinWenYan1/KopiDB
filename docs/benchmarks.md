# 📊 KopiDB 基准测试笔记 (Benchmarking KopiDB)

> 从一次 `db.get()` 开始，学会读懂性能数字，再动手设计 KopiDB 的多线程实验。

## 📋 按课阅读

### [01　吞吐量与延迟 (Throughput and Latency)](benchmark-01-throughput-and-latency.md)

- **核心**
  - 用完成的操作数和整轮耗时计算 `吞吐量(Throughput)`。
  - 从调用到返回测量单次请求的 `延迟(Latency)`。
- **难点**
  - 10 个线程连续查询 10 秒，共完成 100 万次，为什么算出了 10 µs 和 100 µs 两个数？
  - 为什么数据库每秒能处理更多请求，用户却可能等得更久？

### [02　P50、P95 与 P99 (Latency Percentiles)](benchmark-02-latency-percentiles.md)

- **核心**
  - 将每次请求的耗时排序，按 `百分位数(Percentile)` 取值。
  - 用 `尾延迟(Tail Latency)` 观察少量慢请求对用户的影响。
- **难点**
  - 为什么 P95 是 5 ms，实际却有 98% 的查询在 5 ms 内完成？
  - P99 会漏掉最慢的一次查询吗？

## 🔮 后续学习路线

3. **负载模型 (Workload)**　如何选择读写比例，如何模拟大家都访问少数热门 key？
4. **多线程与扩展性 (Scalability)**　线程数翻倍，吞吐量会怎样变化？
5. **实验设计 (Experimental Design)**　如何控制变量、预热和重复实验？
6. **瓶颈分析 (Bottleneck Analysis)**　怎样验证请求在等锁、写日志还是刷盘？
7. **KopiDB 实战 (Benchmarking KopiDB)**　测量当前版本，为后续并发优化建立基线。

## 🔬 对照 KopiDB 的历史实验

正文中的算例均标明了测量条件或模拟假设。想核对实测数据，可以从 **A16 清理已回滚版本** 入手。

- [实验设计与结果](optimizations.md#aborted-versions) · [点查计时代码](../test/test_compact.cpp#L701-L734)
- [首次刷盘基线](../agent/benchmarks/a16-first-flush-baseline.json) · [合并基线](../agent/benchmarks/a16-baseline.json)
- [初次点查采样](../agent/benchmarks/a16-point-lookup-baseline.json) · [每轮 25 万次点查的基线](../agent/benchmarks/a16-point-lookup-250k.json)
- [优化前后逐轮数据与汇总](../agent/benchmarks/a16-release-comparison.json)

> 🔗 [返回 KopiDB 文档导航](../README.md#tools-and-docs)
