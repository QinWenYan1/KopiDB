---
name: draw-note-diagram
description: 为 KopiDB 的 RocksDB 或 Benchmark 学习笔记绘制和核验技术图。遇到字节布局、层级区间、指针关系、可见性、并发时间轴、性能分布、复杂对比或用户要求时主动使用。简单流程优先 Mermaid。
---

# 绘制可核验的 2× 技术图

仅用于[学习笔记交付](../deliver-note/SKILL.md)。先辨认写作授权。只读体检时不生成或替换图片。起草时生成临时样图，旧图和旧文的修改逐项获批后才写进仓库。

## 什么时候画 PNG

以下任一情况出现时，主动编程绘制白底 2× Retina PNG。

- **字节与内存布局**　SST 中数据块、过滤块、元索引、索引与 Footer 的实际位置，数据块共享和非共享前缀、重启点数组，跳表节点倒装指针，WAL 记录在 32 KiB 块间按 FULL、FIRST、MIDDLE、LAST 分片，WiscKey 的 key、指针和 VLog 分离布局。以所讲版本实际结构和选项为准。
- **区间与指针关系**　L0 范围重叠与 L1/L2 有序区间对比、合并时多路输入、SuperVersion 对活跃表、冻结表列表及版本的引用、序列号与快照可见性时间线。不要将对象引用关系画成实际内存地址顺序。
- **并发与性能**　单线程和多线程请求重叠时间轴、均匀和 Zipfian 热点访问分布、均值相同但 P50/P95/P99/Max 不同的延迟直方图、理想扩展线与实测或模拟的吞吐量转折。
- **明确要求或阅读困难**　用户指定配图，或仅靠正文难以在 10 秒内辨清的结构和对比。

简单的 `Put` 组提交步骤、三层接口继承、短调用链、状态变化和简单分支优先 Mermaid。不要在总览旁画重复目录的图。禁止以 ASCII 或 Unicode 字符画交付新的复杂布局、分布和时间轴。禁止用文生图模型绘制带中文标注的技术图。

## 第 1 步 · 核对图中的每个事实

按[逐知识点溯源](../trace-note-sources/SKILL.md)确定正文锚点和数据依据。先写下读者看完图应能回答的一个问题。

- **RocksDB**　查本地指定提交中的字段类型、字节数、偏移、指针方向和边界条件。逐段核算起止位置，变长字段给定明确样例。区分真实比例与结构示意，示意图注明「非等比例」。在副标题列出版本及相关选项。
- **Benchmark**　副标题明确写「模拟算例 · 100 次查询」或「A16 历史实测 · Release · macOS arm64」等口径。实测回查 `agent/benchmarks/*.json`，验证字段、单位、样本、分母与取整算法。只有整轮均值时，禁止推造请求分布或尾延迟。
- **对比图**　同一物理量使用同一刻度，时间轴标出起止，直方图标明分桶边界与纵轴含义，扩展性曲线说明理想线的单线程基准。用同一组数据复算图中结论。

## 第 2 步 · 布局与配色

逻辑画布宽 1000–1080 pt、高 640–780 pt，白底 `#FFFFFF`，横纵各放大两倍，输出宽 2000–2160 px、高 1280–1560 px。标题、坐标、箭头和图例都按逻辑坐标排版。

| 语义 | 背景与边框 | 线条、数字与强调 |
| --- | --- | --- |
| 瓶颈、冲突、慢请求、过期版本 | `#FFFBFB`、`#FECACA` | `#FB923C`、`#DC2626` |
| 优化、命中、可见版本、推荐区域 | `#F7FEFA`、`#A7F3D0` | `#10B981`、`#047857` |
| 主体数据、普通请求 | 白底 | `#3B82F6`、`#1D4ED8` |
| 文字与细网格 | `#CBD5E1` 网格 | `#0F172A`、`#334155`、`#64748B` |

