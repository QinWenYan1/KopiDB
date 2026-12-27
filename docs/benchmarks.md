# 📊 KopiDB 基准测试笔记 (Benchmarking KopiDB)

> 从读懂一份报告开始，再设计并测量 KopiDB 的多线程性能。

[↑ 返回 KopiDB 文档导航](../README.md#tools-and-docs)

## [01　性能指标 (Performance Metrics)](benchmark-01-performance-metrics.md)

- **处理能力**　[吞吐量](benchmark-01-performance-metrics.md#id1) · [单次请求延迟](benchmark-01-performance-metrics.md#id2) · [并发与平均延迟](benchmark-01-performance-metrics.md#id3)
- **等待体验**　[均值的局限](benchmark-01-performance-metrics.md#id4) · [百分位数](benchmark-01-performance-metrics.md#id5) · [用指标作判断](benchmark-01-performance-metrics.md#id6)

## 02　基准测试设计 (Benchmark Design)

计划用一组读写任务，确定测试输入、线程数量和比较条件。

## 03　KopiDB 性能实战 (Benchmarking KopiDB)

计划在同一台机器上跑多线程测试，找出增加线程后吞吐量和延迟发生变化的位置。

<details>
<summary>查看 A16 历史实验与原始记录</summary>

正文中的算例均标明了测量条件或模拟假设。想核对实测数据，可以从 **A16 清理已回滚版本** 入手。

- [实验设计与结果](optimizations.md#aborted-versions) · [点查计时代码](../test/test_compact.cpp#L701-L734)
- [首次刷盘基线](../agent/benchmarks/a16-first-flush-baseline.json) · [合并基线](../agent/benchmarks/a16-baseline.json)
- [初次点查采样](../agent/benchmarks/a16-point-lookup-baseline.json) · [每轮 25 万次点查的基线](../agent/benchmarks/a16-point-lookup-250k.json)
- [优化前后逐轮数据与汇总](../agent/benchmarks/a16-release-comparison.json)

</details>

---

[回到第 1 课](benchmark-01-performance-metrics.md) · [查看出处与核对记录](../agent/sources/benchmarks.md#performance-metrics) · [↑ 返回 KopiDB 文档导航](../README.md#tools-and-docs)
