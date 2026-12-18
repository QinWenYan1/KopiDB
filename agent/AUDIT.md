# KopiDB 全局问题账本

最后更新于 2026-12-18。[A27](#a27) 已解决，PyPI 已接受 macOS 15.0 目标的 wheel，公开下载和按名安装验证通过。

2026-11-19 阶段记录。A1～A5、A9 已解决，A10 已在当前版本数据范围解决，A11 已完成优化及回归验证。当前 Lab 5.5 适用的 497 项测试均已完成；A6 已完成写入口保护及回归，A8 已完成临时SST发布及重启验收；C++交付的A17安装目录问题已完成修复验收，A7 已完成保存失败保护及重试／重启验收，不能据此宣称全库无缺陷。新增 A12 为既有 Python SDK 的 macOS 动态库定位问题，已在 macOS arm64 / CPython 3.13 wheel 上验证解决。验收与性能数据见相应条目，项目状态见 [STATE.md](STATE.md)。

本文件持续记录全局发现，规则见 [audit-to-plan](skills/audit-to-plan/SKILL.md)。选择问题开始处理时，在 [PLAN.md](PLAN.md) 按编号展开执行步骤，并在这里更新状态和计划链接；验收后保留原条目，补充解决日期与证据。项目现状和全局约定见 [STATE.md](STATE.md)。

## 首次审计的范围与依据

核查事务上下文、提交／取消、事务状态、Engine 点查与批查、迭代器归并、SkipList／MemTable、Block／SST 构建、compaction、块缓存及文件工具的关键路径。结合当前代码、现有回归，以及 [Lab 5.2](https://github.com/Vanilla-Beauty/tiny-lsm/blob/lab-doc-2/src/lab5/lab5.2-Tranc-ID.md) 和本地 `reference-impl` 校正判断。

Lab 明确要求读已提交避免读到未提交数据，并允许本节跳过 WAL 持久化。WAL、Record 后续编解码、日志重放、崩溃恢复、Lab 5.5 入口初始化整合、后续 Redis/WiscKey 扩展不列入本次 bug 清单。已接受的同 key 版本编码超限抛异常、固定状态格式、调用方串行使用同一 TranContext 等约定保持不变。

这是对关键路径的一轮检查及针对性验证，不代表已经证明全库不存在其他缺陷。此前 247/247 是原有测试范围的通过记录；本轮扩大场景后新增了真实失败证据。

## 问题索引

以下时间保留为首次审计的粗估，尚未按具体修复方案复核；不作为当前排期或完成承诺。方案确定后再区分改动量与必要测试成本，不根据问题严重程度推算工期。

| 编号 | 状态 | 优先级 | 问题 | 最小修复范围 | 历史粗估 |
| --- | --- | --- | --- | --- | --- |
| [A1](#a1) | 已解决 | P1 | 写文件失败仍报告成功，刷盘误移除内存数据 | StdFile::write/create、FileObj::create_and_write 的错误传递 | 45～90 分钟 |
| [A2](#a2) | 已解决 | P1 | RC/RR/SERIALIZABLE 可以读到其他 RU 事务的未提交版本，RR 缓存可延续错误 | TranContext::get、Engine 读取策略、TranManager 状态查询的必要联动 | 2～4 小时 |
| [A3](#a3) | 已解决 | P1 | compaction 最后一批刚好落盘后，又构建空 SST 并抛异常 | LSMEngine::gen_sst_from_iter 的收尾判空 | 20～40 分钟 |
| [A4](#a4) | 已解决 | P2 | 大记录之后不同 key 无法正常换块，被提前的偏移检查拒绝 | Block::add_entry 的检查顺序，验证 SSTBuilder::add 衔接 | 20～40 分钟 |
| [A5](#a5) | 已解决（接口约束） | 待定 | 公开写入接口校验空 key／空 value，避免误用保留标记 | LSM／TranContext 写入口及批量参数预检查 | 未估时 |
| [A6](#a6) | 已解决（约定写入口保护） | 待定 | 结束尝试失败后 put/remove 仍可能追加记录，使结束记录不再位于事务日志末尾 | TranContext::put/remove 的结束尝试检查及异常路径测试 | 未估时 |
| [A7](#a7) | 已解决（约定保存失败范围） | P1 | 状态文件直接覆盖写失败会破坏旧状态，阻碍后续启动 | write_tranc_id_file 的完整写入后替换；保存失败后的重试验证 | 未估时 |
| [A8](#a8) | 已解决（约定SST发布范围） | P1 | 恢复刷盘失败可能留下正式名称的残缺 SST，阻碍下次加载 | SSTBuilder／FileObj 的文件发布与失败处理 | 未估时 |
| [A9](#a9) | 已解决（约定维护范围） | P1 | clear 删除仍打开的 WAL，后续成功写入在异常退出后丢失 | LSM::clear 与 WAL 停止／重建、事务状态重置的必要联动 | 未估时 |
| [A10](#a10) | 已解决（当前版本数据） | P1 | 普通写入的完成标记集中进同一 SST 块，6000 个独立 key 无法刷盘 | MemTable 刷盘与 Engine 完成通知；旧 SST 兼容另行处理 | 未估时 |
| [A11](#a11) | 已解决（本批倒序扫描） | P2 | 单批完成 ID 倒序通知导致待处理表重复扫描 | Engine::flush 反向访问完成 ID | 代码与定向验证约 5～10 分钟，大规模回归另计 |
| [A12](#a12) | 已解决（macOS arm64 / CPython 3.13） | P2 | macOS Python 扩展的同目录动态库定位与旧包加载器命名问题 | 当前扩展、包加载器及 wheel 安装验证 | 未估时 |
| [A13](#a13) | 已复现，首版后处理 | P1（损坏输入） | 元数据数量未校验，单 bit 损坏后把有数据的 SST 当空表 | BlockMeta 有界解码与 SST::open 布局验证 | 未估时 |
| [A14](#a14) | 已复现，首版后处理 | P1（损坏输入） | Bloom 单 bit 损坏导致点查／批查漏读，遍历仍能看到数据 | Bloom 完整性保护或 SST 元信息校验覆盖；需先确定编码方案 | 未估时 |
| [A15](#a15) | 已解决（约定引用复用范围），最终回归及对比通过 | P2（性能／空间） | 合并会解引用并再次追加已有 VLog 值 | 迭代器存储值读取、内存类型传递、Builder 引用入口与 Engine 接线 | 原始估算11个业务文件、19处函数；已完成 |
| [A16](#a16) | 优化与性能对照已验收 | P2（性能／空间） | 合并保留已回滚版本，持续搬运无效 SST 条目 | 两个 Engine 合并入口复用回滚过滤，配套安全性和性能验证 | 未估时 |
| [A17](#a17) | 已解决（macOS安装验收） | P1（C++交付） | 首次安装把lib路径当文件名，未形成预期库目录 | lsm_shared的on_install显式创建目录并指定完整目标文件名 | 未估时 |
| [A18](#a18) | 已解决（macOS工具验收） | P2（开发工具） | 覆盖率脚本不适配本机 macOS，直接清空原构建，缺少失败停止与选择测试入口 | test_coverage.sh、xmake.lua 的 coverage 配置 | 未估时 |
| [A19](#a19) | 已解决（普通SST工具验收） | P2（开发工具） | 普通无 Bloom SST 的同址分段被无序排序，网页误算 Bloom/隐藏 Footer | scripts/sst_visualize.py 的区域边界计算 | 未估时 |
| [A20](#a20) | 随库级锁方案暂缓 | P1（新锁设计） | 持有另一库的事务时，普通写互相等待可形成死锁 | 普通写取锁入口的跨库等待规则及定向用例 | 未估时 |
| [A21](#a21) | 已解决（变更联动） | 条件性 | 同线程允许多事务后，单个线程槽可能漏掉尚在进行的事务 | 先放开独立写，再移除单一线程槽 | 未估时 |
| [A22](#a22) | 已排除（现有契约） | — | 两次绝对值写入按版本取值，业务增量需另行协调 | 无需修复 | — |
| [A23](#a23) | 已排除（现有契约） | — | 读未提交查询取最大可见版本，较晚执行的低版本写入仍排在其后 | 无需修复 | — |
| [A24](#a24) | 已解决（测试预期差异） | P2 | Python 写冲突测试因同线程第二笔事务被拒绝而提前退出 | 放开同线程多笔事务，保留 Python 写冲突断言 | 随阶段② |
| [A25](#a25) | 已解决（接口改进） | SDK v0.2.0 | C++ 调用方能改写事务 ID，回滚后原 ID 仍留在活跃表 | 封装八个成员，迁移 Engine 和测试 | 随阶段③ |
| [A26](#a26) | 已知问题，旧版停止维护 | 发布校验 | Python v0.1.0 的 wheel 与随附校验值不符 | 保留证据并提示停用，暂缓追查来源 | 暂缓 |
| [A27](#a27) | 已解决（PyPI 线上验收通过） | 发布校验 | v0.2.0 的 macosx_18_0_arm64 标签不满足 PyPI 的平台规则 | 固定构建目标、复核两个动态库和 wheel 标签、重新验收发布文件 | 随 PyPI 阶段③ |

A1～A4 为已确认缺陷，确认日期为 2026-10-30。用户已确认按 A1 → A2 → A3 → A4 → 整体验收推进。A5 是接口约束改进建议，已确认随目录 5.2.3 的公开入口初始化整合处理，不计为第五项已确认缺陷，已于 2026-11-08 纳入 [PLAN](PLAN.md) 的阶段⑤，当前实现进度见 A5 条目。每进入一个新修复问题，先在聊天中写 issue 草稿供用户手动发布，再逐函数推进；没有自动创建远程 issue。具体执行与验收标准维护在 PLAN。

<a id="a1"></a>

### A1：写失败被当作刷盘成功

修复前位置：`src/utils/std_file.cpp:74` 的 write 无条件返回 true；同文件 `create:42` 忽略 write 结果；`src/utils/files.cpp:36` 的 create_and_write 未检查最终 sync 结果。

实际链路：文件写入／刷新失败 → SSTBuilder::build 仍返回 SST 对象 → MemTable::flush_last 将冻结表移除 → Engine 登记 SST。写成功的假象会造成数据丢失风险。

测试 `TranCommitTest.AuditFlushWriteFailurePreservesMemory` 在子进程内将普通文件长度限制为 512 字节，再通过正常 flush 写入大记录。实际输出为：`flush returned without error; memory before=8210, after=0, registered SSTs=1`。父进程资源限制不变；这不是崩溃恢复测试。

参考实现中 StdFile::write 也无条件返回 true，说明这是沿用代码的问题，不能据此认定它正确。

修复方向：逐层传递写入和刷新失败，让 build 抛异常；已有 flush_last 的成功后移除流程即可保留数据。验收：失败要上报，内存记录仍在，不登记失败的 SST；正常文件读写通过。

2026-10-31 首个函数准备：重新核对当前代码及本地 reference-impl，两者 write 都无条件返回 true。提供的草案保持 bool 接口，seekp 定位失败即返回 false，写入后返回流状态；最终流刷新检查仍由后续 create_and_write 处理。业务源码尚未修改，草案未执行。

已向 test/test_utils.cpp 添加 `FileTest.StdFileWritePreservesOtherBytes`（指定偏移覆盖并关闭重读，验证其他字节保留）和 `FileTest.StdFileWriteReportsFileSizeLimitFailure`（仅子进程限制文件长度，64 KiB 写入遇到真实 I/O 失败须返回 false）。构建 test_utils 成功；隔离临时目录运行 FileTest.*，10 项中 9 通过、1 失败，失败为后者的 write 返回 true，子进程退出码 2。未运行 Bloom、LSM 或其他套件，本结果仅是 write 修复前基线。日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a1-write-baseline-or2bppwa`。

**解决日期：2026-10-31。** 用户明确授权助手代修 A1，三个文件工具函数已修改并配中文注释：write 使用 seekp 并返回真实错误状态；create 传递 write 失败，保留空文件创建及打开失败原行为；create_and_write 检查最终 sync 并抛异常。SSTBuilder、MemTable、Engine 的刷盘逻辑无需修改。另修正事务状态保存函数中“write 错误检查不充分”的过时注释，无逻辑变化。

新增 `FileTest.StdFileCreateReportsWriteFailure` 与 `FileTest.CreateAndWriteReportsIoFailures`，分别验证 create 的失败传递及 FileObj 的小／大写入失败上报；二者在修改前实际均失败，日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a1-propagation-baseline-vqfv2_v2`。

加强 `TranCommitTest.AuditFlushWriteFailurePreservesMemory`：失败后检查内存字节数、原值及版本、SST 登记与层级目录；恢复资源限制后重试成功，内存正常移除，SST 中值和版本与失败前一致。修复后四个目标均构建成功，隔离目录实际运行 **197/197 通过**：File/Bloom 15、MemTable 49、SST 28、LSM 105。日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a1-validation-3h5b8e_i`，含每套件过滤器、构建日志、测试 JSON、summary.json 和源码哈希。

本轮范围：A2 的混合隔离用例、A3 的空尾部用例、A4 的换块用例仍保留且未修复，未纳入 A1 验收；11 项依赖后续入口／恢复的 LSM 用例也未运行，完整名单见日志 excluded.json。没有新增 fsync、文件替换原子性或崩溃恢复保障。

<a id="a2"></a>

### A2：未提交版本进入严格读取与缓存

章节归属：目录 **5.1.2「事务管理器」**（文章标题 Lab 5.2）正文 3.2.3 get。目录 **5.2「WAL 和崩溃恢复」**尚未开始，与本项读取隔离错误区分。

位置（2026-10-31 核对）：`src/lsm/transation.cpp:158` 的 RC 读取与 RU 共用 Engine::get(key, 0)；`:179` 的 RR 首次读取随后在 `:183` 直接缓存；`src/lsm/engine.cpp:118` 仅检查 is_aborted。

场景：已提交 k@1=old；RU 事务 2 写入 dirty 或墓碑但不提交；随后创建的 RC/RR/SERIALIZABLE 事务读取。当前会返回 dirty 或 nullopt。事务 2 取消后，RR/SERIALIZABLE 仍可返回此前缓存的错误结果。

原延期测试 `TranReadVisibilityTest.RejectsDirtyValuesAndTombstonesBeforeCaching` 已原样恢复并重新运行，失败与上述场景一致。

2026-10-31 用户已认可 A1 并要求继续，A2 开始 issue 草稿。当前调用链和历史 results.json 已复核：测试通过 new_tranc 创建所有事务，覆盖 RC/RR/SERIALIZABLE 与未提交值／墓碑的组合；首次读取返回 dirty 或 nullopt，RR/SERIALIZABLE 还会缓存错误结果。活跃集合在 new_tranc 登记、结束登记成功后移除，当前 is_aborted 只查回滚集合。本轮未重跑测试、未修改业务代码，仍未解决。

2026-10-31 用户确认 issue 并要求实现。首个草案为管理器 `should_skip_read(id, require_committed)`，具体接口、调用衔接及待补测试维护在 PLAN。再次核对本地 reference-impl：作者的 RC/RR 使用开始 ID 作为读取上限，但仅靠上限无法排除更早创建而尚未提交的 RU 事务；本地需结合事务状态。当前只交付草案，未修改业务源码，A2 仍未解决。

2026-10-31 用户提出“作者是否只假定单线程”的前提复核：当前混合隔离用例的业务操作全部在同一调用线程顺序执行，RU 事务尚未结束时再创建读事务即可触发；不需要两个线程同时访问同一上下文。重新构建 test_lsm 并只运行此用例，1 项中 1 项失败，首次读取实际 dirty、预期 old。日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a2-sequential-review-i9o1i2i1`。助手未修改业务源码；用户在本轮期间开始手写管理器接口，现有 get 调用链尚未接入该接口，本次不是新增接口的验收。

2026-11-01 管理器接口已由用户实现并通过检查；新增 3 项状态读取测试，连同 12 项相关回归全部通过。记录实际进入 SST 后回滚、后续刷盘推进检查点，should_skip_read 仍拒绝该事务；已提交事务正常放行。日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a2-manager-review-91gavzcv`。Engine 与 TranContext 尚未接入，A2 仍未解决；本轮未重复运行完整混合隔离测试，也未改业务源码。

参考核查边界：本地 reference-impl 的部分 Engine 函数仍是桩，不能据此声称已运行作者完整实现。本次另核对作者远程 master 的 [事务创建／读取](https://github.com/Vanilla-Beauty/tiny-lsm/blob/master/src/lsm/transation.cpp)、[Engine 点查](https://github.com/Vanilla-Beauty/tiny-lsm/blob/master/src/lsm/engine.cpp) 与 MemTable 点查，以及事务 Lab；这些已查材料中未发现“每个 DB 最多一笔活跃事务”或“隔离级别不可混用”的明确限制。作者 master 未在本地构建运行，不能把本地失败冒充作者运行结果。若额外约定整笔事务完全串行或禁止 RU 与严格读取混用，可避开本项案例，但这是比单线程更强的限制，不能擅自作为作者前提。

修复方向：根据读取事务的隔离要求筛选候选，严格读取排除其他仍在执行的事务及已回滚事务，先筛选再选择最大版本并缓存。不能简单将所有 is_aborted 改成“未提交即过滤”，否则会破坏 RU 的既定行为；也不能只在最终结果上过滤，丢失被遮住的有效旧版本。新状态查询接口的名称与签名在修复方案中确定，本审计不提前扩张公开接口。

验收：有效旧值和旧墓碑都能正确返回；自身暂存修改优先；RU 保持允许脏读；RC 能看到后续提交；RR 首次结果合法且重复读取稳定；覆盖 MemTable 与 SST。

2026-11-01 Engine 接入验收：新参数默认保留原读取行为，显式要求已提交时正确排除活跃记录。新增 3 项场景测试及相关回归共 30/30 通过，覆盖内存与 SST 的值／墓碑、连续过滤、提交后重查和版本上限。日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a2-engine-review-ebk97xy5`。TranContext::get 尚未选择读取要求，A2 仍未解决，进入最后一个函数及后续完整验收。

2026-11-01 已解决：三个函数均由用户实现，读取者的隔离级别决定是否排除活跃版本，过滤发生在选版本和缓存之前。新增完整事务场景覆盖 SST 的值／墓碑、RU 保留脏读、RC 后续提交可见、RR/SERIALIZABLE 的首次合法值与不存在缓存、自身暂存修改优先；原混合隔离失败用例已通过。适用 LSM 测试 115/115 通过，另列 11 个后续 Lab 用例及 A3，不宣称完整串行化或崩溃恢复。日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a2-final-review-_5j9qx4o/a2-regression`，排除清单与源码哈希在父目录。

<a id="a3"></a>

### A3：compaction 收尾误判空 builder

位置（2026-11-01 核对）：`src/lsm/engine.cpp:889` 使用 real_size()>0 判断是否还需 build；`src/sst/sst.cpp:407` 加上了 Block::cur_size，而 `src/block/block.cpp:589` 在空 Block 中也计入 2 字节条目数。

场景：合并的最后一批记录正好达到目标并生成 SST，builder 随即重置为空；循环结束后 real_size() 仍为 2，于是再调用 build，抛出 `SSTBuilder::build: Cannot build empty SST`。

测试 `TranCommitTest.AuditCompactionDoesNotBuildEmptyTail` 通过正常 put_batch/flush 触发真实 compaction，已复现上述异常。

2026-11-01 复测：A2 回归通过后，在另一隔离目录单独运行该用例，1/1 失败，仍抛 `SSTBuilder::build: Cannot build empty SST`。日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a2-final-review-_5j9qx4o/a3-baseline`。已核实远程提交 `39188fabd597a8bf15b658221806c3f2166b0460` 的 engine.cpp、sst.cpp、block.cpp 及原回归位置；在聊天中起草 issue 并提供局部记录标志方案，等待用户手写，未修改业务代码。

修复方向：按当前 builder 是否实际加入记录判断收尾，不用编码预估字节数代替“有无记录”。验收：恰好完成最后一批与仍有尾部记录两种情况均成功，不多建空 SST，合并后数据和版本保留。

2026-11-02 已解决：用户添加 has_pending_entries，并改用 get_cur_tranc_id 写入真实版本。助手扩展原回归到两种 key 及其版本，新增 TranCommitTest.CompactionPreservesTailAndSameKeyVersions，检查尾部记录、全版本及墓碑保留、历史点查和同 key 只出现在一张 SST。构建成功，适用 test_lsm 117/117 通过；未运行原 11 个后续 Lab 用例。空输入分支仅做代码检查：标志保持 false，跳过循环和收尾，返回空列表；未添加私有函数测试入口。源码在构建与测试期间未变化。日志及命令、配置、排除清单、结果和源码哈希：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a3-review-s3bcul4a`，A3 运行位于 a3-lsm-regression 子目录。助手未修改业务代码；旧 getter 注释已提示用户整理。

<a id="a4"></a>

### A4：正常换块被偏移检查抢先拒绝

位置：`src/block/block.cpp:195` 的旧块偏移检查发生在 `:205` 的容量判断之前。

场景：a 的 value 为 65530 字节，长度字段合法，第一条记录从偏移 0 开始可编码；整条记录使块内数据超过 65535 字节。接着加入不同 key 的 b，本可因容量不足返回 false，让 SSTBuilder 换新块，但当前先抛出偏移超限异常。

测试 `SSTTest.AuditDifferentKeyCanStartBlockAfterLargeEntry` 已复现 `Block::add_entry: entry offset exceeds uint16_t limit`。

2026-11-02 进入实施：构建 test_sst 并单独复测该用例，1/1 失败，仍在添加 b 时抛出上述异常。证据位于 `/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a3-review-s3bcul4a/a4-baseline`，不计为 A3 回归失败。已核实远程提交 39188fabd597a8bf15b658221806c3f2166b0460 的相关源码和测试；在聊天中交付 issue 与函数草案，业务修改及修复后验收尚未完成。

修复方向：区分“本条记录无法编码”与“旧块装不下、可以换块”；调整容量及偏移检查顺序。单条长度超限仍抛异常；force_write 的同 key 版本组超限仍抛异常，不拆分同 key，不改变持久化格式。

验收：大记录后不同 key 正常进入新块并可读回；原有同 key 超限保护仍成立。

2026-11-02 已解决：用户将容量判断移到偏移与条目数检查之前，保留最前面的单条长度检查。助手新增 BlockTest.FullBlockReturnsFalseWithoutChangingRecords，验证返回 false 不改变旧块编码、旧值仍可读取；新增 FullBlockStillRejectsUnencodableKeyAndValueLengths，验证满块也不能掩盖非法单条长度；扩展原 SST 回归检查块数为 2 及两条记录的真实版本。构建成功，完整 Block 37/37、SST 29/29 通过，旧的强制写入偏移边界和合法同 key 版本用例也通过。日志、配置、命令和结果：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a4-final-review-u_gt1j45`，两个套件各在独立目录运行。业务代码由用户修改；第 176 行旧注释仍需用户同步为“非强制写入且非空块容量不足时返回 false”，已在聊天指出，不作为功能缺陷重新记账。

<a id="a5"></a>

### A5：明确公开写入接口对空 key／空 value 的处理策略

类型：API 约束改进建议。状态：2026-11-13 已解决。2026-11-08 纳入 Lab 5.5 阶段⑤；六个公开写入口的空参数校验均已实现并验收。原记录／方向确认日期：2026-10-31。

背景：用户询问误传空 key 或空 value 的结果。现有约定将空 key 保留给内部事务标记，将空 value 解释为墓碑；这不是已确认支持普通空字符串数据的接口。本条讨论是否让公开写入口主动报参数错误，不能只因缺少额外防护就判定现有实现违反已接受契约。

实施前代码核查：`LSM::put/put_batch`（src/lsm/engine.cpp:953、958）和 `TranContext::put`（src/lsm/transation.cpp:60）没有空 key／空 value 校验；`remove` 相关入口也未拒绝空 key。空 value 会沿现有路径成为墓碑；空 key 会与保留键冲突，范围收集和 Level_Iterator 会跳过它。commit 通过 `mem.put_("", "", tranc_id_)` 写结束标记；flush_last 在 key/value 都空时收集该事务 ID。以上来自代码核查，本轮没有新增或运行测试。

已认可的方向：在 LSM 与 TranContext 的用户写入口拒绝空 key，公开 put/put_batch 拒绝空 value，通过 remove 明确删除。错误应在修改暂存表、操作记录或存储层之前上报，例如抛 std::invalid_argument；批量接口先检查全部参数再开始写入。拒绝空 value 会改变当前允许的“put 空值即删除”行为，实施时同步补充测试并更新 README。具体函数及错误处理随入口整合逐函数落实，业务代码由用户手写。

2026-11-11 已核实远程提交 ae156f7269ba30bd3d940f3ab5daa28b328a3053：TranContext::put/remove 在 transation.cpp:114／158，LSM 写入口在 engine.cpp:1055–1073，尚无上述校验。issue 草稿在聊天中交付，由用户手动发布；当前首个修改点为 TranContext::put 的前置空参数检查。

本轮进展：TranContext::put 已在操作记录和数据变化前拒绝空参数，并保留结束状态检查优先级。新增 2 项测试、迁移两项旧 put 空值删除用例为 remove，相关 7/7 通过；构建及运行期间源码／测试哈希一致。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-tran-put-validation-9gm4zsyi`。其余入口校验按最新 PLAN 放到阶段⑤末，不把这一函数通过记成 A5 全部完成。

2026-11-11 普通 LSM::put 也已拒绝空 key／空 value，位置在 ID 分配前；空值不再被当作用户删除操作。该函数编码失败的已分配 ID 会登记取消。相关参数、日志、数据、检查点及恢复测试最终 7/7 通过，详见 PLAN 与 `kopidb-direct-put-review-ssy4g0kf` 证据目录。put_batch、remove、remove_batch 及 TranContext::remove 的输入约束尚未完成，A5 仍为处理中。

2026-11-12：LSM::put_batch 已在分配 ID 和写入前检查全部空 key／value；空批次不分配 ID，后部非法参数不会应用前部合法项。相关新增 6/6 通过，证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-direct-put-batch-review-e0iphix9`。删除入口尚待实现，A5 不标记整体完成。

2026-11-12：LSM::remove 已在分配 ID 前拒绝空 key，相关参数、DELETE 日志、数据／历史版本、检查点和恢复场景 7/7 通过。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-direct-remove-review-us7jp4yl`。剩余 LSM::remove_batch 与 TranContext::remove 尚待补齐，A5 仍为处理中。

2026-11-12：LSM::remove_batch 已完成空批次与整批空 key 预检查；后部非法输入不分配 ID／写日志或删除前部值，相关新增 6/6 通过。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-direct-remove-batch-review-inf09t0f`。A5 仅剩 TranContext::remove，尚不标记整体完成。

2026-11-13 A5 验收完成：TranContext::remove 最后一处空 key 检查由用户实现，新增 2 项和既有 4 项删除测试共 6/6 通过；结束状态优先、无日志／数据副作用和后续合法操作均验证。六个写入口的输入约束全部接通，README 已同步，底层合法墓碑与内部标记未被禁止。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-lab55-final-review-6nk6rqu6/a5`。本问题关闭不代表阶段⑥整体验收已经通过。

边界：底层仍需允许合法墓碑和内部事务标记，不把拒绝空数据的检查机械加到 SkipList、MemTable、Block 或 SST。若未来需要保存普通空字符串值，需单独讨论记录类型表示，不在当前 A2 中修改编码。

<a id="a6"></a>

### A6：结束尝试失败后仍可能追加 PUT/DELETE

**解决日期：2026-11-17。** 用户在put/remove保留原结束标志检查，并在追加记录前检查末条COMMIT/ROLLBACK，拒绝结束尝试失败后的新写入；复用现有状态，未改变日志格式。两个目标构建通过，事务及WAL相关73/73通过（test_lsm49、test_wal24），含已复现的两项故障回归；正常读未提交写入、暂存、提交/取消及已结束保护保持。源码/测试在运行期间稳定，未重跑全库。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a6-final-eja7hlp5`。

2026-11-17 put阶段已验收：原结束标志判断已恢复，与新结束记录判断共同生效；test_lsm 6/6通过，test_wal两个组合用例的put断言通过，剩余失败均为remove尚未接入。当时进入remove，整体尚未完成。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a6-put-fixed-tpscs_xe`。

2026-11-17 put阶段检查：新增末条结束记录判断已拦截故障后put，但原isCommited/isAborted检查被误删，正常abort清空operations后仍能put。定向8项3通过/5失败，其中3项为原结束状态保护回归，另2项为remove尚未接入；已要求先恢复put的原检查，未进入下一函数。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a6-put-review-2x8o76md`。

2026-11-17 A7验收后，按用户“检查并下一个”进入本项，实施记录：核对当时put/remove仍只检查结束标志，commit/abort已有结束记录保护。扩充两个现有WAL故障用例并实际运行，2/2失败：暂存型事务commit失败后put/remove仍成功修改operations和temp_map_；RU abort失败后put/remove先追加operations，之后因WAL已故障抛runtime_error。日志文件和引擎数据保持原状，不能把内存追加说成新记录已写入WAL。修复范围仅两个写入口前置检查，先put后remove，业务由用户手写。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a6-baseline-pbymsj9i`。

历史发现（2026-11-10）：代码核查与异常路径推演，当时尚未做故障注入复现；未自动加入当前 PLAN 或开始修改业务代码。正常串行调用、正常提交完成后的保护已经存在，本项不把“崩溃前没有 COMMIT”误判为缺陷。

代码依据：`TranContext::commit` 先向 operations 追加 COMMIT，调用 persist_pending_wal_ 成功后才设置 isCommited（当前 transation.cpp:443、444、452）；put/remove 只检查 isCommited/isAborted，尚未检查 operations 中保留的结束尝试。commit/abort 则已经拒绝再次处理包含 COMMIT/ROLLBACK 的未完成结束尝试。

可发生的异常路径推演：RU 已成功写出 CREATE、PUT1；commit 追加 COMMIT 后，在 persist_pending_wal_ 构造未写后缀 vector（当前 transation.cpp:95）时分配失败。此时 WAL 未被调用、仍可用，已写计数未推进，isCommited 仍为 false。调用者捕获异常、释放内存后再次 put，现有检查允许把 PUT2 追加到 COMMIT 后；后缀变成 COMMIT、PUT2，随后可能按此顺序进入 WAL。该过程仅使用串行公开方法，不依赖外部直接修改 operations。

边界：真实 append/sync I/O 故障会把 WAL 标为 write_failed，后续写入被拒绝，因此不能声称任意提交失败后都会将异常顺序写入文件。内存 operations 可继续追加，与日志实际是否写出，须分别验证。

影响：当前 restore_recovery_state 草案以末条是否 COMMIT 判断提交，依赖生产路径不在结束记录后继续追加。正常流程有保障，但异常后继续使用同一上下文的规则尚未在 put/remove 中闭合；不能无条件宣称结束记录总在最后。

候选方向：写入入口在追加记录之前，拒绝已保留结束尝试的上下文；复用已有记录／状态，避免为了本项先重构整个事务模块。需补正常结束、提交／取消异常后 put/remove 的拒绝和记录不变测试，并验证预写日志之前失败且 WAL 仍可用的路径。选入修复时先交付 issue 草稿，再明确最小改动；本条不代表修复已完成。

<a id="a7"></a>

### A7：覆盖事务状态文件失败后破坏旧状态

**解决日期：2026-11-17。** 用户实现同目录临时文件完整写入并检查刷新、rename替换及成员句柄重开；错误清理不遮蔽原异常。两个目标构建成功，52/52相关测试通过（test_lsm 17、test_wal 35），含3项A7定向用例：故障前后正式状态40B→40B、完整字节保持、解除故障后重启恢复WAL数据和ID、同对象重试和读取新状态。未改变状态编码或加入fsync断电承诺。业务/测试哈希在运行期间保持一致，未重跑全库。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a7-verified-i3_6u3nd`。

2026-11-17 实施准备记录：用户确认开始修复。已核对当前文件保存段 `transation.cpp:868–880` 和远程提交 `c4cb047cca1cc35211c835e4dc203aac9f2247c4`；提供同目录临时文件写成功后替换的草案，业务由用户手写，尚未完成验收。只修改保存函数，不改编码或扩大到断电保障。

2026-11-17 修复前定向验证：test_wal/test_lsm 构建通过，A7三个用例1通过、2失败。完整旧状态仍由40B变为16B；本次新增父进程重启检查，实际捕获 `TranManager::read_tranc_id_file: invalid file length`，因此启动失败已由历史代码推导升级为实测。另一个失败为同对象部分写入后旧字节不保留；目录占用后的重试用例通过。业务尚未修改，未运行修复后验收。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a7-baseline-t187tia_`。

记录日期：2026-11-10。已确认写失败会破坏旧文件；故障解除后的再次启动将被长度校验拒绝，后者为结合实际文件长度和读取代码的推导，尚未额外执行重启探针。未自动扩展为本轮构造函数修复，不将此问题算作已解决。

write_tranc_id_file（transation.cpp:777）先以 create=true 清空正式 tranc_id 文件，再写入／刷新（781）。实际子进程故障测试将文件长度限制为 16 字节并忽略 SIGXFSZ：初始状态文件 40B，恢复保存失败后剩 16B；WAL 内容保持，新 WAL 未创建。read_tranc_id_file:800 会拒绝小于 32B 的文件，下一次启动在管理器构造阶段就会失败，尚未进入 WAL 恢复。

测试 `LSMStartupWALTest.StateSaveFailurePreservesWalAndStopsInitialization` 通过的是“报告保存失败、保留旧 WAL、不启动新写入器”，并以 RecordProperty 记录 state_bytes_before=40、state_bytes_after=16。不能把这项通过说成已验证故障解除后的自动恢复。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-lsm-startup-review-t5pta068/test_wal/results.json`。

候选方向：先完整写出临时状态文件并检查刷新，再替换正式文件；失败保留上一份有效状态。保持现有文件格式与公开接口，不借此引入版本兼容或完整断电持久性承诺。选入实施时需先交付 issue 草稿，并验证写失败／替换失败后能再次启动。

<a id="a8"></a>

### A8：SST 写失败可能留下正式名称的残缺文件

**解决日期：2026-11-17。** 用户在SSTBuilder::build先写同目录点号前缀临时文件，write/sync成功后rename，并重新open正式路径；失败不发布残缺SST。SST30、WAL启动/相关状态19、WiscKey67、LSM刷盘失败1项，共117个不同用例通过；另阈值1复测两项A8用例，共119次执行全部通过。覆盖原512B故障后重启、遗留临时文件、成功SST读/重开/删除，以及既有WiscKey值分离/合并。源码/测试哈希稳定；未加入断电保障或重跑全库。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a8-final-g4814j66`。

2026-11-17 实施准备：A6验收后，按用户“检查并下一个”进入本项。已通过真实公开API故障复现：put_batch成功写100个不同key/1B值及完整WAL；子进程限512B后flush失败，留下512B正式SST；解除故障后重启实际报 `Read beyond file size`，旧WAL完整。新增 `LSMStartupWALTest.FailedSstFlushPreservesWalAndAllowsRestart`，修复前1/1失败，已从代码疑点升级为实测缺陷。只修改SSTBuilder::build的文件发布步骤，业务由用户手写。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a8-baseline-o4pso34f`。

历史发现（2026-11-10）：来源为对构造函数直接依赖的只读核查；当时仅代码推演，尚未实际注入故障，未纳入实施。

SSTBuilder::build（sst.cpp:503）调用 FileObj::create_and_write 直接写正式 sst_N.level 路径；文件写入／刷新失败时会报告异常，但可能已留下部分内容（files.cpp:40–50）。下一次 LSMEngine 构造先扫描并打开所有此类正式文件（engine.cpp:54–75），可能在读取 WAL 前被坏 SST 挡住。已有“目录占用目标路径”的打开失败测试不会产生部分 SST，不能覆盖此情况。

历史待验证方案：低内存阈值触发恢复期间刷盘，在子进程限制文件大小制造部分 SST；解除故障后检查再次启动。若成立，评估完整写入后再发布正式文件名的方案；与 A7 同属文件失败后的完整性边界，但调用点和验证不同，不宣称现有 WAL 保留机制已解决它。

<a id="a9"></a>

### A9：clear 后成功写入仍使用已删除的 WAL，异常退出丢失新值

记录日期：2026-11-12。类型：已复现缺陷。状态：2026-11-13 已解决（独占维护范围）。已按 Lab 5.5 PLAN 阶段⑤完成必要 clear／状态／关闭联动，issue 已在聊天交付，五个函数均由用户实现并验收。与 A7/A8 的文件失败原子性问题分别记录。

已核实远程提交 `71c9d71bf584a69207d8529a4e5a1c583a70b75b`：[LSM::clear](https://github.com/QinWenYan1/KopiDB/blob/71c9d71bf584a69207d8529a4e5a1c583a70b75b/src/lsm/engine.cpp#L1313) 只调用 Engine::clear；[Engine::clear](https://github.com/QinWenYan1/KopiDB/blob/71c9d71bf584a69207d8529a4e5a1c583a70b75b/src/lsm/engine.cpp#L371-L397) 删除目录全部普通文件，包括 wal.* 和 tranc_id。管理器仍持有旧 WAL 与清理线程，文件句柄没有在删除前关闭。macOS 本轮运行中，后续小写入经旧句柄写出并返回成功，但目录里没有可供下次启动读取的 WAL。

复现：同一 LSM 实例 put("before-clear", "old") → clear() → put("after-clear", "new") → 当前查询确认 new → _Exit(0) → 新进程重开。全程单线程、无事务上下文和迭代器，不依赖 I/O 故障注入。旧 key 正确消失，新 key 实际也变为 nullopt；期望新值仍为 new。

新增测试 `LSMStartupWALTest.ClearThenDirectWriteSurvivesProcessExit` 构建成功、**0/1 通过**，RecordProperty 记录重启前 WAL 文件数为 0；相关源码和测试哈希在构建运行期间一致。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-clear-wal-baseline-g92e2ndn`。测试保留在原套件中，未禁用或削弱断言。该独立基线失败不归因于已通过 18 项检查的 commit(test_fail)。

修复方向：先显式停止旧 WAL／等待清理线程，再清空存储，重置并保存管理器的相关状态，最后启动新 WAL；不能只在 clear 后创建新日志而让旧线程和句柄继续存活。具体函数、维护前提和验收标准进入 PLAN。 2026-11-12 已按用户要求细化为 stop_wal、reset_after_clear、Engine::clear、LSM::clear 及 LSM 析构错误收尾五个函数。stop_wal 新增 3/3 通过，证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-stop-wal-review-jhief_dw`；clear 尚未接入该接口，不能标为整体修复完成。删除文件失败须报告，不能按清空成功继续重置状态；不因此承诺原子 clear 或并发 clear。

2026-11-12 A9 进展：reset_after_clear 新增 4/4 通过，保存重开后继续分配 ID 5、后续刷盘检查点推进到 5，旧 ready/aborted 已清理。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-reset-after-clear-review-cji6c5ba`。Engine::clear 错误传播、上层流程与析构收尾仍待完成，未重跑或宣称原失败回归已通过。

2026-11-13 A9 进展：Engine::clear 已正确重抛文件删除异常，新增 2/2 通过、无跳过。正常清空及 POSIX 0500 目录下真实删除失败均已验证，权限在测试后恢复。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-engine-clear-review-o8b2rd63`。上层 LSM::clear 尚未接通、析构收尾待完成，原始失败回归未重跑，A9 不标记已解决。

2026-11-13 A9 进展：LSM::clear 已按五步接通，原 ClearThenDirectWriteSurvivesProcessExit 保留原断言，从 0/1 转为 1/1。新增重复清空／ID 持久化、活跃事务拒绝、删除失败后恢复权限重试三项，本轮合计 **4/4 通过、无跳过**。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-lsm-clear-review-9f2p_bmx`。原始日志丢失场景已修复，析构错误收尾及相应失败场景尚待验收，未据此关闭整个 A9。

2026-11-13 A9 验收完成：LSM 析构补齐错误捕获，相关 **17/17 通过、无跳过**（WAL 10、LSM 7；新增 3 项真实故障用例）。覆盖停止与状态重置、正常／重复 clear、活跃事务拒绝、删除失败后重试、原始 _Exit 回归、状态保存失败后的异常展开、WAL 初始化失败后的销毁／修复重开、显式 flush 报错而析构不终止进程。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-clear-destructor-review-8bo00q9d`；最终运行源码／测试哈希稳定。

A9 在“调用方独占维护、无活跃事务和存活数据库迭代器”的已选范围内标为已解决；README 已补充该使用约定和清空失败可能部分删除数据的行为。不承诺并发／原子 clear、断电或任意文件损坏恢复，不包含 A7/A8 的文件发布与原子替换修复。

<a id="a10"></a>

### A10：内部完成标记集中写入 SST 块，普通多 key 写入也会偏移超限

记录日期：2026-11-13。类型：已复现缺陷，来自 Lab 5.5 阶段⑥整体验收。**解决日期：2026-11-14（当前版本生成的数据范围）。** Engine 与 MemTable 两个必要函数已联调 9/9，后续完整 LSM、Compact、WAL 回归全部通过。初次 0/1 和修改中 5/7 的失败证据保留；旧 SST 整理未实施，不宣称修复前数据目录中的旧标记风险已消除。普通写入口接通 WAL／完成登记后，每次独立写入都新增一个空 key、空 value 的完成标记，原路径错误地将其作为同 key 数据持久化。

远程提交 `f5cebb8e7e774d68eda7d99928084121a6c5ab81` 已通过 GitHub 读取核实：[MemTable::flush_last](https://github.com/QinWenYan1/KopiDB/blob/f5cebb8e7e774d68eda7d99928084121a6c5ab81/src/memtable/memtable.cpp#L404-L420) 收集标记 ID 后仍将标记 builder.add；[SSTBuilder::add](https://github.com/QinWenYan1/KopiDB/blob/f5cebb8e7e774d68eda7d99928084121a6c5ab81/src/sst/sst.cpp#L384-L403) 对相同 key 使用 force_write；[Block::add_entry](https://github.com/QinWenYan1/KopiDB/blob/f5cebb8e7e774d68eda7d99928084121a6c5ab81/src/block/block.cpp#L179-L212) 的数据区偏移仍只有 uint16_t。每个标记占 12B，第 5463 条起始偏移为 5462×12=65544，超过 65535。

本地新增 LSMTest.ManyIndependentWritesCanFlush：6000 个不同 key、小 value，perMem=16MiB／total=64MiB，全部写入后显式 flush_all。构建成功，实际 **0/1 通过**，抛 std::length_error，描述为 Block::add_entry: entry offset exceeds uint16_t limit。源码和测试哈希稳定。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-lab55-final-review-6nk6rqu6/marker-baseline`。不是单个业务 key 被用户写入大量版本，也不属于尚未开始的 Lab 6；这是内部标记被作为同 key 数据持久化导致的正常写入障碍。

影响：无法生成本次业务 SST；失败数据仍保留在内存，WAL 未因此被删除，不将现场描述成已发生永久数据丢失。析构会记录同类失败，单纯关闭重开查询可能依靠 WAL 重放而掩盖刷盘失败，因此必须显式验证 flush 成功。大规模 LSM／compaction 回归待修复后继续，不默默排除或记为通过。

修复范围经校正为 Engine::flush 处理纯标记无 SST 的完成通知，以及 flush_last 消费标记而不将其写入 SST。没有生产调用从 SST 空 key 标记重建完成状态；重启使用状态文件和 WAL。保留非空 key 墓碑、全部业务版本、现有编码与同业务 key 共块约束；混合表构建失败时不能提前报告完成 ID。gen_sst_from_iter 的草案仅用于清理修复前旧 SST 中的标记，本轮未实施；若继续使用含此类旧记录的数据目录，合并时仍可能聚集并超限，需要另行选择兼容处理。具体步骤与验收标准见 PLAN；已交付 issue 中原第三项应理解为旧数据兼容的可选项，不能当作本轮仍缺失的正常写入功能。

<a id="a11"></a>

### A11：完成 ID 倒序通知导致刷盘登记重复扫描

记录日期：2026-11-13。**解决日期：2026-11-14。** 用户已将 Engine::flush 的完成通知改为 rbegin/rend 反向访问。定向测试 10/10、完整 LSM 171/171、Compact 5/5、WAL 144/144 全部通过，三个此前未完成的大规模用例均已跑完。本项解决同一批已完成 ID 之间的倒序重复扫描，不承诺管理器任意状态下都具有线性复杂度。优化前的 189896ms／191736ms 是整项测试耗时；优化后的实测对比见下表。

范围说明（2026-11-14 澄清）：降序只描述一次 flush 收集到的同一批完成 ID，不是整个数据库的全局通知顺序。Engine 每次新建空 vector 并处理一张内存表；跨多次 flush，通知顺序可以是 1→2→3，也可以是 2→3→1 等。此次优化仅调整每一批内部的访问方向，不要求等待较小 ID，也不重新安排不同内存表的刷盘顺序。

调用链：SkipList 同 key 按版本降序输出，MemTable::flush_last 按该顺序收集空 key 完成标记，Engine::flush 原顺序逐个调用 add_flushed_tranc_id；管理器每次从 readyToFlushTrancIds_.begin() 扫到目标 ID，较小的已提交项只扫描而不删除。对于一批 N 个已提交 ID，通知顺序 N…1 会产生 N(N+1)/2 次左右的条目检查；N=100000 时为 5,000,050,000 次。普通删除事务同样登记为 COMMITTED，不会走较小 ABORTED 项的提前清理分支。

最小方案已调整为 Engine::flush 对完成 ID vector 使用 rbegin/rend 反向遍历，无需 sort。其依据是 Engine 每次用空 vector 接收一张 SkipList 的完成标记，标记同属空 key、按真实版本降序输出，收集过程保序。反向通知保持实际 ID 集合、最大 ID 返回值、管理器结算／回滚／检查点规则；无需更改业务记录排序。它能消除上述同批连续已提交 ID 的反复扫描，但存在其他较小未刷盘事务时，不宣称管理器整体在任意状态下都变为线性。未来若收集来源或顺序改变，应重新核对这个前提，不机械反向遍历。

优化前证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-lab55-final-regression-cgoebq38`，summary.json 记录当时已完成 493 项全部通过与 3 项未完成，interruption-summary.json 保存中断时的案例结果。当时尚未修改业务代码；用户理解后认可反向遍历，并要求 issue 与 QA。远程提交 1d6fbaf4a36d219e02ec32c189ef05e2ccd855a1 的排序、收集、通知、登记代码及 Persistence 测试入口已通过 GitHub 读取核实；文案由用户手动发布。

#### A11 耗时对照基线

2026-11-14 按用户要求保存前后实测数据；优化前测量日期为 **2026-11-13**，优化后测量日期为 **2026-11-14**。未用理论复杂度代替运行结果。

| 用例 | 优化前 | 优化后 | 比较状态 |
| --- | --- | --- | --- |
| LSMTest.Persistence | **189896 ms（189.896 秒）** | **5288 ms（5.288 秒）** | 两次均通过；约 35.91 倍 |
| CompactTest.Persistence | **191736 ms（191.736 秒）** | **5257 ms（5.257 秒）** | 两次均通过；约 36.47 倍 |

2026-11-14 优化后：同一 macOS arm64 Debug 构建方式，两个完整测试目标并行运行，并与基线一样在启动阶段并行运行 WAL 测试。两个 Persistence 的数据规模和函数体保持原样；新增的批次缺口测试位于后续，不改变其前序用例。上述倍数为优化前整项耗时除以本次整项耗时，仅表示这两次运行的观察值。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a11-review-cowmepgu/persistence-comparison.json`。十万条用例及完整大规模回归均已通过。

原始测试输出：

```text
[       OK ] LSMTest.Persistence (189896 ms)
[       OK ] CompactTest.Persistence (191736 ms)
```

测量条件：macOS arm64、Debug 构建；两个大测试目标并行运行，属于整套回归中的单项耗时，并非函数级微基准。两个 Persistence 都包含 100000 次普通 put、9999 次 remove、正常关闭刷盘、重开及查询。各目标使用独立临时数据目录；配置文件为总内存 64 MiB、单表 4 MiB、Block 32 KiB、层级比例 4、块缓存容量 1024、WiscKey 阈值 0。原构建命令、运行命令、配置及源码／测试哈希保存在上面的证据目录。 两个用例均测试正常关闭重开，不模拟异常退出：LSMTest.Persistence 使用不补零的 key 并核对存活 value；CompactTest.Persistence 使用六位补零 key，仅检查存在性，不能单凭用例名把其耗时当作 compaction 函数耗时。

优化后使用相同用例、数据规模、构建模式和并行方式复测，记录实际结果与运行条件；若条件变化需明确标注。比较整项测试耗时，不把差值全部解释为该函数的独占耗时，也不把未完成／中断用例的已运行时间填成最终结果。

A10/A11 最终验收证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a11-review-cowmepgu`。三个受影响完整目标 **320/320**（LSM 171、Compact 5、WAL 144），定向 10 项为其中的重复子集，不另计总数。此前未受影响的 8 个存储目标 **177/177**；两轮源码哈希对照只有 Engine 和 test_lsm 变化，因此复用其结果，合计 **497 项适用测试全部完成**。本轮构建／运行期间源码与测试哈希一致，未禁用用例、缩减数据或改变断言。回归结束后仅同步测试夹具及两个 Persistence 用例的目的说明，无测试逻辑变化。

三个此前未完成的大规模用例：BigPersistence **893.136s**、BigPersistence2 **1016s**、TombstoneDefaultConfig **214.390s**，均通过。首项 Persistence 的日志明确记录 SST 构建成功及重开检查点 109999；Compact 日志未发现隐藏的刷盘／合并失败。原始 JSON、构建与运行命令、配置、哈希、对比数据及汇总保存在该目录；`lab55-closure.json` 区分本轮复测与此前未受影响目标。

<a id="a12"></a>

### A12：Python SDK 在 macOS 上的动态库定位与文件名不一致

2026-11-20 已解决。移除环境变量后，旧开发扩展仍可复现 `Library not loaded: @rpath/libkopidb.so`。修正开发扩展的运行路径后，独立导入成功。发布 wheel 使用包内相对导入与 `@loader_path`；在仓库外离线安装并执行真实读写，dyld 确认加载虚拟环境中的引擎和绑定。产物与验收见 [Python SDK 计划](PLAN.md)。下列记录为历史复现。

发现日期：2026-11-14，移除 Redis 后验证保留的 Python 接口时发现。用户已把打包安排在 Lab 7 之后，本项不进入当前删除计划；涉及的加载与命名规则在本轮修改前已存在。

- 已复现：全目标构建成功后，仅设置 `PYTHONPATH=build/lib` 执行 `import lsm_pybind`，报 `Library not loaded: @rpath/liblsm_shared.so`。设置 `DYLD_LIBRARY_PATH=build/lib` 后，CRUD、事务提交／取消、刷盘和重启均通过。
- 代码依据：`xmake.lua:270` 对所有非 Windows 平台使用 `$ORIGIN`，macOS 未配置相邻动态库的有效查找路径；`xmake.lua:114` 生成 `.so`，`sdk/tinylsm/setup.py:21` 复制 `.so`，而 `sdk/tinylsm/tinylsm/core/__init__.py:19` 的 macOS 分支加载 `.dylib`。后缀不一致通过代码确认，当前未打包 wheel，不把代码核查写成 wheel 实测失败。
- 后续方向：打包时统一各平台输出、安装和加载约定，验证在干净环境中安装／导入／执行数据库操作。裸扩展设置库路径后通过，不等于安装包已经可直接发布。
- 本轮未修改 SDK 或相关 rpath 行。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-remove-redis-7tjk4sfe/smoke_python`，同时保留首次失败与显式库路径后的通过日志和命令。

<a id="sst-validation-audit-2026-11-16"></a>

### 2026-11-16：SST 损坏检测的定向全流程核查

**延期决定（2026-11-16）：** 用户明确要求本次发现的损坏检测问题全部先记账、首版上线后再逐项处理，不阻塞现有 Lab 7 主线。包括 A13、A14、下表 WiscKey mode 损坏及相关 footer／元信息校验覆盖。保持未修复状态和复现证据，不增加当前编码变更或额外防护任务；正常文件的 WiscKey 读写衔接仍按原计划完成。

范围：用户询问 open 的 magic／候选偏移／metadata hash 能否防止静默错误，并要求结合整个 DB 流程考虑。本次只核对与该问题相关的公开写入、刷盘、正常关闭、新进程重开、点查／批查／全量及谓词遍历，不是全库审计、并发审计或断电恢复验收。所有损坏均由诊断程序在数据库正常关闭后主动注入到独占目录副本；不代表未损坏文件的普通 CRUD 已出现这些失败。

实验流程：公开 LSM::put → 显式 flush_all → 验证原值 → 正常析构／退出进程 → 复制数据库 → 修改 SST 或 VLog 指定字节 → 新进程重开并调用公开查询。全部场景检查点为 1，WAL::recover 的候选事务数为 0，排除了旧内存对象、BlockCache 和 WAL 回填掩盖现象。open 检测到的异常会经 Engine 构造或查询直接传出；上层不会普遍替校验缺口兜底。

| 注入内容 | 实测结果 |
| --- | --- |
| 普通 SST 未损坏对照 | get/get_batch/全量遍历/单键范围均返回原值 |
| metadata count 1→0，只改 1 bit | SST/DB 打开成功；get/get_batch 返回 nullopt，遍历和范围为空，无异常（A13） |
| Bloom 目标 bit 1→0，只改 1 bit | SST/DB 打开成功；get/get_batch 返回 nullopt，但全量／范围遍历仍返回原值，无异常（A14） |
| Bloom 位图全部清零（本样本只有 4 个置位 bit） | 与上一项一致，作为额外诊断变体 |
| WiscKey 未损坏对照，阈值 64、原值 128B | 公开四种查询均正确返回原值 |
| WiscKey footer mode 1→0，只改 1 bit | DB 打开成功；公开四种查询均返回 12B 引用而非 128B 原值，无异常 |
| WiscKey SST 的 Block value 字节翻转 1 bit | DB 能打开，公开 get 抛 Block::decode: CRC32 mismatch |
| VLog 的 value 字节翻转 1 bit | DB 能打开，公开 get 抛 VLog::read_value: CRC mismatch |

WiscKey mode 的结果原为 Lab 7.2 核查中发现的损坏输入缺口，不另计已验收模块的新缺陷；现已随本批问题明确延期至首版后，不作为当前正常格式重开的验收阻塞。该实验只有正常的大值分离，不依赖尚未配套的 >=12 内联判定，也不是 hash 碰撞。正在开发的 resolve_value 精确引用长度规则仍按原 PLAN 完成，不混算损坏检查问题。

普通 SST 证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-sst-corruption-ifu1fwhk`。包含独立 driver、harness、编译／链接命令、全部标准输出与退出码（runs.json）、原文件布局及逐字节修改（mutations.json）、源码及链接库哈希。

WiscKey 与 CRC 对照证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-sst-validation-audit-mnoojz8t`。包含 driver、配置、构建／编译／链接命令、seed/control/mode_zero/block_byte_changed/vlog_byte_changed 日志、runs.json、mutations.json 和源码前后哈希。先重新构建 test_wisckey 刷新静态库，再链接临时诊断程序；未运行 test_lsm 或完整单元测试套件。两组源码哈希均稳定，业务源码及现有测试集未修改。

诊断成功复现问题不等于正确性验收通过；这些临时诊断用于确认事实，选中修复时应转换为对应正式测试集中的回归用例。

<a id="a13"></a>

### A13：元数据数量损坏后静默漏读

发现日期：2026-11-16。分类：已复现的损坏输入校验缺口；状态：按用户 2026-11-16 决定延期至首版之后，未修复。普通 SST 同样受影响，不归因于尚未完成的 WiscKey。

位置：`src/block/blockmeta.cpp` 的 encode_meta_to_slice／decode_meta_from_slice（当前第 60～69、85～107、133 行），以及 `src/sst/sst.cpp` 的 SST::open（当前第 90～111 行）。metadata hash 只覆盖 entries，不含 num_entries；decode 按数量解析时缺少逐字段剩余长度检查及最终完整消费检查；open 接受空 metadata。

已复现：正常 LSM 写入一个 key 并完整刷盘关闭后，将 SST metadata 数量从 1 改为 0（本样本 byte 44，01→00，仅 1 bit）；文件长度、entries 及 hash、Bloom、footer 全部保持原样。重开未抛异常，SST 块数为 0，公开 get/get_batch 返回不存在，遍历和范围返回空。预期：识别为损坏并报错，不能将有效业务数据静默隐藏。详细流程与证据见上方定向核查记录。

最小方向：BlockMeta 解码先限制数量，再逐字段检查剩余长度，并要求恰好消费 entries 区域；open 校验区段关系、拒绝不可能由 builder 生成的空元数据。可保持现有编码布局修复已复现的 count 问题；这不等于补齐所有元信息 checksum 覆盖。后续可联动修改这些函数；用户已明确本轮不并入 Lab 7.2，保留证据，首版后再确定修复方案。

<a id="a14"></a>

### A14：Bloom 位图损坏导致静默漏读及查询接口不一致

发现日期：2026-11-16。分类：已复现的损坏输入完整性缺口；状态：按用户 2026-11-16 决定延期至首版之后，未修复。正常未损坏 Bloom 的假阳性语义没有改变，本项不是 Bloom 算法在健康数据上产生假阴性。

位置：`src/utils/bloom_filter.cpp:182` 的 decode 校验头部、参数及位图长度，但没有位图 checksum；`src/sst/sst.cpp` 的 get/find_block_idx 在 Bloom 阴性时跳过读取 Block。metadata hash 不覆盖 Bloom，后续 Block CRC 没有执行机会。

已复现：正常公开写入并关闭后，只将目标 key 所需的一个 Bloom bit 从 1 清为 0（本样本 byte 1841，08→00）；其余文件内容及长度不变。重开成功，get/get_batch 返回不存在，全量和单键范围遍历仍能读到正确值，所有接口均无异常。另验证整个 bitmap 清零，结果一致。预期：发现损坏并明确处理，不能继续信任受损 Bloom 给出“key 不存在”的结论。

下一步需要明确校验覆盖与失败策略：可考虑保护 Bloom 本身，或在 SST 层统一保护 metadata（含数量）、Bloom 与 footer；不能靠增加几个偏移范围检查解决这个 bit 损坏问题。涉及编码与旧文件处理的方案要先讨论，不能擅自修改磁盘格式。footer 中合法范围内的事务 ID 变化同样未被现有 checksum 覆盖，仅静态确认、未在本次实验中注入，不将其冒充已复现案例。证据见上方定向核查记录。

## 验证记录

<a id="final-regression-2026-11-02"></a>

2026-11-02 A1～A4 最终回归：8 个目标均重新构建成功。Block 37/37、SST 29/29 为同一轮 A4 验收结果，随后运行 SkipList 31/31、MemTable 49/49、File/Bloom 15/15、BlockCache 7/7、BlockMeta 6/6、适用 LSM 117/117；总计 **291/291 通过**，无禁用用例。本轮新增 2 个 Block 用例并扩展原 SST 回归，全部针对已确认的容量／编码约定；未改业务源码。

- 每个测试目标在独立临时目录复制 config.toml，并以绝对路径运行已构建二进制。构建／测试期间源码、测试和配置哈希未变化。
- 未运行的 11 个 LSM 用例属于 LSMTest：BasicOperations、Persistence、LargeScaleOperations、IteratorOperations、MixedOperations、MonotonyPredicate、TranContextTest、Recover、BigPersistence、BigPersistence2、SmallConfigLargeDataPersistent；这些仍依赖后续公开入口初始化／WAL／恢复工作，没有删除或禁用源码。
- test_compact 未运行：当前夹具调用 init_new_wal，相关存储 compaction 回归已由 test_lsm 验证。test_wal、test_redis、test_wisckey 不在本轮已完成模块验收范围；没有将其未运行计为失败，也没有宣称相应能力已完成。
- 证据目录：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a4-final-review-u_gt1j45`。含 8 份构建日志、各目标的配置／command.json／results.json／test.log、excluded.json、summary.json，以及前后源码哈希。
- 已核对并提示两处旧注释：block.cpp:176 的 force_write 条件写反、engine.cpp:856 的 getter 说明过时。用户负责业务文件中的注释整理，不作为新功能缺陷记账。本轮通过不代表完整串行化、完整线程安全或崩溃恢复已经实现。

以下为首次审计及历史基线：

- 原混合隔离用例和新增 3 个问题用例均构建成功并实际运行，4 项均复现失败；未修改业务代码或削弱断言。
- 完整 File/Bloom 工具测试 11/11、BlockCache 7/7、BlockMeta 6/6，共 24/24 通过。
- 第一轮日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-transaction-audit-9pf2t5tg`。新增 SST 测试初次使用了不存在的 fixture 路径变量，助手已改为该 fixture 的 test_data 路径；该编译错误不属于业务缺陷。
- 修正测试并补充 I/O 现场输出后的复核日志：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-audit-confirmation-g62hkbp9`，SST 与 LSM 两个目标构建成功，分别复现 A4、A1。
- 上一轮关键存储及 LSM 回归 247/247 的日志仍保留，本轮没有重复运行整套，也没有运行依赖尚未完成 Lab 的入口／WAL／恢复用例。
- 原 24 项延期测试已全部回到 test/test_lsm.cpp，注释和函数体 SHA-256 均与原清单一致；未使用 DISABLED_ 隐藏失败。原暂存文件已清理，当前普通 test_lsm/test_sst 包含上述待修的失败用例。

<a id="a15"></a>

### A15：SST 合并重复读取并追加 VLog 原值

类型：已确认的性能／空间优化，不以此判定正常合并结果错误。2026-11-16 用户决定：先完成当前 Lab 7 PLAN，验收完成后立即转入本项优化；不是延期到首版发布以后。

已核对路径：`src/sst/sst_iterator.cpp` 的 `update_current/value/merge_sst_iterator` 将引用还原为完整值；`src/lsm/engine.cpp` 的 `gen_sst_from_iter` 将其传给 `SSTBuilder::add`，满足分离条件的原值再次追加 VLog。L0→L1 和更深层合并都经过这条路径；普通查询仍需要还原原值。作者 master 参考实现也有这条路径。代码调用链与本轮2/2正常合并测试相符：内联触发记录不追加原值时，L0→L1的VLog大小为880→1760B，深层合并为1760→2640B。正常读取、版本／墓碑／回滚过滤与重开均通过；这是小规模重复写入基线，不是吞吐量基准。原始证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-wisckey-compaction-review-x2qi3o3f`。

#### 方案评估（2026-11-16 实施前记录）

2026-11-16 用户要求先评估影响。当前大值路径为 SstIterator 解引用 → 合并完整值 → SSTBuilder::add 再次追加 VLog，因此增加的是合并期间的读、写和无 GC 下的空间占用；不是每次用户 get 都额外执行一次合并。目标仍需搬 key、真实版本、墓碑和内联小值，只有已经在 VLog 中的值能够直接复用引用。

候选 A（复用现有迭代器，后续实施优先考虑）：构造时独立选择原值／存储值读取模式，默认保留普通查询行为；SstIterator/Concact 保存模式，L0 merge 尊重该模式；SearchItem 增加内存中的引用类型标志，Base 默认非引用、Heap/Concact/TwoMerge 转发当前输出类型。不能复用 keep_all_versions 作为读取模式。Builder 增加引用直写入口并提取共用写块逻辑；两个 Engine 合并入口及 gen_sst_from_iter 接线。原有归并比较与推进算法可以保留，SkipList/MemTable/Level/WAL 不需跟着重写。

静态估算：约 11 个业务文件（5 头文件＋6 cpp），约 19 处函数级新增／修改，约 120～250 行实现和声明变更，教学注释与测试另计；多数是构造参数或类型转发。这是范围估计，不是已经完成或工时承诺。引用类型仅存在于内存，磁盘仍使用 12B 引用，不改变已确认的持久化格式。

候选 B：专用 Engine 原始条目归并可缩至约 4 个业务文件；但全量收集排序会让 L1+ 失去现有流式内存特性，流式版本则需新增跨块／跨表游标和堆驱动。不能只因文件少就称其改动更小，目前不优先建议另写一套归并。

验收必须包含 L0→L1 与更深层、普通/WiscKey 混合、普通 SST 的 12B 原文、墓碑/MVCC/来源优先级、跨块跨输出表、关闭 WiscKey 后还原原值、正常重开；仅既有引用的合并应保持 VLog 尾位置不增，还须确认没有隐式读取 VLog。开启模式下能否始终保留既有引用、阈值变化语义等在具体方案中明确；关闭后生成普通 SST 必然要读取原值。尚未修改业务代码、未运行优化测试。用户已确定紧接当前 Lab 7 PLAN 验收后实施；具体接口与步骤在届时计划中展开。

2026-11-16 A15 排期更新：前置 Lab 7 原计划已验收（547个不同用例＋3次非零阈值复测，全部通过；证据见 `/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-lab7-final-etei3pmh`）。本项成为下一任务，尚未改造引用传递或宣称完成优化；进入实施前按约定准备issue与逐函数计划。

2026-11-16 A15 启动：用户要求先issue再计划，当前已进入 [PLAN](PLAN.md) 的6阶段方案，0/6验收。19处函数/11个业务文件范围经独立只读复核；拟采用ValueReadMode区分原值/存储值，类型标志只在内存，原值/引用双写入口共用组块逻辑。目标正阈值时保留已有引用、内联原值按当前阈值处理；目标0沿用解引用路径。issue使用已通过GitHub连接工具核实的提交 `b774ee6f4b74a0f960440eed20077e319ed617c6`，源文件与测试链接可访问；本机git网络查询失败后使用连接工具完成核实。issue仅在聊天交付，未发布。没有业务修改或本轮新测试结果。

2026-11-16 A15 优化前计时基线完成：`WiscKeyCompactionBenchmarkDeathTest.MeasuresReferenceCompactionCost` 定向1/1通过，预热1轮、正式5轮。四张L0、10000个key×4096B、阈值64，Debug；同一seed每轮复制新目录，计时仅Engine::flush（含内联触发记录的固定刷盘开销），生成／复制／打开／put／逐条读取校验均在计时外。正式耗时ms依次3186.886583、3160.391500、3181.784583、3167.836667、3180.269917；中位数3180.269917ms。每轮VLog41200000→82400000B，新增41200000B（约39.3MiB），这是文件增长而非物理磁盘I/O。所有原值／版本与合并状态均正确。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-baseline-ike5lafd`，包含旧二进制和完整复测材料。未更改业务源码，优化尚未实现；下一步给出BaseIterator默认类型getter草案。

2026-11-16 A15 阶段①完成：Base默认getter、SearchItem内存标志及Heap当前条目getter由用户实现。新增两项组合测试覆盖标志随key／版本／来源排序、推进、可见性及墓碑过滤保持，空/end安全；连同原迭代器测试11/11通过。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-heap-review-4b0txle4`。进度1/6，尚未接通SST原始值模式及Engine优化，不宣称已消除重复VLog读写。

2026-11-16 A15 阶段②命名及构造进展：用户确定读取模式使用Query/Compaction，分别对应还原原值／保留存储字节；先前方案中的Resolved/Stored由此命名替代，职责不变。顺序构造保存模式已检查，默认查询回归33/33通过（test_sst29＋SSTResolveValueTest4）。下一步update_current，尚未宣称合并路径已不读VLog。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-sst-ctor-review-nfjk4owe`。

2026-11-17 A15 update_current验收：Query还原原值、Compaction保留存储字节，*/->的缓存更新已通过新增2项测试及既有回归，最终35/35通过；无VLog指针的Compaction访问引用成功，Query负对照抛错。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-sst-cache-review-54mo13rt`。value()、类型getter及完整合并输入尚待后续接通，进度仍1/6，不把组件结果当作优化完成。

2026-11-17 A15 阶段②完成：SST::begin已转发读取模式及全部既有读取条件，新模式入口/MVCC组合测试与组件回归52/52通过；Query默认兼容、Compaction保留存储字节、类型标志与位置对应、无VLog依赖读取和end比较均验证。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-sst-stage2-review-tu0sghvj`。进度2/6，下一函数merge_sst_iterator；完整Engine优化尚未接通，旧性能基线保留，未重跑计时。

2026-11-17 A15 阶段③完成：TwoMerge getter及真实SST两条合并组合路径专项14/14、迭代器与LSM回归19/19，共33/33通过。Query原值与Compaction引用标志对应正确，同key版本／来源优先和墓碑规则不变；Compaction无VLog源仍可构造、比较、推进和取值。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-stage3-review-tyi99r0x`。进度3/6，下一步Builder共用写入helper；尚未接通写引用和Engine，优化后计时待最后阶段。

2026-11-17 A15 阶段④完成：用户实现add_stored_entry、add及add_vlog_ref；新增3项引用入口测试，原SST29项和WiscKey SST组件28项共57/57通过。已有引用在正阈值升降时保持存储字节及VLog尾位置，重开返回原值；混合原值/引用/墓碑、同key版本组、Bloom和元数据通过验证；非法模式/长度在修改前拒绝。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-ref-write-review-hi_0buyu`，构建成功、源码/测试哈希稳定，助手未代改业务。进度4/6；下一阶段先接通gen_sst_from_iter分流，再开启两个合并入口的Compaction模式，避免中间版本把已有引用再次当原值追加。仍是原定三个Engine函数，尚未验收Engine优化或复测性能。

2026-11-17 A15 阶段⑤进展：gen_sst_from_iter已按当前类型选择引用/原值入口，真实版本、同key不拆表、builder重建和非空收尾保持。原有Query输入相关合并9/9通过（LSM6、WiscKey3），源码/测试稳定；证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-gen-review-ds5gi974`。未新增测试或代改业务；两个合并入口尚未启用Compaction，Engine引用分支留待接线后实测，进度仍4/6。下一函数full_l0_l1_compact。

2026-11-17 A15 L0入口接通：full_l0_l1_compact给L0和L1统一传目标读取模式，相关合并10/10通过（LSM6、WiscKey4）。原样本首轮VLog880→880B；新增真实Engine混合两张L0与一张L1，源句柄无VLog仍合并成功，已有引用字节不变、输出重开原值/版本/墓碑正确，两个普通12B原值首次分离只增加61B。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-l0-review-0k8w6061`，构建通过、源码/测试稳定。深层入口尚未接通，进度仍4/6；下一函数full_common_compact。已回滚版本清理独立记为下方A16，按用户决定延期，未改变本轮合并过滤规则。

#### A15 完成验收（2026-11-17）

状态：已解决本轮约定的引用复用问题，6/6阶段验收。full_common_compact给两路Concact传递目标读取模式，至此L0和深层入口、迭代器类型转发及Builder双入口接通。Query保持原值；正阈值合并保留既有引用，新的内联原值按当前阈值分离；阈值0读取旧引用原值并输出普通SST。磁盘编码、归并比较、真实版本、墓碑及回滚读取规则保持。

新增3项WiscKeyCompactionDeathTest覆盖深层两路无VLog源、两条路径关闭模式，以及目标阈值1/4096的两条路径；已有引用按原始Block字节对照，不以“读回值相等”替代引用复用验证。小样本经过L0和深层重复合并始终880B；普通12B原值和新分离内联值按实际新增字节计量。无VLog源仅用于证明合并不读取原值，输出仍绑定当前DB的合法VLog。

最终五目标当前版本共417个不同用例：test_sst29、test_lsm171、test_wal144、test_compact5、test_wisckey68（包含新版基准）。另以阈值1复测两项读取/回滚及一项异常退出恢复，合计420次执行全部通过；零失败、禁用、跳过。两个LSM BigPersistence用例本轮未跑，不计通过；Compact自身百万级墓碑场景完整通过。运行期间源码/测试哈希稳定，用户编写业务代码，助手补测试/文档，未代改业务。SstIterator::operator*内旧注释仍待用户按已给文字整理，不阻塞行为验收。

量化对照使用完全相同的基准类/公共helper、Debug/macOS arm64、10000个key×4096B、四张L0、阈值64；功能测试结束后串行运行冻结旧二进制和新二进制，各预热1轮、正式5轮。准备/复制/打开/全量读回在计时外，计时是触发合并的Engine::flush，含固定内联记录刷盘；没有清空系统缓存，不代表冷缓存性能。

| 指标 | 历史基线 | 本次冻结旧版 | 优化后 |
| --- | --- | --- | --- |
| 中位数 | 3180.269917ms | 3242.424916ms | 121.305542ms |
| 最小～最大 | 3160.391500～3186.886583ms | 3240.818500～3249.670291ms | 120.448292～121.913375ms |
| 每轮VLog新增 | 41,200,000B | 41,200,000B | 0B |

本次耗时减少96.2588%，旧/新耗时比26.7294；相对历史基线比26.2170。结论仅适用于该引用密集负载，不外推整个DB吞吐量；VLog文件增量不等于物理磁盘I/O。旧版额外基准1/1通过，不混入当前版本420次。冻结旧二进制SHA256为`d59d6b3bdc44c982ad3c160b3a1edd27c34d7af5fb212c95cb7f13e52e258eee`；原始采集HEAD是`aa087b1e4d751c40a4d7f677abc3922886e6fc9d`，与前文用于源码引用的业务基线`b774...`分开记录。

证据目录：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a15-final-otfjap_g`，含final_summary.json、各目标日志/JSON、源码/配置与哈希、PLAN实施末版快照、两版二进制/实际命令/原始采样和benchmark_comparison.json。历史基线目录原样保留。STATE已记录能力与结果，PLAN已收尾；A16延期，未借本轮改变事务清理策略。

<a id="a16"></a>

### A16：首次刷盘与合并时清理已确认回滚的版本

**已验收（2026-11-21）**。新旧 Release 的六组同条件配对测量已完成。50% 回滚组写入条目减半，普通合并耗时中位数减少 38.87%。0% 组没有减少输出，热点和分散点查中位数分别增加 2.10% 与 1.64%。[实测报告](../docs/optimizations.md#aborted-versions) · [108 次执行记录](benchmarks/a16-release-comparison.json)。以下保留实施期间的历史记录。

范围追加：MemTable 首次写入 L0 也单独测量并过滤已确认回滚的业务记录。合并路径已通过的专项验收保留；首次刷盘已通过 Engine 入口验收（含无 SST 的通知与重开、普通/WiscKey 物理输出），Release 的两类路径性能对照待完成。

2026-11-21 两个合并入口已接入回滚过滤，阶段②专项与相关回归共 14 次执行通过。正式耗时、输出空间及点查前后对照待阶段③。

2026-11-21 旧版物理结果已复现。0% 与 50% 回滚均输出 20,000 条、3,021,873 B；后者点查返回 @5，但新 L1 仍有已回滚的 @6。见[合并原始数据](benchmarks/a16-baseline.json)和[正式点查基线（每轮 25 万次）](benchmarks/a16-point-lookup-250k.json)。尚无新版对照结果。

本项还保留了[初次点查采样](benchmarks/a16-point-lookup-baseline.json)和[首次刷盘基准](benchmarks/a16-first-flush-baseline.json)的逐轮原始数据。

2026-11-21 已纳入[当时的 A16 计划](https://github.com/QinWenYan1/KopiDB/blob/ab920dcb59d94915cd66a35d2006b8ae92bc4a6f/agent/PLAN.md)，先记录基线，再修改并进行前后对照。最初结论来自静态核查。

类型：已确认的性能／空间优化机会，不以此认定当前用户查询结果错误。状态：2026-11-17 用户明确要求先记录、留待之后处理；不加入当前 A15 引用复用计划。

当前路径：`LSMEngine::full_l0_l1_compact`、`full_common_compact` 为 SST/Concact 创建全版本迭代器，回滚回调为空。读未提交事务的记录可能已进入 SST 后才被取消，因此后续合并仍会搬运这些版本。普通查询通过 `TranManager::is_aborted/should_skip_read` 过滤它们，当前正确性不依赖合并清理。

例子：源 SST 含 `k@9=bad`（已回滚）、`k@5=old`（已提交），当前合并保留两条；后续优化可只写 `k@5`。若 `k@10` 仍未提交，必须保留，因为它之后可能提交成功。已提交的历史版本与有效墓碑也不属于本项清理对象。

已做静态核查：`BlockIterator::skip_by_tranc_id` 在全版本遍历中仍支持回调，逐条跳过回滚版本，不跳过整个 key。`abort()` 先写出必要 ROLLBACK 再登记名单，正常结束后不能重新提交；已核查相关管理器方法和上下文构造/析构，未发现新增的 manager 锁→SST 锁反向路径。合并输入全部被过滤时，现有 gen_sst_from_iter 非空收尾与 full_compact 可处理零输出。以上为代码推演，尚未修改或运行本项专项测试。

拟评估方案：两个合并入口共享并传入真实 is_aborted 回调，复用现有底层过滤；仅清理已确认回滚，不用 require_committed 把活跃事务当垃圾。保留用户查询过滤和回滚名单，因为内存、其他 SST 或合并后才回滚的事务仍需要它们。本项减少无效 SST 条目及后续搬运/扫描，不会自动回收 VLog 中的原值；VLog GC 单独设计。现有 is_aborted 每次检查会加锁，净耗时收益须测试，不能仅凭条目减少承诺提速。

后续验收要点：已回滚值/墓碑不进入新 SST，有效旧版本和活跃事务版本保持；两级合并、全部回滚零输出、查询/快照/重开正确；名单不提前删除；对照 SST 输出条目/字节与合并耗时。当前没有确定实施日期或修复耗时。

<a id="a17"></a>

### A17：首次安装将 lib 路径当作库文件名

**解决日期：2026-11-18。** 用户已修改原仓库on_install，先创建目录、按完整文件名复制库，并复制include/*内容。用户当前版本在新的隔离Release构建中通过首次/重复安装，全部安装文件路径及字节一致。独立consumer只用安装头文件/库编译，普通/WiscKey模式各写入及跨进程重开，4/4进程验证通过；源码/头文件/配置哈希稳定。验收范围macOS arm64，未代改业务或构建脚本，不宣称Windows/Linux已通过。C++接入文档于2026-11-18经用户审批后同步写入两版README，阶段③也已完成；文档命令/锚点核查通过，原示例编译运行通过。证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-a17-verified-yogc1c_h`。

2026-11-17 发现记录：C++独立接入验收发现。`xmake.lua:117–129` 的on_install直接 `os.cp(libfile, path.join(target:installdir(), "lib"))`；当目标lib路径不存在时，它被当成目标文件名，导致安装成功却没有预期的lib目录和liblsm_shared.so。

已实测：在独立临时源码副本中Release构建成功，使用全新安装前缀，install返回0；file检查prefix/lib为Mach-O arm64动态库普通文件，列举该目录实际抛NotADirectoryError。头文件首轮安装路径正确。远程源码已核对提交f7df634ff78fbba72adc37b96869ff4a3faec058。

候选修复只涉及on_install：mkdir目标目录，再按完整文件名复制库；复制include/*内容以保持重复安装布局。草案仅在临时副本应用，新前缀和重复安装均通过，安装后的独立consumer编译及普通/WiscKey模式跨进程读写全部通过；原仓库尚未修改，不标已解决。无Windows验收或全平台承诺。

证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-cpp-release-11xze0w6`，含install-layout.json、install-lib-type.txt、候选回调、consumer编译及动态依赖信息、四次运行结果。修复后仍需确认用户原仓库版本。


<a id="a18"></a>

### A18：覆盖率脚本在 macOS 上无法直接使用，运行前清空原构建

- 类型：工具适配缺口及脚本行为改进；状态：已解决（2026-11-19，macOS 工具验收），详见 [当前计划阶段①](PLAN.md)。不影响已发布 SDK 的数据库运行功能。
- 基线：`35642b6fc60c27c5ec15032d8afa9a91b7ac9560` 的 `test_coverage.sh:1–12`，已通过 GitHub 只读核对；`xmake.lua:6–12` 使用 gcov coverage 规则。
- 证据：本机 `/usr/bin/bash` 不存在；PATH 没有 lcov/genhtml；xcrun 可找到 llvm-cov 与 llvm-profdata。原脚本先 `rm -rf build/*`，再切换本仓库构建配置，并无条件运行全部测试；没有失败即停止设置。尚未为复现故意执行这份会清空 build 的脚本。
- 影响：不能直接生成预期报告；手动使用 bash 后仍需额外依赖，原构建会被清除，百万条测试会一并运行。前面失败后仍会继续尝试报告步骤，不能可靠表达本轮成功。
- 已选方案：macOS 原生 LLVM，独立源码副本构建及测试数据目录，可选择目标/过滤条件，失败明确退出。只声明选定程序已链接插桩代码的覆盖率，不把未链接代码或未执行测试伪装为全库覆盖。
- 验收：真实单/多目标生成可查看源码的报告；无效目标、零匹配及失败不会报成功；本仓库原构建、配置与业务文件不变。未加入 WiscKey 可视化或 CI。
- 本轮证据目录：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-coverage-stage1-pp23j6zj`，开始时对 1815 个原业务/测试/配置/构建及发布归档文件建立 SHA-256 基线，验收后补结果。

A18 验收结果（2026-11-19）：原生 LLVM 报告已生成，SkipList 31＋MemTable 51 共 82/82；单目标过滤额外 1/1。未知目标/选项、零匹配和临时副本人为失败正确退出，旧报告保持。24 个 HTML 页面链接完整，源快照删除后仍可查源码；1815 个原业务/测试/构建/配置/归档文件哈希不变。报告明确是已链接插桩代码的测试子集，不代表全库覆盖；未运行 --all 或百万条用例。原始沙箱缓存权限失败及通用 clang SDK 路径失败已留存，最终使用 Xcode 工具链通过。证据见上述目录 summary.json。

A18 后续范围改进（2026-11-19，用户已采纳）：无参数由两个模块扩大到全部12个test_*，精确排除4项已说明的大规模/基准用例；显式target与--all不套用默认排除。真实常规集合570/570通过，覆盖11项TwoMerge测试，行覆盖率90.53%为当前已链接插桩源码范围。四项排除未运行，不计通过。临时6用例夹具验证default/--all/显式target/已有负过滤/空过滤五种契约，原1815业务/测试/构建/配置/包文件哈希保持。完整证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-coverage-expanded-ryzeg2qq`；帮助与docs/coverage.md已同步。A18保持已解决，不将扩大范围误记为此前适配缺陷复发。


<a id="a19"></a>

### A19：普通无 Bloom SST 的可视化区域归属随哈希种子变化

- 类型：已复现的工具展示缺陷；状态：已解决（2026-11-19），验收见 [PLAN 阶段②](PLAN.md)。不影响数据库 SST 本身或引擎读取。
- 基线：已通过 GitHub 只读核对 `57381fd1141c3d4ff797b6deb0147f6ca61161f2` 的 scripts/sst_visualize.py:87–99。
- 正常输入：临时源码副本中用实际 SSTBuilder 生成普通无 Bloom SST，5 Blocks、9记录（含多版本/墓碑），引擎重新打开逐条读取与输入完全一致。文件长491B，meta=361，bloom=467，footer=467。
- 原因：`('bloom', 467)` 与 `('extra', 467)` 在set中是不同元素，按偏移排序仍同值，先后随哈希随机化变化；若extra在前，extra长度被算0，bloom反而占用24B。
- 实测：同一文件 PYTHONHASHSEED=0/1/3 正常，seed=2 出现不存在的Bloom导航并隐藏Footer；CLI仍退出0并生成网页。完整记录见 baseline-repro.json。
- 修复范围：仅普通SST固定顺序的四个区域显式取起止边界；不增加WiscKey、CRC或任意损坏输入处理。
- 验收：真实Bloom开/关、多/单Block文件逐记录/分块/事务范围对照；多哈希种子结果一致；缺参/缺文件提示及输入文件保持。
- 证据：`/var/folders/tc/r_qvpl1d1tqdqf7td2y5chlr0000gn/T/kopidb-sst-visualize-8crqx6go`。首次临时C++夹具误调用BlockIterator::is_valid导致编译失败，已改用is_end并显式保留所有版本；此为验收夹具错误，不属于业务问题。

A19 验收结果（2026-11-19）：改为固定四段边界，3份真实SST×4seed共12/12次完整HTML核对通过，同文件跨seed页面一致，输入文件不变。新增Python回归3/3；对旧脚本运行相同测试，seed2明确失败。原1817文件哈希保持，只改工具分段逻辑、补Python测试和文档；未改数据库业务/格式，未加入WiscKey或损坏输入支持。示例位于sst_html/ordinary-demo-h4871ujq，完整证据见上方目录summary.json。

<a id="a20"></a>

### A20 库级事务锁下的跨库嵌套写可能互相等待

- 2026-12-14 随库级锁方案暂缓。恢复该方案时需重新评估跨库取锁顺序。2026-11-25 的证据来自计划及调用约定推演。
- 当时的 `TranManager::require_direct_write_allowed()` 允许本线程持 A 库事务时普通写 B 库。旧方案步骤 2.2 保留这项能力，步骤 3 要求普通写取得目标库的共享锁。[原线程检查](https://github.com/QinWenYan1/KopiDB/blob/dbf052863240b0480be67f7cb0eefd9440f155f6/src/lsm/transation.cpp#L1263) · [原方案](https://github.com/QinWenYan1/KopiDB/blob/dbf052863240b0480be67f7cb0eefd9440f155f6/agent/PLAN.md)
- 触发顺序为线程一先取得 A 库可串行化事务，线程二先取得 B 库可串行化事务。线程一随后调用 `B.put()`，线程二随后调用 `A.put()`。两个调用分别等待对方持有的独占锁，各自的事务均无法执行到提交或回滚。
- 这个场景符合每线程一笔显式事务、由创建线程操作的当时规则。长等日志能够报告等待，但两把锁仍互相依赖。
- 建议在普通写取锁入口识别本线程已持有另一库事务的情形。此时对目标库尝试取锁，无法立即进入时报告竞争，让调用方先结束原事务。无活跃显式事务的普通写继续按原计划等待。该建议涉及跨库竞争时的返回行为，待用户选择。
- 验收应通过两个拥有者线程和同步信号构造相反顺序的跨库申请，验证及时返回或约定的处理行为，同时保留空闲跨库写、独立库并发和同库误用的覆盖。本轮只完成计划及代码核查。

<a id="a21"></a>

### A21 只放开同线程多笔事务时，独立写检查会漏掉较早事务

2026-12-13 在隔离副本仅去掉 `new_tranc()` 的第二笔事务拒绝分支。同线程先开 A、再开 B，普通写按约定被拒绝。B 回滚后 A 仍活跃，同库普通写却成功。当前原版在开启 B 时就会拒绝该序列。

在修改前的代码中， [创建时覆盖唯一的线程槽](https://github.com/QinWenYan1/KopiDB/blob/c934bf170852e01cef0c889f1faa4333169816c1/src/lsm/transation.cpp#L1314)，[结束时清空它](https://github.com/QinWenYan1/KopiDB/blob/c934bf170852e01cef0c889f1faa4333169816c1/src/lsm/transation.cpp#L1170)，[普通写检查](https://github.com/QinWenYan1/KopiDB/blob/c934bf170852e01cef0c889f1faa4333169816c1/src/lsm/transation.cpp#L1263) 因而看不到 A。管理器内的活跃表仍保留 A。如果保留普通写禁令，就要识别本线程在目标库中的全部活跃事务。如果两项限制同时撤销，独立写本身就符合新约定。

2026-12-14 已纳入事务接口简化计划。先移除普通写对线程槽的依赖，再允许多笔显式事务并移除单一线程槽。原版在创建第二笔时拒绝，风险仅存在于单独放开第二笔而保留原检查的过渡实现中。

2026-12-15 已解决。阶段①移除了四个普通写入口的限制。阶段②在 `edabcf6` 允许同线程多笔活跃事务，在 `da7fe99` 删除线程槽，结束时只按 ID 移除本库的对应事务。39 项 C++ 定向测试和 16 项 Python 测试全部通过，覆盖同库交错结束、跨库同号事务、独立写、读已提交过滤和清库保护。

<a id="a22"></a>

### A22 可重复读事务先后提交基于同一旧值的修改，可能丢失更新

2026-12-13 用当前代码的两个创建线程按指定顺序执行，并在临时副本放开两项入口限制后用同一线程重做。初始值 100，事务 A@2、B@3 都读到 100，分别暂存 110、120。先提交 A 后提交 B，两次均返回 true，最终值及正常重开后均为 120。

已排除。引擎收到两次写入绝对值的 PUT。[写集检查](../src/lsm/transation.cpp#L432) 比较最新写入 ID 和本事务的创建 ID。B 提交时最新 ID 是 2，未超过 B 的 3。两次增量合计为 130 是业务层的预期，超出当前[单键重复读约定](../docs/usage.md#choosing-read-write-mode)。

<a id="a23"></a>

### A23 读未提交查询选择版本号较大的普通写

2026-12-13 当前代码用两个线程、仅放开普通写限制的临时副本用同一线程，均复现。读未提交事务 A 先开始，随后普通写 `k=b` 取得较大 ID 并返回。A 再写 `k=a`，A 自己立即读到 b，提交返回 true，普通查询及正常重开后仍为 b。

已排除。[读未提交直接写入](../src/lsm/transation.cpp#L167) 沿用创建时的 ID，[读取](../src/lsm/transation.cpp#L305) 以 0 为上限参数，按最大可见版本选择。两个版本都有效时，k@6=B 优先于 k@5=A。事务 5 较晚调用 put 或 commit 都不会改变其版本号，结果符合[读未提交约定](../docs/usage.md#choosing-read-write-mode)。

<a id="a24"></a>

### A24 Python 的写冲突测试在创建第二笔事务时提前退出

2026-12-14 在 `c934bf1` 源码重建的 CPython 3.13 扩展上复现。[Python 用例](../sdk/test_sdk.py#L208)要在同一线程创建两笔读已提交事务，再让新版先提交。第二次 `begin_tran()` 触发 [new_tranc() 的限制](https://github.com/QinWenYan1/KopiDB/blob/c934bf170852e01cef0c889f1faa4333169816c1/src/lsm/transation.cpp#L1287)，抛出 `RuntimeError: TranManager::new_tranc: this thread already has active transaction 1`。此时尚未执行任何写入或提交。[C++ 用例](https://github.com/QinWenYan1/KopiDB/blob/c934bf170852e01cef0c889f1faa4333169816c1/test/test_lsm.cpp#L2537)明确要求拒绝第二笔，两个测试对入口的预期不同。

对照实验中，另一线程创建并提交第二笔事务，第一笔随后提交返回 `false`。重开后同名 key 保留新值，旧事务暂存的另一个 key 不存在。该失败没有证明写冲突判断出错。

2026-12-14 已解决。`edabcf6` 移除 `new_tranc()` 中对同线程第二笔事务的限制，C++ [同库](../test/test_lsm.cpp#L2693)和[跨库](../test/test_lsm.cpp#L2723)用例通过。用当前源码在临时目录重建 CPython 3.13 扩展，`sdk/test_sdk.py` 通过 16/16。原写冲突用例保持不变，较新事务先提交成功，较早事务整笔提交失败，未写入额外的 key。未修改已发布的包。

<a id="a25"></a>

### A25 直接改写事务 ID 会使回滚登记与活跃表错位

2026-12-17 在 `fb2b2f0` 用两个全新临时目录做单线程对照。读已提交事务 ID 为 1，正常回滚后清库成功。仅增加一行 `tx->tranc_id_ = 99;`，回滚仍返回 true，但清库抛出 `TranManager::stop_wal: active transactions must finish first`。触发条件是调用方绕过事务方法直接修改[公开字段](https://github.com/QinWenYan1/KopiDB/blob/fb2b2f05de5447d3b702becf59d91c4b6f995b26/include/lsm/transaction.h#L79-L88)。

创建时[按原 ID 登记](https://github.com/QinWenYan1/KopiDB/blob/fb2b2f05de5447d3b702becf59d91c4b6f995b26/src/lsm/transation.cpp#L1273-L1284)。回滚向管理器传入被改写的 ID，[按该 ID 移除活跃项](https://github.com/QinWenYan1/KopiDB/blob/fb2b2f05de5447d3b702becf59d91c4b6f995b26/src/lsm/transation.cpp#L1146-L1153)时原记录仍存在。

2026-12-17 已解决。提交 `8246f33` 中的八个字段均已私有化。外部程序包含 `<lsm/engine.h>` 后直接给 `tranc_id_` 赋值会得到私有成员编译错误，两个公开查询接口仍可用。正式源码的 LSM、WAL、Compact、WiscKey 常规测试合计 419/419 通过，覆盖同一事务的句柄副本、独立 ID 和跨线程拒绝。清库保护逻辑未变。

<a id="a26"></a>

### A26 Python v0.1.0 的 wheel 与发布校验值不一致

2026-12-17 核对旧版下载入口时发现。在仓库的 `dist/` 目录执行 `shasum -a 256 -c kopidb-0.1.0-cp313-cp313-macosx_18_0_arm64.whl.sha256` 返回 `FAILED`，同目录的 C++ v0.0.1 压缩包校验通过。

| 对照项 | SHA-256 |
| --- | --- |
| [GitHub v0.1.0 附件元数据](https://api.github.com/repos/QinWenYan1/KopiDB/releases/tags/v0.1.0) 的 wheel 摘要与本地同名 wheel 实算结果 | `08301bfff67dde2a3f99f75de7754a495e8aa7530196dd700ea83b627fff5b85` |
| [发布说明](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.1.0) 与本地同名校验文件写明的 wheel 预期值 | `f258e584c6aa3c5e18fa347ba1398ceb3f0018146a947af4341b3d9240c23aac` |
| GitHub 记录的校验文件本身的摘要，与本地同名校验文件实算结果相同 | `dab3ecde21861f58aab519647aa9c92f291bf304b234c717ac30a86240043fd8` |

本次比对使用 GitHub Release API 与本地文件，未重新下载或执行旧 wheel。尚无法确认哪一份对应当时的受测构建。已在双语首页与使用手册提示暂停安装该附件，提供源码构建方法。

2026-12-18 **已知问题，Python v0.1.0 停止维护。** 保留原附件、校验值与上述证据，不重打旧包，不按现有 wheel 反向修改校验值。暂缓追查来源，问题仍未解决。已核实[旧发布页](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.1.0) 顶部有中英文停用提示，[使用手册](../docs/usage.md#python-sdk) 保留警告。已独立下载并核对 [v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 的两个安装包及各自的校验文件，四个附件均与发布前的验收文件一致。

<a id="a27"></a>

### A27 PyPI 不接受原始 v0.2.0 wheel 的 macOS 18 标签

2026-12-18 维护者上传后收到 HTTP 400，未提供响应正文。复查 PyPI 项目、版本及 simple 索引均为 404。下列平台校验足以阻塞上传，尚无法确定服务器本次先拒绝了哪一项。

- [打包脚本](https://github.com/QinWenYan1/KopiDB/blob/614b194657db750ca41a2c6a3971ccfbf1fe79c0/scripts/package_cpp.sh#L142-L148) 未指定部署目标。在本机 Apple Clang 16、SDK 15.2 下用 Xmake 默认设置构建最小动态库，`otool -l` 显示 `minos 18.0`。显式指定 `--target_minver=15.0` 后为 `15.0`。
- [Python 脚本](https://github.com/QinWenYan1/KopiDB/blob/614b194657db750ca41a2c6a3971ccfbf1fe79c0/sdk/build_python_sdk.sh#L44-L52) 继承共享库的最低系统版本。原包引擎、扩展与标签三者一致，故[原有检查](https://github.com/QinWenYan1/KopiDB/blob/614b194657db750ca41a2c6a3971ccfbf1fe79c0/packaging/python/check_wheel.py#L20-L47)会通过。仅重命名文件会破坏这项一致性。
- PyPI Warehouse 的[允许版本](https://github.com/pypi/warehouse/blob/84aa1bb72ef968ef4a54b2025cada8bd0ccbf601/warehouse/utils/wheel.py#L157-L166)和[匹配条件](https://github.com/pypi/warehouse/blob/84aa1bb72ef968ef4a54b2025cada8bd0ccbf601/warehouse/utils/wheel.py#L303-L317)包括 15、不包括 18。[上传入口](https://github.com/pypi/warehouse/blob/84aa1bb72ef968ef4a54b2025cada8bd0ccbf601/warehouse/forklift/legacy.py#L1496-L1522)会对不支持的标签返回 HTTP 400。
- 临时副本中仅改变 Xmake 的最低版本参数，重编引擎与扩展。新包标签为 `macosx_15_0_arm64`，两个库的 `minos` 均为 15.0，SDK 测试 25/25 通过。实测主机为 macOS 27.2，未在 macOS 15 真机验证，尚未上传新包。

2026-12-18 [正式打包脚本](../scripts/package_cpp.sh)固定为 15.0，并在生成归档前验证实际最低版本。[发布检查](../packaging/python/check_wheel.py)会拒绝 18.0 及其他未在已核对范围内的主版本。新构建与候选包解压后内容一致，旧包和两种仅修改标签的错误样本均未通过检查。

2026-12-18 **已解决。** 维护者上传 `macosx_15_0_arm64` wheel 收到 HTTP 200。[PyPI 版本接口](https://pypi.org/pypi/kopidb/0.2.0/json) 和 [GitHub v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 提供的同名文件均与验收文件逐字节一致，SHA-256 为 `4c5f05606d41cacfc3a35e8c34b7ccc42b62b7b0b4f9b7813c8b832668ed1f96`。从 PyPI 按包名安装后，25 项 SDK 测试和双语示例的重开验证均通过。GitHub 历史附件保持不变。