从上到下安排四层。① 主标题与口径、比例尺副标题。② 左右或上下对照的圆角卡片，左上写方案名，右上放结论胶囊。③ 按比例绘制主体，颜色旁加文字或符号，避免只靠颜色区分。④ 右侧或底部放 3–4 条能从图中直接验证的短结论。

## 第 3 步 · 本地渲染

在 `/tmp/` 创建专用临时目录，源码、编译产物、辅助脚本只放这里。优先使用 macOS 系统框架，不给 KopiDB 新增依赖。用 Objective-C、AppKit 和 CoreGraphics 生成位图，优先选 `PingFangSC-Semibold` 与 `PingFangSC-Regular`。以下命令假设 `work` 指向本次临时目录，`output_png_path` 指向会话草稿区。

```bash
clang -fobjc-arc -framework Foundation -framework AppKit \
  "$work/gen_diagram.m" -o "$work/gen_diagram"
"$work/gen_diagram" "$output_png_path"
```

用 `NSBitmapImageRep` 分配 `2W × 2H` 像素。先将底层位图上下文的坐标缩放到逻辑点，确认比例只设一次。设 `H` 为逻辑高度，`cg` 为这块位图的 `CGContextRef`。先翻转原始上下文，再把它包装成声明已翻转的 AppKit 上下文。

```objc
[NSGraphicsContext saveGraphicsState];
CGContextSaveGState(cg);
CGContextScaleCTM(cg, 2.0, 2.0);  // 仅当初始坐标以像素为单位时执行
CGContextTranslateCTM(cg, 0, H);
CGContextScaleCTM(cg, 1.0, -1.0);
NSGraphicsContext *ctx =
    [NSGraphicsContext graphicsContextWithCGContext:cg flipped:YES];
[NSGraphicsContext setCurrentContext:ctx];
// 先填满白底，再绘制图形和文字。
CGContextRestoreGState(cg);
[NSGraphicsContext restoreGraphicsState];
```

仅使用 `NSAffineTransform` 翻转会让 `NSString drawInRect:` 有倒立风险。网格先画，浮层胶囊和文字背景最后画，填充设为完全不透明的 `alpha = 1.0`。导出 PNG，核对实际像素尺寸。

非 macOS 使用环境已有的 Pillow、matplotlib 或 SVG 与 `rsvg-convert`，选择能显示中文的字体，沿用相同比例和颜色。缺少渲染能力时明确报告，不能以未经目检的图交稿。

## 第 4 步 · 逐张目检

每次导出后立即用图片查看工具打开 PNG，本轮自行查看，不以文件存在或尺寸正确代替。按原图和阅读宽度分别检查。

- 中文、英文、数字正向可读，没有乱码、镜像、截断或越出胶囊。
- 刻度、线段、偏移、颜色与数据一致。箭头指向正确，标注、卡片与网格互无遮挡。
- 遮住正文，10 秒内能从标题、图例和图形说出核心对比。

有瑕疵就修改绘图程序、重新导出并再次打开检查。把视觉检查结果写入本篇交付单。

## 第 5 步 · 发布、登记与清理

草稿只放当前会话临时产物区。获准后才复制最终 PNG，文件名用描述内容的英文蛇形命名。检查引用路径大小写与实际文件一致。

| 路线 | 正式路径 | 正文引用示例 |
| --- | --- | --- |
| RocksDB | `docs/rocksdb/images/<descriptive_snake_case>.png` | `![数据块内的重启点](images/block_restart_points.png)` |
| Benchmark | `docs/images/benchmarks/<descriptive_snake_case>.png` | `![同均值下的尾延迟](images/benchmarks/latency_distribution.png)` |

在 [RocksDB 台账](../../sources/rocksdb.md) 或 [Benchmark 台账](../../sources/benchmarks.md) 的同一知识点下登记「自绘配图」、路径、数据依据、比例及检查结果。草稿标清临时状态，不把会话路径写成正式链接。无论成功或失败，用完即清理本次 `/tmp/` 下的源码、二进制和辅助文件，不删除他人文件。
