#include "config/config.h"
#include "logger/logger.h"
#include "lsm/engine.h"
#include "lsm/level_iterator.h"
#include "sst/concact_iterator.h"
#include "transaction_test_access.h"
#include "transaction_test_thread.h"
#include "utils/files.h"
#include "wal/record.h"
#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <future>
#include <gtest/gtest.h>
#include <iostream>
#include <latch>
#include <limits>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <vector>
#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace kopidb {

// SDK 用户只能无参提交。即使将来有人给测试参数加上默认值，也应在编译期发现。
static_assert(std::is_same_v<decltype(&TranContext::commit), bool (TranContext::*)()>);

class LSMTest : public ::testing::Test {
protected:
  // 白盒用例需要指定历史版本，部分用例还要模拟没有管理器的情况。
  // 对外行为由使用 db.begin_tran() 的用例验证。
  static TranContext make_context(uint64_t id,
                                  const std::shared_ptr<LSMEngine> &engine,
                                  const std::shared_ptr<TranManager> &manager,
                                  IsolationLevel level) {
    return TranContext(id, engine, manager, level);
  }

  void SetUp() override {
    // Create a temporary test directory
    test_dir = "test_lsm_data";
    if (std::filesystem::exists(test_dir)) {
      std::filesystem::remove_all(test_dir);
    }
    std::filesystem::create_directory(test_dir);
  }

  void TearDown() override {
    if (no_clear) {
      return;
    }
    // Clean up test directory
    if (std::filesystem::exists(test_dir)) {
      std::filesystem::remove_all(test_dir);
    }
  }
  void setNoClear() { no_clear = true; }

  std::string test_dir;
  bool no_clear = false;
};
} // namespace kopidb

using namespace ::kopidb;
using TxAccess = kopidb::TranContextTestAccess;
using kopidb::test::ThreadOwnedTransaction;
using kopidb::test::TransactionTestThread;

namespace {
using MvccRecord = std::tuple<std::string, std::string, uint64_t>;

// Engine 的公开查询要求有效管理器；存储层测试也显式准备这个依赖。
// 调用方保存返回的 shared_ptr，保证测试期间回滚名单不会提前销毁。
std::shared_ptr<TranManager>
bind_test_manager(const std::shared_ptr<LSMEngine> &engine) {
  auto manager = std::make_shared<TranManager>(engine->data_dir);
  manager->set_engine(engine);
  engine->set_tran_manager(manager);
  return manager;
}

// 原始 SST 版本用于区分“读时隐藏”和“合并时已物理清除”。
std::vector<uint64_t> physical_versions(const LSMEngine &engine,
                                        const std::string &key) {
  std::vector<uint64_t> versions;
  for (const auto &[id, sst] : engine.ssts) {
    for (auto it = sst->begin(0, true); it.is_valid(); ++it) {
      if (it->first == key) versions.push_back(it.get_cur_tranc_id());
    }
  }
  std::sort(versions.begin(), versions.end());
  return versions;
}

// 用有限的期望序列检查内容、真实版本及结束状态，避免错误实现导致测试无限遍历。
void expect_mvcc_records(BaseIterator &it,
                         const std::vector<MvccRecord> &expected) {
  for (const auto &[key, value, id] : expected) {
    ASSERT_TRUE(it.is_valid()) << key;
    EXPECT_EQ((*it).first, key);
    EXPECT_EQ((*it).second, value);
    EXPECT_EQ(it.get_cur_tranc_id(), id);
    ++it;
  }
  EXPECT_TRUE(it.is_end());
}

std::shared_ptr<HeapIterator> make_mvcc_heap(
    const std::vector<MvccRecord> &records, uint64_t read_id, bool keep_all) {
  std::vector<SearchItem> items;
  for (const auto &[key, value, id] : records)
    items.emplace_back(key, value, 0, 0, id);
  return std::make_shared<HeapIterator>(std::move(items), read_id, false,
                                        keep_all);
}

// 为点查测试建立指定层的 SST，避免依赖自动 compaction 的触发条件。
// records 按 key 升序、同 key 版本降序传入；L1+ 的文件按 key 顺序登记。
// 这里只准备合法的查询布局，不用它验证 compaction 或重启。
void add_sst_for_point_query(const std::shared_ptr<LSMEngine> &engine,
                             size_t level, size_t id,
                             const std::vector<MvccRecord> &records) {
  SSTBuilder builder(128, true);
  for (const auto &[key, value, version] : records) {
    builder.add(key, value, version);
  }
  auto sst = builder.build(id, engine->get_sst_path(id, level),
                           engine->block_cache);
  std::unique_lock<std::shared_mutex> lock(engine->ssts_mtx);
  engine->ssts.emplace(id, std::move(sst));
  if (level == 0) {
    engine->level_sst_ids[level].push_front(id);
  } else {
    engine->level_sst_ids[level].push_back(id);
  }
  engine->cur_max_level = std::max(engine->cur_max_level, level);
  engine->next_sst_id = std::max(engine->next_sst_id, id + 1);
}
} // namespace

// 目的：引用标志随记录参与堆重排，始终对应当前输出的 value。
// 两段 value 都是12B，但类型来自创建记录时传入的标志；Heap不重新识别。
// 同 key 先比版本、同版本再比来源，不能因为类型不同改变原有顺序。
TEST(IteratorMvccTest, HeapReferenceFlagFollowsOrderingAndAdvance) {
  const std::string plain_value = "hello world!";
  std::string reference(12, '\0');
  reference[0] = 64;
  reference[8] = 32;

  // 默认构造后填齐原有字段，引用标志沿用成员默认值 false。
  SearchItem plain;
  plain.key_ = "b";
  plain.value_ = plain_value;
  plain.tranc_id_ = 3;
  plain.idx_ = 0;
  plain.level_ = 0;
  std::vector<SearchItem> items{
      {"z", "", 0, 0, 7}, {"a", reference, 9, 0, 5, true},
      std::move(plain), {"a", plain_value, 1, 0, 9},
      {"a", reference, 8, 0, 9, true}};
  HeapIterator heap(std::move(items), 0, false, true);
  BaseIterator &it = heap;
  const std::vector<std::tuple<std::string, std::string, uint64_t, bool>> expected{
      {"a", reference, 9, true}, {"a", plain_value, 9, false},
      {"a", reference, 5, true}, {"b", plain_value, 3, false},
      {"z", "", 7, false}};
  for (const auto &[key, value, version, is_ref] : expected) {
    SCOPED_TRACE(key + "@" + std::to_string(version));
    ASSERT_TRUE(it.is_valid());
    EXPECT_EQ(*it, std::make_pair(key, value));
    EXPECT_EQ(*heap.operator->(), std::make_pair(key, value));
    EXPECT_EQ(it.get_cur_tranc_id(), version);
    EXPECT_EQ(it.is_vlog_ref(), is_ref);
    ++it;
  }
  EXPECT_TRUE(it.is_end());
  EXPECT_FALSE(it.is_vlog_ref());
  ++it;
  EXPECT_FALSE(it.is_vlog_ref());
}

// 目的：不可见版本、历史版本及已删除 key 被跳过后，标志仍对应新堆顶。
// 场景：a@10不可见，b@8墓碑删除整个b，c@9不可见；
// 最终只输出a@6原值、c@7引用、d@5原值。
TEST(IteratorMvccTest, HeapReferenceFlagFollowsVisibilityAndDeletion) {
  const std::string plain_value = "hello world!";
  std::string reference(12, '\0');
  reference[0] = 64;
  reference[8] = 32;
  const std::vector<SearchItem> items{
      {"d", plain_value, 0, 0, 5}, {"b", reference, 0, 0, 3, true},
      {"a", reference, 0, 0, 4, true}, {"c", plain_value, 0, 0, 9},
      {"a", reference, 0, 0, 10, true}, {"b", "", 0, 0, 8},
      {"c", reference, 0, 0, 7, true}, {"a", plain_value, 0, 0, 6}};
  HeapIterator heap(items, 8, true, false);
  BaseIterator &it = heap;
  const std::vector<std::tuple<std::string, std::string, uint64_t, bool>> expected{
      {"a", plain_value, 6, false}, {"c", reference, 7, true},
      {"d", plain_value, 5, false}};
  for (const auto &[key, value, version, is_ref] : expected) {
    ASSERT_TRUE(it.is_valid());
    EXPECT_EQ(*it, std::make_pair(key, value));
    EXPECT_EQ(it.get_cur_tranc_id(), version);
    EXPECT_EQ(it.is_vlog_ref(), is_ref);
    ++it;
  }
  EXPECT_TRUE(it.is_end());
  EXPECT_FALSE(it.is_vlog_ref());

  HeapIterator empty;
  BaseIterator &empty_base = empty;
  EXPECT_FALSE(empty_base.is_vlog_ref());
  ++empty_base;
  EXPECT_FALSE(empty_base.is_vlog_ref());
}

// 目的：先判断版本可见性，再处理墓碑；普通模式去重，全版本模式保留历史。
// 场景：读上限 8 看不到 a@12 的删除，却看得到 b@8 的删除。
TEST(IteratorMvccTest, HeapFiltersVersionsBeforeTombstones) {
  const std::vector<SearchItem> items = {
      {"a", "", 0, 0, 12}, {"a", "a5", 0, 0, 5},
      {"b", "", 0, 0, 8}, {"b", "b3", 0, 0, 3},
      {"c", "c20", 0, 0, 20}, {"d", "d0", 0, 0, 0}};

  HeapIterator user_view(items, 8, true, false);
  expect_mvcc_records(user_view, {{"a", "a5", 5}, {"d", "d0", 0}});
  HeapIterator merge_view(items, 8, false, false);
  expect_mvcc_records(merge_view,
                      {{"a", "a5", 5}, {"b", "", 8}, {"d", "d0", 0}});
  HeapIterator all_versions(items, 8, false, true);
  expect_mvcc_records(all_versions, {{"a", "a5", 5}, {"b", "", 8},
                                     {"b", "b3", 3}, {"d", "d0", 0}});
  HeapIterator latest(items, 0, true, false);
  expect_mvcc_records(latest, {{"c", "c20", 20}, {"d", "d0", 0}});
}

// 目的：验证当前 compaction 的标准调用方式：两路均保留全部版本，读上限为 0。
// 场景：同 key 的版本分布在两路中，输出必须按真实版本降序，且保留墓碑。
TEST(IteratorMvccTest, TwoMergePreservesAllVersionsInDescendingOrder) {
  auto a = make_mvcc_heap({{"k", "k9", 9}, {"k", "k3", 3}}, 0, true);
  auto b = make_mvcc_heap({{"k", "", 7}, {"z", "z2", 2}}, 0, true);
  TwoMergeIterator it(a, b, 0, true);
  expect_mvcc_records(it, {{"k", "k9", 9}, {"k", "", 7},
                           {"k", "k3", 3}, {"z", "z2", 2}});
}

// 目的：compaction 使用的全版本归并必须保留两路中的事务完成标记。
// 场景：空 key、空 value 的标记分别属于事务 7 和 5，应按版本降序输出，
//       然后继续输出普通数据；对用户隐藏标记由查询层负责。
TEST(IteratorMvccTest, TwoMergeCompactionPreservesTransactionMarkers) {
  auto a = make_mvcc_heap({{"", "", 7}, {"a", "a7", 7}}, 0, true);
  auto b = make_mvcc_heap({{"", "", 5}, {"b", "b5", 5}}, 0, true);
  TwoMergeIterator it(a, b, 0, true);
  expect_mvcc_records(it, {{"", "", 7}, {"", "", 5},
                           {"a", "a7", 7}, {"b", "b5", 5}});
}

// 目的：外层给出读上限时，不能把子迭代器的读上限 0 当成记录版本。
// 场景：两路各只有一条记录，不涉及子迭代器提前去重造成的历史版本丢失。
//       k@12 对读上限 8 不可见，最终只能返回 z@5。
TEST(IteratorMvccTest, TwoMergeFiltersByActualRecordVersion) {
  auto a = make_mvcc_heap({{"k", "future", 12}}, 0, false);
  auto b = make_mvcc_heap({{"z", "visible", 5}}, 0, false);
  TwoMergeIterator it(a, b, 8, false);
  expect_mvcc_records(it, {{"z", "visible", 5}});
}

// 目的：同 key 在两路中出现时，查询应选最新可见版本。
// 场景：两路已经按同一个快照 8 过滤，但 A 为 k@5，B 为 k@7。
//       不能仅凭来源 A 优先而丢掉 B 的更新版本。
TEST(IteratorMvccTest, TwoMergeQueryChoosesNewestVisibleVersion) {
  auto a = make_mvcc_heap({{"k", "old", 5}}, 8, false);
  auto b = make_mvcc_heap({{"k", "new", 7}}, 8, false);
  TwoMergeIterator it(a, b, 8, false);
  expect_mvcc_records(it, {{"k", "new", 7}});
}

// 目的：普通模式合并全版本输入时，每个 key 只输出最大可见版本。
// 场景：两路都有历史版本，B 的 a@7 是墓碑；去重后还会遇到不可见的
//       k@9 和整个不可见的 m，必须继续过滤，不能重复输出旧版本。
TEST(IteratorMvccTest, TwoMergeQuerySkipsHistoryAndFiltersNextKeys) {
  auto a = make_mvcc_heap({{"a", "a12", 12}, {"a", "a5", 5},
                           {"a", "a3", 3}, {"k", "k9", 9},
                           {"k", "k5", 5}, {"k", "k1", 1},
                           {"m", "m11", 11}, {"t", "t4", 4}},
                          0, true);
  auto b = make_mvcc_heap({{"a", "", 7}, {"a", "a2", 2},
                           {"b", "b6", 6}, {"k", "k7", 7},
                           {"k", "k2", 2}, {"n", "n6", 6}},
                          0, true);
  TwoMergeIterator it(a, b, 8, false);
  expect_mvcc_records(it, {{"a", "", 7}, {"b", "b6", 6},
                           {"k", "k7", 7}, {"n", "n6", 6},
                           {"t", "t4", 4}});
}

// 目的：普通模式下，同 key、同版本仍优先 A，而不是固定优先墓碑。
// 场景：分别检查 A 为较新的删除、A 为删除后重写的新值，B 都不应再输出。
TEST(IteratorMvccTest, TwoMergeQueryPrefersAOnEqualVersions) {
  for (bool a_is_tombstone : {false, true}) {
    SCOPED_TRACE(a_is_tombstone);
    const std::string a_value = a_is_tombstone ? "" : "new";
    const std::string b_value = a_is_tombstone ? "old" : "";
    auto a = make_mvcc_heap({{"k", a_value, 5}}, 8, false);
    auto b = make_mvcc_heap({{"k", b_value, 5}}, 8, false);
    TwoMergeIterator it(a, b, 8, false);
    expect_mvcc_records(it, {{"k", a_value, 5}});
  }
}

// 目的：一路为空时，普通模式仍能对另一条全版本流过滤并去重。
// 场景：分别让 A/B 为空；有记录的一路含不可见 k@12 和可见 k@5、k@3。
TEST(IteratorMvccTest, TwoMergeQueryHandlesEitherEmptyInput) {
  for (bool a_is_empty : {false, true}) {
    SCOPED_TRACE(a_is_empty);
    auto records = make_mvcc_heap({{"k", "k12", 12}, {"k", "k5", 5},
                                   {"k", "k3", 3}, {"z", "z2", 2}},
                                  0, true);
    auto empty = make_mvcc_heap({}, 0, true);
    TwoMergeIterator it(a_is_empty ? empty : records,
                        a_is_empty ? records : empty, 8, false);
    expect_mvcc_records(it, {{"k", "k5", 5}, {"z", "z2", 2}});
  }
}

// 目的：排序使用真实版本号，而不依赖子迭代器 keep_all_versions 的设置。
// 场景：每路只有一条记录，真实版本分别为 9、5，读上限同为 10。
TEST(IteratorMvccTest, TwoMergeOrdersByActualVersionNotReadBound) {
  // 两个方向都验证，避免恰好固定选 A 或 B 也能通过测试。
  for (bool larger_version_in_a : {false, true}) {
    SCOPED_TRACE(larger_version_in_a);
    const std::vector<MvccRecord> newer = {{"k", "new", 9}};
    const std::vector<MvccRecord> older = {{"k", "old", 5}};
    auto a = make_mvcc_heap(larger_version_in_a ? newer : older, 10, false);
    auto b = make_mvcc_heap(larger_version_in_a ? older : newer, 10, false);
    TwoMergeIterator it(a, b, 0, true);
    expect_mvcc_records(it, {{"k", "new", 9}, {"k", "old", 5}});
  }
}

// 目的：Concact 的构造和 ++ 都能跨过整张不可见 SST，并保持版本模式。
// 场景：a/c/e 所在表不可见，b 有历史版本，d 的最新可见版本是墓碑。
TEST_F(LSMTest, MvccConcactSkipsInvisibleSsts) {
  auto cache = std::make_shared<BlockCache>(8, 2);
  const std::vector<std::vector<MvccRecord>> groups = {
      {{"a", "a20", 20}}, {{"b", "b12", 12}, {"b", "b7", 7}, {"b", "b3", 3}},
      {{"c", "c20", 20}}, {{"d", "", 8}, {"d", "d2", 2}}, {{"e", "e20", 20}}};
  std::vector<std::shared_ptr<SST>> ssts;
  for (size_t i = 0; i < groups.size(); ++i) {
    SSTBuilder builder(32, false);
    for (const auto &[key, value, id] : groups[i])
      builder.add(key, value, id);
    ssts.push_back(builder.build(i, test_dir + "/concat" + std::to_string(i) + ".sst", cache));
  }
  ConcactIterator visible(ssts, 8, false);
  expect_mvcc_records(visible, {{"b", "b7", 7}, {"d", "", 8}});
  ConcactIterator history(ssts, 8, true);
  expect_mvcc_records(history, {{"b", "b7", 7}, {"b", "b3", 3},
                                {"d", "", 8}, {"d", "d2", 2}});
  ConcactIterator invisible(ssts, 1, false);
  EXPECT_TRUE(invisible.is_end());
}

// 目的：Concact 构造时排除已回滚版本，连续跳过全取消的 SST，保留有效墓碑。
// 场景：前两张 SST 分别只有取消值和取消墓碑，第三张包含取消新值、有效墓碑和旧值。
// 覆盖读取上限及两种遍历模式；后续推进仅在第三张表内，跨 SST 的 ++ 留待下一步验收。
TEST_F(LSMTest, ConcactRollbackConstructorSelectsFirstValidSst) {
  auto cache = std::make_shared<BlockCache>(8, 2);
  const std::vector<std::vector<MvccRecord>> groups = {
      {{"a", "a9", 9}}, {{"b", "", 8}},
      {{"c", "c9", 9}, {"c", "", 7}, {"c", "c5", 5}, {"c", "c3", 3},
       {"d", "", 9}, {"d", "d4", 4}}};
  std::vector<std::shared_ptr<SST>> ssts;
  for (size_t i = 0; i < groups.size(); ++i) {
    SSTBuilder builder(32, false);
    for (const auto &[key, value, id] : groups[i]) {
      builder.add(key, value, id);
    }
    ssts.push_back(builder.build(
        i, test_dir + "/concat-constructor-" + std::to_string(i) + ".sst", cache));
  }

  for (bool keep_all : {false, true}) {
    SCOPED_TRACE(keep_all);
    for (uint64_t read_id : {0, 6, 10}) {
      SCOPED_TRACE(read_id);
      std::function<bool(uint64_t)> is_aborted =
          [](uint64_t id) { return id == 9 || id == 8; };
      ConcactIterator it(ssts, read_id, keep_all, is_aborted);
      is_aborted = {}; // 已创建的迭代器须独立保存回调。
      std::vector<MvccRecord> expected;
      if (keep_all) {
        if (read_id != 6) {
          expected.emplace_back("c", "", 7);
        }
        expected.emplace_back("c", "c5", 5);
        expected.emplace_back("c", "c3", 3);
      } else {
        expected.emplace_back("c", read_id == 6 ? "c5" : "",
                              read_id == 6 ? 5 : 7);
      }
      expected.emplace_back("d", "d4", 4);
      expect_mvcc_records(it, expected);
    }
  }

  ConcactIterator unfiltered(ssts, 0);
  ASSERT_TRUE(unfiltered.is_valid());
  EXPECT_EQ(unfiltered->first, "a");
  EXPECT_EQ(unfiltered.get_cur_tranc_id(), 9);
}

// 目的：空输入、全取消、全部超过读取上限时，构造结果都应为可比较的结束态。
// 场景：一张表存值 a@9，另一张存墓碑 b@8；空输入也不应调用回滚查询器。
TEST_F(LSMTest, ConcactRollbackConstructorHandlesEmptyResults) {
  auto cache = std::make_shared<BlockCache>(8, 2);
  SSTBuilder a(32, false), b(32, false);
  a.add("a", "a9", 9);
  b.add("b", "", 8);
  const std::vector<std::shared_ptr<SST>> ssts = {
      a.build(1, test_dir + "/concat-empty-a.sst", cache),
      b.build(2, test_dir + "/concat-empty-b.sst", cache)};
  ConcactIterator end({}, 0);
  for (bool keep_all : {false, true}) {
    SCOPED_TRACE(keep_all);
    ConcactIterator cancelled(ssts, 0, keep_all, [](uint64_t) { return true; });
    EXPECT_TRUE(cancelled.is_end());
    EXPECT_FALSE(cancelled.is_valid());
    EXPECT_TRUE(cancelled == end);
    ConcactIterator invisible(ssts, 1, keep_all, [](uint64_t) { return false; });
    EXPECT_TRUE(invisible == end);
  }
  bool called = false;
  ConcactIterator empty({}, 0, false, [&called](uint64_t) {
    called = true;
    return true;
  });
  EXPECT_TRUE(empty == end);
  EXPECT_FALSE(called);
}

// 目的：Concact 换 SST 时继续使用构造时的回滚规则，连续跳过全取消的表。
// 场景：a 有效，b/c 两张表全取消，d/e 有有效旧版本，f/g 两张尾表全取消。
// 覆盖取消值/墓碑、有效墓碑、历史上限、两种版本模式及到达 end 后再次 ++。
TEST_F(LSMTest, ConcactRollbackIncrementPreservesFilterAcrossSsts) {
  auto cache = std::make_shared<BlockCache>(16, 2);
  const std::vector<std::vector<MvccRecord>> groups = {
      {{"a", "a3", 3}}, {{"b", "b9", 9}}, {{"c", "", 8}},
      {{"d", "d12", 12}, {"d", "d9", 9}, {"d", "", 7},
       {"d", "d5", 5}, {"d", "d2", 2}},
      {{"e", "", 9}, {"e", "e4", 4}},
      {{"f", "f9", 9}}, {{"g", "", 8}}};
  std::vector<std::shared_ptr<SST>> ssts;
  for (size_t i = 0; i < groups.size(); ++i) {
    SSTBuilder builder(32, false);
    for (const auto &[key, value, id] : groups[i]) {
      builder.add(key, value, id);
    }
    ssts.push_back(builder.build(
        i, test_dir + "/concat-increment-" + std::to_string(i) + ".sst", cache));
  }

  for (bool keep_all : {false, true}) {
    SCOPED_TRACE(keep_all);
    for (uint64_t read_id : {0, 6, 10}) {
      SCOPED_TRACE(read_id);
      std::function<bool(uint64_t)> is_aborted =
          [](uint64_t id) { return id == 9 || id == 8; };
      ConcactIterator it(ssts, read_id, keep_all, is_aborted);
      is_aborted = {}; // 换表时仍须能使用迭代器保存的回调。
      ASSERT_TRUE(it.is_valid());
      EXPECT_EQ(it->first, "a"); // 填充旧缓存，验证推进后不会读到旧值。
      std::vector<MvccRecord> expected = {{"a", "a3", 3}};
      if (keep_all) {
        if (read_id == 0) expected.emplace_back("d", "d12", 12);
        if (read_id != 6) expected.emplace_back("d", "", 7);
        expected.emplace_back("d", "d5", 5);
        expected.emplace_back("d", "d2", 2);
      } else if (read_id == 0) {
        expected.emplace_back("d", "d12", 12);
      } else {
        expected.emplace_back("d", read_id == 6 ? "d5" : "", read_id == 6 ? 5 : 7);
      }
      expected.emplace_back("e", "e4", 4);
      expect_mvcc_records(it, expected);
      ConcactIterator end({}, read_id, keep_all);
      EXPECT_TRUE(it == end);
      EXPECT_EQ(&(++it), static_cast<BaseIterator *>(&it));
      EXPECT_TRUE(it == end);
    }
  }
}

// 目的：回滚过滤只影响本次遍历，不能修改共享 SST 或影响不带回调的全版本读取。
// 场景：两个迭代器共享 a/b 两张表和块缓存，一个过滤 b@9，另一个保留全部物理版本。
TEST_F(LSMTest, ConcactRollbackIncrementKeepsUnfilteredHistory) {
  auto cache = std::make_shared<BlockCache>(8, 2);
  SSTBuilder a(32, false), b(32, false);
  a.add("a", "a3", 3);
  b.add("b", "", 9);
  b.add("b", "b5", 5);
  const std::vector<std::shared_ptr<SST>> ssts = {
      a.build(1, test_dir + "/concat-shared-a.sst", cache),
      b.build(2, test_dir + "/concat-shared-b.sst", cache)};
  ConcactIterator filtered(ssts, 0, false, [](uint64_t id) { return id == 9; });
  ConcactIterator physical(ssts, 0, true);
  ++filtered;
  ++physical;
  expect_mvcc_records(filtered, {{"b", "b5", 5}});
  expect_mvcc_records(physical, {{"b", "", 9}, {"b", "b5", 5}});
}

// 目的：Level 从 MemTable/L0/L1 中选择真实的最新可见版本，并最后过滤墓碑。
// 场景：MemTable 的 k@4 比磁盘旧；L0 的 k@9 是墓碑，L1 的 k@7 仍应被快照 8 看见。
TEST_F(LSMTest, MvccLevelMergesSnapshotsAcrossSources) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  auto install = [&](size_t level, const std::vector<MvccRecord> &records) {
    SSTBuilder builder(32, false);
    for (const auto &[key, value, id] : records)
      builder.add(key, value, id);
    const size_t sst_id = engine->next_sst_id++;
    engine->ssts[sst_id] = builder.build(sst_id, engine->get_sst_path(sst_id, level),
                                         engine->block_cache);
    engine->level_sst_ids[level].push_back(sst_id);
  };
  install(0, {{"k", "", 9}, {"k", "l0-old", 5}});
  install(1, {{"k", "l1-newer", 7}, {"z", "z2", 2}});
  engine->cur_max_level = 1;
  engine->memtable.put("", "", 4);
  engine->memtable.put("a", "future", 12);
  engine->memtable.put("a", "a3", 3);
  engine->memtable.put("k", "memory-old", 4);

  {
    auto it = engine->begin(8);
    expect_mvcc_records(it, {{"a", "a3", 3}, {"k", "l1-newer", 7}, {"z", "z2", 2}});
  }
  {
    auto it = engine->begin(0);
    expect_mvcc_records(it, {{"a", "future", 12}, {"z", "z2", 2}});
  }
}

// 目的：Level 的三路来源都要先过滤回滚版本，再跨来源比较真实版本号。
// 场景：MemTable/L0/L1 都含取消值或取消墓碑，k 的最大有效版本在 L2，
// m 被有效墓碑遮住，t 同版本优先内存；L1 中途有整张取消的表，后面仍有结果。
// 直接传入回调验证 Level，Engine::begin 获取管理器的接入留给下一步。
TEST_F(LSMTest, LevelRollbackFiltersAllSourcesBeforeMerge) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  add_sst_for_point_query(engine, 0, 1,
      {{"b", "b5", 5}, {"k", "l0-k6", 6}, {"t", "l0-t5", 5}});
  add_sst_for_point_query(engine, 0, 2,
      {{"b", "", 9}, {"k", "cancelled-k9", 9}});
  add_sst_for_point_query(engine, 1, 3,
      {{"c", "cancelled-c9", 9}, {"c", "c4", 4}, {"d", "d5", 5},
       {"k", "l1-k7", 7}, {"m", "m3", 3}, {"t", "l1-t5", 5}});
  add_sst_for_point_query(engine, 1, 4, {{"x", "cancelled-x9", 9}});
  add_sst_for_point_query(engine, 1, 5,
      {{"y", "", 9}, {"y", "y2", 2}, {"z", "cancelled-z9", 9}, {"z", "z2", 2}});
  add_sst_for_point_query(engine, 2, 6, {{"k", "l2-k8", 8}});
  engine->memtable.put("", "", 9); // 内部标记不得作为用户结果返回。
  engine->memtable.put("a", "a3", 3);
  engine->memtable.put("a", "cancelled-a9", 9);
  engine->memtable.put("d", "", 9);
  engine->memtable.put("k", "mem-k4", 4);
  engine->memtable.put("m", "", 7);
  engine->memtable.put("t", "mem-t5", 5);

  for (uint64_t read_id : {0, 6, 8}) {
    SCOPED_TRACE(read_id);
    std::function<bool(uint64_t)> is_aborted =
        [](uint64_t id) { return id == 9; };
    Level_Iterator it(engine, read_id, is_aborted);
    is_aborted = {}; // 后续跨 SST 仍由子迭代器保存的回调过滤。
    ASSERT_TRUE(it.is_valid());
    EXPECT_EQ(it->first, "a");
    EXPECT_EQ(it->second, "a3");
    std::vector<MvccRecord> expected = {
        {"a", "a3", 3}, {"b", "b5", 5}, {"c", "c4", 4}, {"d", "d5", 5},
        {"k", read_id == 6 ? "l0-k6" : "l2-k8", read_id == 6 ? 6 : 8}};
    if (read_id == 6) expected.emplace_back("m", "m3", 3);
    expected.emplace_back("t", "mem-t5", 5);
    expected.emplace_back("y", "y2", 2);
    expected.emplace_back("z", "z2", 2);
    expect_mvcc_records(it, expected);
    EXPECT_TRUE(it == Level_Iterator{});
  }
}

// 目的：空库、全部版本取消、剩余候选只有有效墓碑时，Level 都应返回结束态。
// 场景：内存/L0/L1/L2 各有取消记录，内存 e@7 墓碑遮住 L2 的 e@3；
// f@12 超过读取上限 8。验证 end 比较和无效结果状态，避免暴露墓碑或事务标记。
TEST_F(LSMTest, LevelRollbackHandlesEmptyAndDeletedResults) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto is_aborted = [](uint64_t id) { return id == 9; };
  {
    Level_Iterator empty(engine, 0, is_aborted);
    EXPECT_TRUE(empty.is_end());
    EXPECT_FALSE(empty.is_valid());
    EXPECT_TRUE(empty == Level_Iterator{});
  } // 释放 Level 持有的 SST 读锁，再添加测试数据。
  add_sst_for_point_query(engine, 0, 1, {{"b", "", 9}});
  add_sst_for_point_query(engine, 1, 2, {{"c", "c9", 9}});
  add_sst_for_point_query(engine, 2, 3,
      {{"d", "", 9}, {"e", "e3", 3}});
  engine->memtable.put("", "", 7);
  engine->memtable.put("a", "a9", 9);
  engine->memtable.put("e", "", 7);
  engine->memtable.put("f", "f12", 12);
  {
    Level_Iterator deleted(engine, 8, is_aborted);
    EXPECT_TRUE(deleted.is_end());
    EXPECT_FALSE(deleted.is_valid());
    EXPECT_TRUE(deleted == Level_Iterator{});
  }
  {
    Level_Iterator all_cancelled(engine, 0, [](uint64_t) { return true; });
    EXPECT_TRUE(all_cancelled.is_end());
    EXPECT_TRUE(all_cancelled == Level_Iterator{});
  }
}

// 目的：公开 begin 与 get 一样需要有效管理器；空库也不能掩盖缺失的依赖。
// 场景：未绑定时拒绝，绑定后空库正常到 end，管理器销毁后再次拒绝。
TEST_F(LSMTest, EngineBeginRequiresLiveManager) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  EXPECT_THROW((void)engine->begin(0), std::runtime_error);
  auto manager = bind_test_manager(engine);
  EXPECT_TRUE(engine->begin(0).is_end());
  engine->memtable.put("a", "a3", 3);
  {
    auto it = engine->begin(0);
    expect_mvcc_records(it, {{"a", "a3", 3}});
  }
  manager.reset();
  EXPECT_THROW((void)engine->begin(0), std::runtime_error);
  EXPECT_THROW((void)engine->begin(5), std::runtime_error);
}



// 目的：compaction 中同 key、同版本冲突时，应延续较新来源 A 的优先级。
// 场景：A 中 k 是墓碑，B 中 k 是旧值；若 B 先写入新 SST，点查询会复活旧值。
//       读上限 0、两路及外层全部 keep_all=true，与当前 compaction 调用一致。
TEST_F(LSMTest, MvccTwoMergeCompactionPreservesEqualVersionTombstone) {
  for (uint64_t id : {uint64_t{0}, uint64_t{5}}) {
    SCOPED_TRACE(id);
    auto a = make_mvcc_heap({{"k", "", id}}, 0, true);
    auto b = make_mvcc_heap({{"k", "old", id}}, 0, true);
    TwoMergeIterator it(a, b, 0, true);
    ASSERT_TRUE(it.is_valid());
    EXPECT_TRUE(it->second.empty());

    SSTBuilder builder(128, false);
    size_t count = 0;
    while (it.is_valid()) {
      ASSERT_LT(count++, 3u);
      builder.add((*it).first, (*it).second, it.get_cur_tranc_id());
      ++it;
    }
    auto sst = builder.build(id, test_dir + "/tie" + std::to_string(id) + ".sst",
                             std::make_shared<BlockCache>(2, 2));
    auto found = sst->get("k", 0);
    ASSERT_TRUE(found.is_valid());
    EXPECT_TRUE(found->second.empty());
  }
}

// 目的：实际读未提交事务的删除，不能仅因后台 compaction 而失效。
// 场景：同一事务先写 k，再在旧值进入 L1 后删除 k；两次操作都使用事务 ID 5。
//       使用正常 put/flush 触发合并，不手工构造 SST，也不调用尚未完成的提交/WAL。
TEST_F(LSMTest, MvccReadUncommittedDeleteSurvivesActualCompaction) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  // RU 写入现在先写 WAL；新目录显式接通依赖，保留原压缩语义断言。
  manager->init_new_wal();
  auto transaction = make_context(
      5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  const int ratio = TomlConfig::getInstance().getLsmSstLevelRatio();
  ASSERT_GE(ratio, 2);

  transaction.put("k", "old");
  engine->flush();

  // 填充其他 key 并逐个刷盘，使旧值通过正常 compaction 进入 L1。
  for (int i = 0; i < ratio; ++i) {
    engine->put("filler-before-" + std::to_string(i), "v", 100 + i);
    engine->flush();
  }
  ASSERT_FALSE(engine->level_sst_ids[1].empty());
  auto old_value = transaction.get("k");
  ASSERT_TRUE(old_value.has_value());
  ASSERT_EQ(*old_value, "old");

  transaction.remove("k");
  engine->flush();
  // 此时 L0 墓碑先于 L1 旧值被查询到，删除正常生效。
  ASSERT_FALSE(transaction.get("k").has_value());

  // 再次触发正常合并，把 L0 的墓碑与 L1 的同版本旧值合到一起。
  for (int i = 0; i < ratio; ++i) {
    engine->put("filler-after-" + std::to_string(i), "v", 200 + i);
    engine->flush();
  }
  auto after_compaction = transaction.get("k");
  EXPECT_FALSE(after_compaction.has_value())
      << "Compaction resurrected value: " << after_compaction.value_or("");
}

// 目的：同版本冲突也要支持先删除、后重新写入，不能固定让墓碑优先。
// 场景：同一个读未提交事务先删除 k，使墓碑进入 L1，再把新值写到 L0。
//       实际 compaction 后，仍应读到最后写入的新值。
TEST_F(LSMTest, MvccReadUncommittedRewriteSurvivesActualCompaction) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  // RU 写入现在先写 WAL；新目录显式接通依赖，保留原压缩语义断言。
  manager->init_new_wal();
  auto transaction = make_context(
      5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  const int ratio = TomlConfig::getInstance().getLsmSstLevelRatio();
  ASSERT_GE(ratio, 2);

  transaction.remove("k");
  engine->flush();
  for (int i = 0; i < ratio; ++i) {
    engine->put("filler-before-" + std::to_string(i), "v", 100 + i);
    engine->flush();
  }
  ASSERT_FALSE(engine->level_sst_ids[1].empty());
  ASSERT_FALSE(transaction.get("k").has_value());

  transaction.put("k", "new");
  engine->flush();
  auto before_compaction = transaction.get("k");
  ASSERT_TRUE(before_compaction.has_value());
  ASSERT_EQ(*before_compaction, "new");

  for (int i = 0; i < ratio; ++i) {
    engine->put("filler-after-" + std::to_string(i), "v", 200 + i);
    engine->flush();
  }
  auto after_compaction = transaction.get("k");
  ASSERT_TRUE(after_compaction.has_value());
  EXPECT_EQ(*after_compaction, "new");
}

// 目的：Engine 点查应和范围遍历一样，跨 MemTable/SST 选择最大可见版本。
// 场景：k@7 已刷入 L0，随后较早事务的 k@5 才写入内存；再验证新墓碑
//       不能被内存中的旧值覆盖，以及旧墓碑不能遮住 SST 中的新值。
TEST_F(LSMTest, EngineMvccPointReadComparesMemoryAndSstVersions) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  engine->put("k", "disk7", 7);
  engine->remove("deleted", 7);
  engine->put("restored", "disk7", 7);
  engine->flush();
  engine->put("k", "memory5", 5);
  engine->put("deleted", "memory5", 5);
  engine->remove("restored", 5);

  // 范围遍历已经按真实版本比较，作为同一状态下的一致性检查。
  {
    auto it = engine->begin(8);
    expect_mvcc_records(it, {{"k", "disk7", 7}, {"restored", "disk7", 7}});
  }
  for (uint64_t read_id : {uint64_t{0}, uint64_t{8}}) {
    SCOPED_TRACE(read_id);
    for (const std::string key : {"k", "restored"}) {
      auto result = engine->get(key, read_id);
      EXPECT_EQ(result, std::make_optional(
                            std::make_pair(std::string("disk7"), uint64_t{7})));
    }
    EXPECT_FALSE(engine->get("deleted", read_id).has_value());
  }
  EXPECT_EQ(engine->get("k", 6), std::make_optional(
                                   std::make_pair(std::string("memory5"), uint64_t{5})));
  EXPECT_FALSE(engine->get("k", 4).has_value());
}



// 目的：空批次和有数据的批次都遵守管理器前置要求，且有效管理器不能被误判为错误。
// 场景：同一个 Engine 先未绑定、再绑定、最后管理器销毁；应依次拒绝、正常查询、拒绝。
TEST_F(LSMTest, EngineBatchGetRequiresLiveManager) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  ASSERT_THROW(engine->get_batch({}, 0), std::runtime_error);
  engine->put("k", "value", 3);
  EXPECT_THROW(engine->get_batch({"k", "missing"}, 0), std::runtime_error);

  auto manager = bind_test_manager(engine);
  EXPECT_NO_THROW(EXPECT_TRUE(engine->get_batch({}, 0).empty()));
  auto results = engine->get_batch({"k", "missing"}, 0);
  ASSERT_EQ(results.size(), 2u);
  EXPECT_EQ(results[0].first, "k");
  EXPECT_EQ(results[0].second, std::make_optional(
                std::make_pair(std::string("value"), uint64_t{3})));
  EXPECT_EQ(results[1].first, "missing");
  EXPECT_FALSE(results[1].second);

  manager.reset();
  ASSERT_TRUE(engine->tran_manager.expired());
  EXPECT_THROW(engine->get_batch({}, 0), std::runtime_error);
  EXPECT_THROW(engine->get_batch({"k", "missing"}, 0), std::runtime_error);
}

// 目的：批量查询也必须跨来源比较版本，不能只对 MemTable 未命中的 key 查 SST。
// 场景：分别覆盖所有 key 都在内存命中、有缺失 key 触发 SST 查询两条路径；
//       同时验证墓碑、重复 key 和返回顺序。
TEST_F(LSMTest, EngineMvccBatchReadComparesMemoryAndSstVersions) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  engine->put("k", "disk7", 7);
  engine->remove("deleted", 7);
  engine->flush();
  engine->put("k", "memory5", 5);
  engine->put("deleted", "memory5", 5);

  for (bool include_missing : {false, true}) {
    SCOPED_TRACE(include_missing);
    std::vector<std::string> keys = {"k", "deleted", "k"};
    if (include_missing) {
      keys.push_back("missing");
    }
    auto results = engine->get_batch(keys, 8);
    ASSERT_EQ(results.size(), keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
      EXPECT_EQ(results[i].first, keys[i]);
      if (keys[i] == "k") {
        EXPECT_EQ(results[i].second, std::make_optional(
                      std::make_pair(std::string("disk7"), uint64_t{7})));
      } else {
        EXPECT_FALSE(results[i].second.has_value());
      }
    }
  }
}

// 目的：SST 内部点查不能把文件刷新顺序或层号当成事务版本顺序。
// 场景：先刷 k@7，再刷 k@5；分别检查同在 L0，以及将最先刷出的文件
//       作为 L1 来源的状态。内部查询必须保留胜出墓碑及其真实版本号。
TEST_F(LSMTest, EngineMvccSstReadComparesFilesAndLevels) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  engine->put("k", "v7", 7);
  engine->remove("deleted", 7);
  engine->flush();
  const size_t first_sst_id = engine->level_sst_ids.at(0).front();
  engine->put("k", "v5", 5);
  engine->put("deleted", "v5", 5);
  engine->flush();

  for (bool first_sst_in_l1 : {false, true}) {
    SCOPED_TRACE(first_sst_in_l1);
    if (first_sst_in_l1) {
      // 构造跨层查询状态；此测试不重开引擎，不验证 compaction 文件重命名。
      engine->level_sst_ids.at(0).pop_back();
      engine->level_sst_ids[1].push_back(first_sst_id);
      engine->cur_max_level = 1;
    }
    std::shared_lock<std::shared_mutex> lock(engine->ssts_mtx);
    EXPECT_EQ(engine->sst_get_("k", 8), std::make_optional(
                  std::make_pair(std::string("v7"), uint64_t{7})));
    EXPECT_EQ(engine->sst_get_("deleted", 8), std::make_optional(
                  std::make_pair(std::string(""), uint64_t{7})));
    EXPECT_EQ(engine->sst_get_("k", 6), std::make_optional(
                  std::make_pair(std::string("v5"), uint64_t{5})));
  }
}

// 目的：每张 SST 先排除回滚版本，再跨 L0/L1/L2 比较真实版本，保留有效墓碑。
// 场景：L0 的 13、L1 的 11 取消；各层剩余版本分别为 3、5、7，L2 的 deleted@7 是墓碑。
// 预期：上限 0/7/10/13 返回版本 7，上限 6 返回 5，上限 4 返回 3；同时检查 L1 二分两侧。
TEST_F(LSMTest, EngineRollbackSstComparesFilteredCandidatesAcrossLevels) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  add_sst_for_point_query(engine, 2, 1,
                          {{"deleted", "", 7}, {"k", "v7", 7}});
  add_sst_for_point_query(engine, 1, 2, {{"a", "left", 1}});
  add_sst_for_point_query(engine, 1, 3,
                          {{"deleted", "cancelled", 11}, {"deleted", "v5", 5},
                           {"k", "cancelled", 11}, {"k", "v5", 5}});
  add_sst_for_point_query(engine, 1, 4, {{"z", "right", 1}});
  add_sst_for_point_query(engine, 0, 5,
                          {{"deleted", "cancelled", 13}, {"deleted", "v3", 3},
                           {"k", "cancelled", 13}, {"k", "v3", 3}});
  const auto is_aborted = [](uint64_t id) { return id == 11 || id == 13; };
  std::shared_lock<std::shared_mutex> lock(engine->ssts_mtx);
  const std::vector<std::pair<uint64_t, uint64_t>> cases = {
      {0, 7}, {7, 7}, {10, 7}, {13, 7}, {6, 5}, {4, 3}};
  for (const auto &[read_id, expected_id] : cases) {
    SCOPED_TRACE(read_id);
    for (const std::string key : {"k", "deleted"}) {
      SCOPED_TRACE(key);
      auto found = engine->sst_get_(key, read_id, is_aborted);
      ASSERT_TRUE(found.has_value());
      EXPECT_EQ(found->second, expected_id);
      EXPECT_EQ(found->first, key == "deleted" && expected_id == 7
                                  ? "" : "v" + std::to_string(expected_id));
    }
  }
  EXPECT_FALSE(engine->sst_get_("k", 2, is_aborted).has_value());
  EXPECT_EQ(engine->sst_get_("a", 0, is_aborted),
            std::make_optional(std::make_pair(std::string("left"), uint64_t{1})));
  EXPECT_EQ(engine->sst_get_("z", 0, is_aborted),
            std::make_optional(std::make_pair(std::string("right"), uint64_t{1})));
  // 默认回调仍保留旧行为，并没有自动连接事务管理器。
  EXPECT_EQ(engine->sst_get_("k", 0),
            std::make_optional(std::make_pair(std::string("cancelled"), uint64_t{13})));
}

// 目的：一张文件或一层的候选全部取消后，继续找其他来源；无候选不清空已有 best。
// 场景：L0 有 k@9 和另一个文件的 k@3，L1 有 k@7，L2 有 k@5；先取消 9/7，再依次取消 5/3。
// 预期：依次得到 k@5、k@3、空；上限 4 也应保留 k@3，而不是被后续无候选来源清掉。
TEST_F(LSMTest, EngineRollbackSstContinuesAfterCancelledFiles) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  add_sst_for_point_query(engine, 2, 1, {{"k", "v5", 5}});
  add_sst_for_point_query(engine, 1, 2, {{"k", "v7", 7}});
  add_sst_for_point_query(engine, 0, 3, {{"k", "v3", 3}});
  add_sst_for_point_query(engine, 0, 4, {{"k", "", 9}});
  std::set<uint64_t> cancelled = {9, 7};
  const auto is_aborted = [&cancelled](uint64_t id) { return cancelled.contains(id); };
  std::shared_lock<std::shared_mutex> lock(engine->ssts_mtx);
  EXPECT_EQ(engine->sst_get_("k", 0, is_aborted),
            std::make_optional(std::make_pair(std::string("v5"), uint64_t{5})));
  EXPECT_EQ(engine->sst_get_("k", 4, is_aborted),
            std::make_optional(std::make_pair(std::string("v3"), uint64_t{3})));
  cancelled.insert(5);
  EXPECT_EQ(engine->sst_get_("k", 0, is_aborted),
            std::make_optional(std::make_pair(std::string("v3"), uint64_t{3})));
  cancelled.insert(3);
  EXPECT_FALSE(engine->sst_get_("k", 0, is_aborted).has_value());
  EXPECT_FALSE(engine->sst_get_("missing", 0, is_aborted).has_value());
}

// 目的：回滚过滤后同版本仍按原来源顺序决胜，不额外偏向墓碑或普通值。
// 场景：各文件均有 k@5，但内容不同；最新 L0 还有已取消的 k@9。
// 预期：总是保留最新 L0 的 k@5，分别验证它是值和墓碑的两种情况。
TEST_F(LSMTest, EngineRollbackSstPreservesEqualVersionSourcePriority) {
  for (bool winner_is_tombstone : {false, true}) {
    SCOPED_TRACE(winner_is_tombstone);
    auto engine = std::make_shared<LSMEngine>(
        test_dir + (winner_is_tombstone ? "/tombstone" : "/value"));
    add_sst_for_point_query(engine, 2, 1, {{"k", "deep", 5}});
    add_sst_for_point_query(engine, 1, 2, {{"k", "", 5}});
    add_sst_for_point_query(engine, 0, 3,
                            {{"k", winner_is_tombstone ? "older" : "", 5}});
    const std::string winner = winner_is_tombstone ? "" : "newest-source";
    add_sst_for_point_query(engine, 0, 4,
                            {{"k", "cancelled", 9}, {"k", winner, 5}});
    std::shared_lock<std::shared_mutex> lock(engine->ssts_mtx);
    for (uint64_t read_id : {0u, 5u, 9u}) {
      auto found = engine->sst_get_("k", read_id,
                                    [](uint64_t id) { return id == 9; });
      ASSERT_TRUE(found.has_value());
      EXPECT_EQ(found->first, winner);
      EXPECT_EQ(found->second, 5);
    }
  }
}

// 目的：空集合、缺失 key 不调用回调；候选存在时回调异常必须传到调用方。
// 场景：先查询空 Engine，再加入仅位于 L1 的 SST，触发异常后正常重试。
// 预期：查询不新建 L0；异常不被当成未命中；重试仍可排除 k@9 并读到 k@5。
TEST_F(LSMTest, EngineRollbackSstHandlesEmptyMissingAndCallbackError) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  bool callback_called = false;
  const auto failing_check = [&callback_called](uint64_t) -> bool {
    callback_called = true;
    throw std::runtime_error("rollback lookup failed");
  };
  {
    std::shared_lock<std::shared_mutex> lock(engine->ssts_mtx);
    EXPECT_FALSE(engine->sst_get_("k", 0, failing_check).has_value());
    EXPECT_TRUE(engine->level_sst_ids.empty());
  }
  EXPECT_FALSE(callback_called);
  add_sst_for_point_query(engine, 1, 1,
                          {{"k", "new", 9}, {"k", "old", 5}});
  std::shared_lock<std::shared_mutex> lock(engine->ssts_mtx);
  EXPECT_FALSE(engine->sst_get_("missing", 0, failing_check).has_value());
  EXPECT_FALSE(callback_called);
  EXPECT_THROW(engine->sst_get_("k", 0, failing_check), std::runtime_error);
  EXPECT_TRUE(callback_called);
  EXPECT_FALSE(engine->level_sst_ids.contains(0));
  EXPECT_EQ(engine->sst_get_("k", 0, [](uint64_t id) { return id == 9; }),
            std::make_optional(std::make_pair(std::string("old"), uint64_t{5})));
}

// 目的：保留 16 位偏移和同 key 不跨块的约定，超出编码范围时明确拒绝刷盘。
// 场景：k 有 80 个版本，每个 value 仅 1 KiB；单条长度合法，但版本组超过
//       uint16_t 偏移范围。SSTBuilder 会把相同 key 强制留在同一个 Block。
// 预期：flush 抛出 length_error，不登记 SST、不移除内存数据，旧版本仍可查询。
TEST_F(LSMTest, EngineMvccOversizedVersionGroupFlushPreservesMemory) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  const std::string value(1024, 'x');
  for (uint64_t version = 1; version <= 80; ++version) {
    engine->put("k", value, version);
  }

  const auto oldest = std::make_optional(std::make_pair(value, uint64_t{1}));
  ASSERT_EQ(engine->get("k", 1), oldest);
  const auto size_before = engine->memtable.get_total_size();
  ASSERT_THROW(engine->flush(), std::length_error);
  EXPECT_TRUE(engine->ssts.empty());
  EXPECT_EQ(engine->memtable.get_total_size(), size_before);
  EXPECT_EQ(engine->get("k", 1), oldest);
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(value, uint64_t{80})));
}

// Test basic operations: put, get, remove
// 目的：普通查询可读取已提交的值、不存在时返回 nullopt，且查询不分配事务 ID。
// 先断言命中结果，再验证缺失分支，避免判空写反时继续解引用空 optional。
TEST_F(LSMTest, DirectGetReturnsValuesWithoutAllocatingTransactionIds) {
  LSM db(test_dir);
  auto writer = db.begin_tran(IsolationLevel::READ_COMMITTED);
  const uint64_t writer_id = writer->get_tranc_id();
  writer->put("key", "value");
  ASSERT_TRUE(writer->commit());

  ASSERT_EQ(db.get("key"), std::make_optional(std::string("value")));
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("value")));
  EXPECT_FALSE(db.get("missing").has_value());

  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), writer_id + 1);
  ASSERT_TRUE(next->abort());
}

// 目的：普通 get 保持允许读未提交、排除回滚以及有效墓碑表示不存在的规则。
// 取消前主动刷入 SST，确认回滚后的旧值恢复来自版本过滤，而不是数据仍在内存。
TEST_F(LSMTest, DirectGetPreservesVisibilityAndDeletionRules) {
  LSM db(test_dir);
  auto committed = db.begin_tran(IsolationLevel::READ_COMMITTED);
  committed->put("changed", "old");
  committed->put("deleted", "old");
  ASSERT_TRUE(committed->commit());
  ASSERT_EQ(db.get("changed"), std::make_optional(std::string("old")));

  auto dirty = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
  dirty->put("changed", "dirty");
  dirty->remove("deleted");
  dirty->put("new", "dirty");
  ASSERT_EQ(db.get("changed"), std::make_optional(std::string("dirty")));
  EXPECT_FALSE(db.get("deleted").has_value());
  EXPECT_EQ(db.get("new"), std::make_optional(std::string("dirty")));
  db.flush_all();
  ASSERT_TRUE(dirty->abort());

  EXPECT_EQ(db.get("changed"), std::make_optional(std::string("old")));
  EXPECT_EQ(db.get("deleted"), std::make_optional(std::string("old")));
  EXPECT_FALSE(db.get("new").has_value());

  auto deletion = db.begin_tran(IsolationLevel::READ_COMMITTED);
  deletion->remove("changed");
  EXPECT_EQ(db.get("changed"), std::make_optional(std::string("old")));
  ASSERT_TRUE(deletion->commit());
  EXPECT_FALSE(db.get("changed").has_value());
}

// 目的：普通批查保留输入顺序、重复 key 和缺失项，空／非空查询都不分配事务 ID。
// 重复查询仍能读到原值，确认返回结果的移动操作没有取走存储层中的字符串。
TEST_F(LSMTest, DirectGetBatchPreservesOrderWithoutAllocatingTransactionIds) {
  LSM db(test_dir);
  auto writer = db.begin_tran(IsolationLevel::READ_COMMITTED);
  const uint64_t writer_id = writer->get_tranc_id();
  const std::string value_a(64, 'a');
  const std::string value_b(64, 'b');
  writer->put("a", value_a);
  writer->put("b", value_b);
  ASSERT_TRUE(writer->commit());

  const std::vector<std::string> keys{"b", "missing", "a", "b", "missing"};
  const std::vector<std::pair<std::string, std::optional<std::string>>> expected{
      {"b", value_b}, {"missing", std::nullopt}, {"a", value_a},
      {"b", value_b}, {"missing", std::nullopt}};
  EXPECT_TRUE(db.get_batch({}).empty());
  const auto first = db.get_batch(keys);
  EXPECT_EQ(first, expected);
  EXPECT_EQ(db.get_batch(keys), expected);
  EXPECT_TRUE(db.get_batch({}).empty());

  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), writer_id + 1);
  ASSERT_TRUE(next->abort());
}

// 目的：普通批查允许读取 RU 的未提交值和墓碑；这些版本进入 SST 后取消，
// 再次批查应返回旧有效值、隐藏取消的新增 key，并保留重复项和缺失项的位置。
TEST_F(LSMTest, DirectGetBatchFiltersAbortedValuesAndTombstonesFromSst) {
  LSM db(test_dir);
  auto base = db.begin_tran(IsolationLevel::READ_COMMITTED);
  base->put("changed", "old");
  base->put("deleted", "old");
  base->put("stable", "keep");
  ASSERT_TRUE(base->commit());

  auto dirty = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
  dirty->put("changed", "dirty");
  dirty->remove("deleted");
  dirty->put("new", "dirty");
  const std::vector<std::string> keys{
      "new", "deleted", "changed", "missing", "changed", "stable"};
  using BatchResult =
      std::vector<std::pair<std::string, std::optional<std::string>>>;
  const BatchResult before_abort{
      {"new", std::string("dirty")}, {"deleted", std::nullopt},
      {"changed", std::string("dirty")}, {"missing", std::nullopt},
      {"changed", std::string("dirty")}, {"stable", std::string("keep")}};
  EXPECT_EQ(db.get_batch(keys), before_abort);

  db.flush_all();
  EXPECT_EQ(db.get_batch(keys), before_abort);
  ASSERT_TRUE(dirty->abort());
  const BatchResult after_abort{
      {"new", std::nullopt}, {"deleted", std::string("old")},
      {"changed", std::string("old")}, {"missing", std::nullopt},
      {"changed", std::string("old")}, {"stable", std::string("keep")}};
  EXPECT_EQ(db.get_batch(keys), after_abort);
}

// 目的：RC 暂存的删除在提交前不影响普通批查；提交后，最新的有效墓碑返回 nullopt。
// 分别覆盖墓碑还在 MemTable 和已刷入 SST 的情况，其他 key 和结果位置保持正确。
TEST_F(LSMTest, DirectGetBatchReturnsNulloptForCommittedDeletion) {
  LSM db(test_dir);
  auto base = db.begin_tran(IsolationLevel::READ_COMMITTED);
  base->put("removed", "old");
  base->put("live", "value");
  ASSERT_TRUE(base->commit());
  db.flush_all();

  auto deletion = db.begin_tran(IsolationLevel::READ_COMMITTED);
  deletion->remove("removed");
  const std::vector<std::string> keys{"removed", "live", "removed", "missing"};
  using BatchResult =
      std::vector<std::pair<std::string, std::optional<std::string>>>;
  const BatchResult before_commit{
      {"removed", std::string("old")}, {"live", std::string("value")},
      {"removed", std::string("old")}, {"missing", std::nullopt}};
  EXPECT_EQ(db.get_batch(keys), before_commit);

  ASSERT_TRUE(deletion->commit());
  const BatchResult after_commit{
      {"removed", std::nullopt}, {"live", std::string("value")},
      {"removed", std::nullopt}, {"missing", std::nullopt}};
  EXPECT_EQ(db.get_batch(keys), after_commit);
  db.flush_all();
  EXPECT_EQ(db.get_batch(keys), after_commit);
}

// 目的：每次普通 put 使用独立 ID，真实 WAL 按 CREATE、PUT、COMMIT 的顺序保存。
// 将内存阈值设为 0，迫使数据和完成标记分别自动刷盘，验证 ready 登记早于标记刷盘。
// 正常关闭后读取管理器状态，确认检查点已推进，不依赖显式 flush_all 补救顺序错误。
TEST_F(LSMTest, DirectPutWritesWalAndRegistersAutomaticFlush) {
  auto &config = const_cast<TomlConfig &>(TomlConfig::getInstance());
  struct RestoreLimits {
    TomlConfig &config;
    long long per_limit;
    long long total_limit;
    ~RestoreLimits() {
      config.modify_lsm_per_mem_size_limit(per_limit);
      config.modify_lsm_tol_mem_size_limit(total_limit);
    }
  } restore{config, config.getLsmPerMemSizeLimit(),
             config.getLsmTolMemSizeLimit()};
  config.modify_lsm_per_mem_size_limit(0);
  config.modify_lsm_tol_mem_size_limit(0);

  {
    LSM db(test_dir);
    db.put("a", "value-a");
    db.put("b", "value-b");
    EXPECT_EQ(db.get("a"), std::make_optional(std::string("value-a")));
    EXPECT_EQ(db.get("b"), std::make_optional(std::string("value-b")));
    auto file = FileObj::open(test_dir + "/wal.0", false);
    const auto records = Record::decode(file.read_to_slice(0, file.size()));
    const std::vector<Record> expected = {
        Record::createRecord(1), Record::putRecord(1, "a", "value-a"),
        Record::commitRecord(1), Record::createRecord(2),
        Record::putRecord(2, "b", "value-b"), Record::commitRecord(2)};
    EXPECT_EQ(records, expected);
    auto it = db.begin(0);
    expect_mvcc_records(it, {{"a", "value-a", 1}, {"b", "value-b", 2}});
  }
  TranManager saved(test_dir);
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 2u);
  EXPECT_EQ(saved.getNextTransactionId(), 3u);
}

// 目的：空 key／空 value 在分配 ID、写 WAL 和修改数据之前被拒绝。
// 特别检查对已有 key 传空 value 不会成为删除；错误之后仍可执行下一次合法写入。
TEST_F(LSMTest, DirectPutRejectsEmptyArgumentsWithoutAllocatingIds) {
  LSM db(test_dir);
  db.put("kept", "old");
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  const auto before = read_wal();
  const std::vector<std::pair<std::string, std::string>> invalid_inputs{
      {"", "value"}, {"kept", ""}, {"", ""}};
  for (const auto &[key, value] : invalid_inputs) {
    EXPECT_THROW(db.put(key, value), std::invalid_argument);
    EXPECT_EQ(read_wal(), before);
    EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
  }

  db.put("next", "accepted");
  auto it = db.begin(0);
  expect_mvcc_records(it, {{"kept", "old", 1}, {"next", "accepted", 2}});
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), 3u);
  ASSERT_TRUE(next->abort());
}

// 目的：Record 长度超限发生在 ID 分配之后，但尚未写 WAL 或数据。
// 该 ID 必须登记取消，避免后续合法写入刷盘时，连续检查点永远卡在这个缺口。
TEST_F(LSMTest, DirectPutOversizedRecordCancelsIdWithoutBlockingCheckpoint) {
  {
    LSM db(test_dir);
    db.put("kept", "old");
    const auto read_wal = [&] {
      auto file = FileObj::open(test_dir + "/wal.0", false);
      return file.read_to_slice(0, file.size());
    };
    const auto before = read_wal();
    const std::string oversized(std::numeric_limits<uint16_t>::max(), 'x');
    EXPECT_THROW(db.put("too-large", oversized), std::length_error);
    EXPECT_EQ(read_wal(), before);
    EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
    EXPECT_FALSE(db.get("too-large").has_value());

    db.put("after", "accepted");
    {
      auto it = db.begin(0);
      expect_mvcc_records(it, {{"after", "accepted", 3}, {"kept", "old", 1}});
    } // 迭代器持有 SST 读锁；先释放它，再调用需要 SST 写锁的 flush_all。
    db.flush_all();
  }
  TranManager saved(test_dir);
  EXPECT_TRUE(saved.is_aborted(2));
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 3u);
  EXPECT_EQ(saved.getNextTransactionId(), 4u);
}

// 同一线程先用 tx 暂存一条记录，再用 db 独立写入另一条。
// db 的写入应有自己的 ID 和完整日志，回滚 tx 后只留下 db 写入的值。
TEST_F(LSMTest, DirectPutSurvivesSameThreadTransactionAbort) {
  {
    LSM db(test_dir);
    auto tx = db.begin_tran(IsolationLevel::READ_COMMITTED);
    tx->put("key", "pending");
    db.put("other", "independent");

    EXPECT_FALSE(db.get("key"));
    EXPECT_EQ(tx->get("key"), "pending");
    EXPECT_EQ(db.get("other"), "independent");
    const auto direct_id = tx->get_tranc_id() + 1;
    auto file = FileObj::open(test_dir + "/wal.0", false);
    const std::vector<Record> expected = {
        Record::createRecord(direct_id),
        Record::putRecord(direct_id, "other", "independent"),
        Record::commitRecord(direct_id)};
    EXPECT_EQ(Record::decode(file.read_to_slice(0, file.size())), expected);

    ASSERT_TRUE(tx->abort());
    EXPECT_FALSE(db.get("key"));
    EXPECT_EQ(db.get("other"), "independent");
    auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
    EXPECT_EQ(next->get_tranc_id(), direct_id + 1);
    ASSERT_TRUE(next->abort());
  }
  LSM reopened(test_dir);
  EXPECT_FALSE(reopened.get("key"));
  EXPECT_EQ(reopened.get("other"), "independent");
}

// 两次写入命中同一个 key 时，普通写先成功。旧事务提交时应整笔失败，
// 另一条没有冲突的暂存记录也不能生效，重开后结果仍相同。
TEST_F(LSMTest, DirectPutConflictsWithOlderStagedWriteOnSameThread) {
  {
    LSM db(test_dir);
    auto tx = db.begin_tran(IsolationLevel::READ_COMMITTED);
    tx->put("k", "A");
    tx->put("extra", "pending");
    db.put("k", "B");
    EXPECT_EQ(tx->get("k"), "A");
    EXPECT_EQ(db.get("k"), "B");
    EXPECT_FALSE(tx->commit());
    EXPECT_EQ(db.get("k"), "B");
    EXPECT_FALSE(db.get("extra"));
  }
  LSM reopened(test_dir);
  EXPECT_EQ(reopened.get("k"), "B");
  EXPECT_FALSE(reopened.get("extra"));
}

// 读未提交事务即使较晚调用 put，仍沿用开始时的 ID。
// 普通写的版本号更大，所以两个版本都可见时读到 B。
TEST_F(LSMTest, DirectPutKeepsNewerVersionThanEarlierReadUncommittedTransaction) {
  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
  db.put("k", "B");
  tx->put("k", "A");
  EXPECT_EQ(tx->get("k"), "B");
  ASSERT_TRUE(tx->commit());
  EXPECT_EQ(db.get("k"), "B");
  auto history = db.begin(tx->get_tranc_id());
  expect_mvcc_records(history, {{"k", "A", tx->get_tranc_id()}});
}

// 目的：普通 put 与显式事务共用 ID 分配器，重复覆盖保留正确的最新版本和历史版本。
// 较旧的暂存事务不能覆盖后来成功的普通写入；后续显式提交和普通写入仍可继续。
TEST_F(LSMTest, DirectPutOverwritesAndSharesVersionsWithExplicitTransactions) {
  LSM db(test_dir);
  db.put("key", "first");
  auto older = db.begin_tran(IsolationLevel::READ_COMMITTED);
  ASSERT_EQ(older->get_tranc_id(), 2u);
  older->put("key", "staged-old");
  // 由另一个线程完成独立写，原事务随后提交时仍应检测到版本冲突。
  std::async(std::launch::async, [&db] { db.put("key", "second"); }).get();
  EXPECT_FALSE(older->commit());
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("second")));

  auto explicit_writer = db.begin_tran(IsolationLevel::READ_COMMITTED);
  ASSERT_EQ(explicit_writer->get_tranc_id(), 4u);
  explicit_writer->put("key", "explicit");
  ASSERT_TRUE(explicit_writer->commit());
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("explicit")));
  db.put("key", "last");
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("last")));
  db.flush_all();

  // 每次遍历结束即销毁迭代器，避免同一线程重复持有 SST 读锁。
  {
    auto current = db.begin(0);
    expect_mvcc_records(current, {{"key", "last", 5}});
  }
  {
    auto previous = db.begin(4);
    expect_mvcc_records(previous, {{"key", "explicit", 4}});
  }
  {
    auto first = db.begin(1);
    expect_mvcc_records(first, {{"key", "first", 1}});
  }
}

// 目的：空批次在新库和已有数据时都不分配 ID、不写 WAL，也不影响已有值。
TEST_F(LSMTest, DirectPutBatchEmptyInputDoesNotAllocateIdOrWriteWal) {
  LSM db(test_dir);
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  db.put_batch({});
  EXPECT_TRUE(read_wal().empty());
  db.put("kept", "old");
  const auto before = read_wal();
  const auto records = Record::decode(before);
  ASSERT_FALSE(records.empty());
  EXPECT_EQ(records.front().getTrancId(), 1u);

  db.put_batch({});
  EXPECT_EQ(read_wal(), before);
  EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), 2u);
  ASSERT_TRUE(next->abort());
}

// 同线程已有事务时，空批次和非法批次不消耗 ID，也不写入 WAL。
// 合法批次使用独立的 ID，整批按输入顺序写入，原事务仍可提交自己的修改。
TEST_F(LSMTest, DirectPutBatchCommitsIndependentlyOnSameThread) {
  LSM db(test_dir);
  db.put("existing", "old");
  auto tx = db.begin_tran(IsolationLevel::READ_COMMITTED);
  tx->put("mine", "pending");
  const auto wal_path = test_dir + "/wal.0";
  const auto wal_size = std::filesystem::file_size(wal_path);

  EXPECT_NO_THROW(db.put_batch({}));
  EXPECT_THROW(db.put_batch({{"existing", "new"}, {"bad", ""}}),
               std::invalid_argument);
  EXPECT_EQ(std::filesystem::file_size(wal_path), wal_size);
  EXPECT_EQ(db.get("existing"), "old");
  EXPECT_FALSE(db.get("bad"));

  db.put_batch({{"existing", "first"}, {"added", "new"}, {"existing", "last"}});
  EXPECT_EQ(db.get("existing"), "last");
  EXPECT_EQ(db.get("added"), "new");
  EXPECT_FALSE(db.get("mine"));
  EXPECT_EQ(tx->get("mine"), "pending");

  // 只解码本批追加的日志，重复 key 的两次写入都应保留。
  const auto batch_id = tx->get_tranc_id() + 1;
  auto file = FileObj::open(wal_path, false);
  ASSERT_GT(file.size(), wal_size);
  const std::vector<Record> expected{
      Record::createRecord(batch_id),
      Record::putRecord(batch_id, "existing", "first"),
      Record::putRecord(batch_id, "added", "new"),
      Record::putRecord(batch_id, "existing", "last"),
      Record::commitRecord(batch_id)};
  EXPECT_EQ(Record::decode(file.read_to_slice(wal_size, file.size() - wal_size)),
            expected);

  ASSERT_TRUE(tx->commit());
  EXPECT_EQ(db.get("mine"), "pending");
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), batch_id + 1);
  EXPECT_TRUE(next->abort());
}

// 显式事务回滚只撤销自己的暂存修改。普通批次写入同名 key 和其他 key 的
// 结果都应保留，关闭再打开数据库后也能读到。
TEST_F(LSMTest, DirectPutBatchSurvivesSameThreadTransactionAbort) {
  {
    LSM db(test_dir);
    auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
    tx->put("k", "pending");
    db.put_batch({{"k", "independent"}, {"other", "saved"}});
    EXPECT_EQ(tx->get("k"), "pending");
    EXPECT_EQ(db.get("k"), "independent");
    ASSERT_TRUE(tx->abort());
    EXPECT_EQ(db.get("k"), "independent");
    EXPECT_EQ(db.get("other"), "saved");
  }
  LSM reopened(test_dir);
  EXPECT_EQ(reopened.get("k"), "independent");
  EXPECT_EQ(reopened.get("other"), "saved");
}

// 目的：批次后部出现空 key 或空 value 时，整批在分配 ID／写日志之前被拒绝。
// 前面的合法新增和覆盖都不能提前生效，已有数据和 WAL 字节保持不变。
TEST_F(LSMTest, DirectPutBatchRejectsLateEmptyArgumentBeforeAnyWrite) {
  LSM db(test_dir);
  db.put("kept", "old");
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  const auto before = read_wal();
  const std::vector<std::vector<std::pair<std::string, std::string>>> batches{
      {{"new", "value"}, {"kept", "replacement"}, {"", "bad-key"}},
      {{"new", "value"}, {"kept", "replacement"}, {"late", ""}}};
  for (const auto &batch : batches) {
    EXPECT_THROW(db.put_batch(batch), std::invalid_argument);
    EXPECT_EQ(read_wal(), before);
    EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
    EXPECT_FALSE(db.get("new").has_value());
    EXPECT_FALSE(db.get("late").has_value());
  }
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), 2u);
  ASSERT_TRUE(next->abort());
}

// 目的：整批共用一个 ID，WAL 保留输入顺序和重复 key，最终数据采用最后一次值。
// 零内存阈值使数据批次与完成标记分别自动刷盘，验证提交登记和刷盘通知的衔接。
TEST_F(LSMTest, DirectPutBatchPreservesWalOrderAndRegistersAutomaticFlush) {
  auto &config = const_cast<TomlConfig &>(TomlConfig::getInstance());
  struct RestoreLimits {
    TomlConfig &config;
    long long per_limit;
    long long total_limit;
    ~RestoreLimits() {
      config.modify_lsm_per_mem_size_limit(per_limit);
      config.modify_lsm_tol_mem_size_limit(total_limit);
    }
  } restore{config, config.getLsmPerMemSizeLimit(),
             config.getLsmTolMemSizeLimit()};
  config.modify_lsm_per_mem_size_limit(0);
  config.modify_lsm_tol_mem_size_limit(0);

  {
    LSM db(test_dir);
    db.put_batch({{"b", "first-b"}, {"a", "value-a"}, {"b", "last-b"}});
    EXPECT_EQ(db.get("a"), std::make_optional(std::string("value-a")));
    EXPECT_EQ(db.get("b"), std::make_optional(std::string("last-b")));
    auto file = FileObj::open(test_dir + "/wal.0", false);
    const auto records = Record::decode(file.read_to_slice(0, file.size()));
    const std::vector<Record> expected{
        Record::createRecord(1), Record::putRecord(1, "b", "first-b"),
        Record::putRecord(1, "a", "value-a"),
        Record::putRecord(1, "b", "last-b"), Record::commitRecord(1)};
    EXPECT_EQ(records, expected);
    {
      // 迭代器持有 SST 读锁，必须在后续刷盘／DB 析构前先销毁。
      auto it = db.begin(0);
      expect_mvcc_records(it, {{"a", "value-a", 1}, {"b", "last-b", 1}});
    }
  }
  TranManager saved(test_dir);
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 1u);
  EXPECT_EQ(saved.getNextTransactionId(), 2u);
}

// 目的：批次前几条 Record 已在内存中构造、后部 Record 长度超限时，整批仍不能写出。
// 失败 ID 登记取消，随后合法批次刷盘后，检查点可以越过该编号继续推进。
TEST_F(LSMTest, DirectPutBatchLateOversizedRecordCancelsWholeBatch) {
  {
    LSM db(test_dir);
    db.put("kept", "old");
    const auto read_wal = [&] {
      auto file = FileObj::open(test_dir + "/wal.0", false);
      return file.read_to_slice(0, file.size());
    };
    const auto before = read_wal();
    const std::vector<std::pair<std::string, std::string>> invalid_batch{
        {"new", "value"}, {"kept", "replacement"},
        {"too-large", std::string(std::numeric_limits<uint16_t>::max(), 'x')}};
    EXPECT_THROW(db.put_batch(invalid_batch), std::length_error);
    EXPECT_EQ(read_wal(), before);
    EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
    EXPECT_FALSE(db.get("new").has_value());
    EXPECT_FALSE(db.get("too-large").has_value());

    db.put_batch({{"after-a", "value-a"}, {"after-b", "value-b"}});
    EXPECT_EQ(db.get("after-a"), std::make_optional(std::string("value-a")));
    EXPECT_EQ(db.get("after-b"), std::make_optional(std::string("value-b")));
    db.flush_all();
  }
  TranManager saved(test_dir);
  EXPECT_TRUE(saved.is_aborted(2));
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 3u);
  EXPECT_EQ(saved.getNextTransactionId(), 4u);
}

// 同一线程分别用 tx 和 db 删除不同的 key。回滚 tx 后，只有 tx 删除的
// 数据恢复可见，db 删除的 key 在重开数据库后也应保持删除状态。
TEST_F(LSMTest, DirectRemoveSurvivesSameThreadTransactionAbort) {
  {
    LSM db(test_dir);
    db.put_batch({{"single", "old"}, {"owned", "old"}});
    auto tx = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
    tx->remove("owned");
    EXPECT_FALSE(db.get("owned"));

    const auto wal_path = test_dir + "/wal.0";
    const auto before = std::filesystem::file_size(wal_path);
    EXPECT_THROW(db.remove(""), std::invalid_argument);
    EXPECT_EQ(std::filesystem::file_size(wal_path), before);
    db.remove("single");
    EXPECT_FALSE(db.get("single"));

    // 空 key 不消耗 ID。普通删除使用下一个 ID，独立写出完整的删除日志。
    const auto id = tx->get_tranc_id() + 1;
    auto file = FileObj::open(wal_path, false);
    ASSERT_GT(file.size(), before);
    const std::vector<Record> expected{
        Record::createRecord(id), Record::deleteRecord(id, "single"),
        Record::commitRecord(id)};
    EXPECT_EQ(Record::decode(file.read_to_slice(before, file.size() - before)),
              expected);

    ASSERT_TRUE(tx->abort());
    EXPECT_EQ(db.get("owned"), "old");
    EXPECT_FALSE(db.get("single"));
  }
  LSM reopened(test_dir);
  EXPECT_EQ(reopened.get("owned"), "old");
  EXPECT_FALSE(reopened.get("single"));
}

// 普通删除生成的新墓碑也参与写冲突检查。旧事务不能把已删除的 key
// 重新写回来，暂存的其他修改也不能生效。
TEST_F(LSMTest, DirectRemoveConflictsWithOlderStagedWriteOnSameThread) {
  LSM db(test_dir);
  db.put("k", "old");
  auto tx = db.begin_tran(IsolationLevel::READ_COMMITTED);
  tx->put("k", "pending");
  tx->put("extra", "pending");
  db.remove("k");
  EXPECT_FALSE(tx->commit());
  EXPECT_FALSE(db.get("k"));
  EXPECT_FALSE(db.get("extra"));
}

// 同线程已有事务时，空批次和非法批次仍不写 WAL、不分配 ID。
// 合法批次只分配一个新 ID，日志保留删除顺序，原事务仍能独立提交。
TEST_F(LSMTest, DirectRemoveBatchCommitsIndependentlyOnSameThread) {
  LSM db(test_dir);
  db.put_batch({{"a", "old"}, {"b", "old"}, {"owned", "old"}});
  auto tx = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
  tx->remove("owned");
  const auto wal_path = test_dir + "/wal.0";
  const auto wal_size = std::filesystem::file_size(wal_path);

  EXPECT_NO_THROW(db.remove_batch({}));
  EXPECT_THROW(db.remove_batch({"a", ""}), std::invalid_argument);
  EXPECT_EQ(std::filesystem::file_size(wal_path), wal_size);
  EXPECT_EQ(db.get("a"), "old");
  EXPECT_EQ(db.get("b"), "old");

  db.remove_batch({"b", "a"});
  EXPECT_FALSE(db.get("a"));
  EXPECT_FALSE(db.get("b"));
  const auto batch_id = tx->get_tranc_id() + 1;
  auto file = FileObj::open(wal_path, false);
  ASSERT_GT(file.size(), wal_size);
  const std::vector<Record> expected{
      Record::createRecord(batch_id), Record::deleteRecord(batch_id, "b"),
      Record::deleteRecord(batch_id, "a"), Record::commitRecord(batch_id)};
  EXPECT_EQ(Record::decode(file.read_to_slice(wal_size, file.size() - wal_size)),
            expected);

  ASSERT_TRUE(tx->commit());
  EXPECT_FALSE(db.get("owned"));
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), batch_id + 1);
  EXPECT_TRUE(next->abort());
}

// 事务自己的删除和普通批量删除都写入了墓碑。回滚时只撤销前者，
// 重开数据库后，批次中的两个 key 依然查不到。
TEST_F(LSMTest, DirectRemoveBatchSurvivesSameThreadTransactionAbort) {
  {
    LSM db(test_dir);
    db.put_batch({{"a", "old"}, {"b", "old"}, {"owned", "old"}});
    auto tx = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
    tx->remove("owned");
    EXPECT_FALSE(db.get("owned"));
    db.remove_batch({"a", "b"});
    ASSERT_TRUE(tx->abort());
    EXPECT_EQ(db.get("owned"), "old");
    EXPECT_FALSE(db.get("a"));
    EXPECT_FALSE(db.get("b"));
  }
  LSM reopened(test_dir);
  EXPECT_EQ(reopened.get("owned"), "old");
  EXPECT_FALSE(reopened.get("a"));
  EXPECT_FALSE(reopened.get("b"));
}

// 目的：普通 remove 写出 CREATE、DELETE、COMMIT，删除已有值，但保留旧版本。
// 分别在 MemTable 和 SST 上检查历史读取；迭代器只在局部作用域内存活，不跨越 flush。
TEST_F(LSMTest, DirectRemoveWritesDeleteWalAndPreservesHistory) {
  LSM db(test_dir);
  db.put("key", "old");
  db.remove("key");
  auto file = FileObj::open(test_dir + "/wal.0", false);
  const auto records = Record::decode(file.read_to_slice(0, file.size()));
  const std::vector<Record> expected{
      Record::createRecord(1), Record::putRecord(1, "key", "old"),
      Record::commitRecord(1), Record::createRecord(2),
      Record::deleteRecord(2, "key"), Record::commitRecord(2)};
  EXPECT_EQ(records, expected);

  for (bool flushed : {false, true}) {
    SCOPED_TRACE(flushed);
    if (flushed)
      db.flush_all();
    EXPECT_FALSE(db.get("key").has_value());
    {
      auto history = db.begin(1);
      expect_mvcc_records(history, {{"key", "old", 1}});
    }
    {
      auto current = db.begin(0);
      EXPECT_TRUE(current.is_end());
    }
  }
}

// 目的：不存在的 key 也允许删除，每次使用新 ID 并写入完整 DELETE 日志。
// 零内存阈值使墓碑和完成标记分别自动刷盘，关闭后检查连续刷盘进度。
TEST_F(LSMTest, DirectRemoveMissingKeyRegistersAutomaticFlush) {
  auto &config = const_cast<TomlConfig &>(TomlConfig::getInstance());
  struct RestoreLimits {
    TomlConfig &config;
    long long per_limit;
    long long total_limit;
    ~RestoreLimits() {
      config.modify_lsm_per_mem_size_limit(per_limit);
      config.modify_lsm_tol_mem_size_limit(total_limit);
    }
  } restore{config, config.getLsmPerMemSizeLimit(),
             config.getLsmTolMemSizeLimit()};
  config.modify_lsm_per_mem_size_limit(0);
  config.modify_lsm_tol_mem_size_limit(0);

  {
    LSM db(test_dir);
    db.remove("missing");
    db.remove("missing");
    EXPECT_FALSE(db.get("missing").has_value());
    auto file = FileObj::open(test_dir + "/wal.0", false);
    const auto records = Record::decode(file.read_to_slice(0, file.size()));
    const std::vector<Record> expected{
        Record::createRecord(1), Record::deleteRecord(1, "missing"),
        Record::commitRecord(1), Record::createRecord(2),
        Record::deleteRecord(2, "missing"), Record::commitRecord(2)};
    EXPECT_EQ(records, expected);
  }
  TranManager saved(test_dir);
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 2u);
  EXPECT_EQ(saved.getNextTransactionId(), 3u);
}

// 目的：空 key 在分配 ID 或写入 WAL 前被拒绝，不影响已有数据和内部完成标记。
// 错误之后仍能正常删除合法 key，下一次正式事务使用连续编号。
TEST_F(LSMTest, DirectRemoveRejectsEmptyKeyWithoutAllocatingId) {
  LSM db(test_dir);
  db.put("kept", "old");
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  const auto before = read_wal();
  EXPECT_THROW(db.remove(""), std::invalid_argument);
  EXPECT_EQ(read_wal(), before);
  EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
  db.remove("kept");
  EXPECT_FALSE(db.get("kept").has_value());
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), 3u);
  ASSERT_TRUE(next->abort());
}

// 目的：过长 key 无法编码为 DELETE 时，不写日志、不影响已有数据，并结算失败 ID。
// 后续合法删除完成刷盘后，检查点应越过该取消 ID，而不是一直停在它之前。
TEST_F(LSMTest, DirectRemoveOversizedKeyCancelsIdWithoutBlockingCheckpoint) {
  {
    LSM db(test_dir);
    db.put("kept", "old");
    const auto read_wal = [&] {
      auto file = FileObj::open(test_dir + "/wal.0", false);
      return file.read_to_slice(0, file.size());
    };
    const auto before = read_wal();
    const std::string oversized(std::numeric_limits<uint16_t>::max(), 'k');
    EXPECT_THROW(db.remove(oversized), std::length_error);
    EXPECT_EQ(read_wal(), before);
    EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
    db.remove("kept");
    EXPECT_FALSE(db.get("kept").has_value());
    db.flush_all();
  }
  TranManager saved(test_dir);
  EXPECT_TRUE(saved.is_aborted(2));
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 3u);
  EXPECT_EQ(saved.getNextTransactionId(), 4u);
}

// 目的：空批量删除在新库和已有数据时都不消耗 ID、不写 WAL，也不影响原值。
TEST_F(LSMTest, DirectRemoveBatchEmptyInputDoesNotAllocateIdOrWriteWal) {
  LSM db(test_dir);
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  db.remove_batch({});
  EXPECT_TRUE(read_wal().empty());
  db.put("kept", "old");
  const auto before = read_wal();
  db.remove_batch({});
  EXPECT_EQ(read_wal(), before);
  EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), 2u);
  ASSERT_TRUE(next->abort());
}

// 目的：后部 key 为空时，整批在分配 ID 和写日志前拒绝，前面的合法 key 也不能删除。
TEST_F(LSMTest, DirectRemoveBatchRejectsLateEmptyKeyBeforeAnyDelete) {
  LSM db(test_dir);
  db.put_batch({{"a", "value-a"}, {"b", "value-b"}});
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  const auto before = read_wal();
  const std::vector<std::string> invalid_keys{"a", "missing", "b", ""};
  EXPECT_THROW(db.remove_batch(invalid_keys), std::invalid_argument);
  EXPECT_EQ(read_wal(), before);
  EXPECT_EQ(db.get("a"), std::make_optional(std::string("value-a")));
  EXPECT_EQ(db.get("b"), std::make_optional(std::string("value-b")));
  EXPECT_FALSE(db.get("missing").has_value());
  auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(next->get_tranc_id(), 2u);
  ASSERT_TRUE(next->abort());
}

// 目的：整批删除共用一个 ID，日志按输入顺序保留重复 key 和不存在的 key。
// 零内存阈值验证自动刷盘和完成登记；旧版本仍可通过历史读取上限访问。
TEST_F(LSMTest, DirectRemoveBatchPreservesWalOrderAndRegistersAutomaticFlush) {
  auto &config = const_cast<TomlConfig &>(TomlConfig::getInstance());
  struct RestoreLimits {
    TomlConfig &config;
    long long per_limit;
    long long total_limit;
    ~RestoreLimits() {
      config.modify_lsm_per_mem_size_limit(per_limit);
      config.modify_lsm_tol_mem_size_limit(total_limit);
    }
  } restore{config, config.getLsmPerMemSizeLimit(),
             config.getLsmTolMemSizeLimit()};
  config.modify_lsm_per_mem_size_limit(0);
  config.modify_lsm_tol_mem_size_limit(0);

  {
    LSM db(test_dir);
    db.put_batch({{"a", "value-a"}, {"b", "value-b"}, {"keep", "value-keep"}});
    db.remove_batch({"b", "missing", "a", "b"});
    EXPECT_FALSE(db.get("a").has_value());
    EXPECT_FALSE(db.get("b").has_value());
    EXPECT_FALSE(db.get("missing").has_value());
    EXPECT_EQ(db.get("keep"), std::make_optional(std::string("value-keep")));
    auto file = FileObj::open(test_dir + "/wal.0", false);
    const auto records = Record::decode(file.read_to_slice(0, file.size()));
    const std::vector<Record> expected{
        Record::createRecord(1), Record::putRecord(1, "a", "value-a"),
        Record::putRecord(1, "b", "value-b"),
        Record::putRecord(1, "keep", "value-keep"), Record::commitRecord(1),
        Record::createRecord(2), Record::deleteRecord(2, "b"),
        Record::deleteRecord(2, "missing"), Record::deleteRecord(2, "a"),
        Record::deleteRecord(2, "b"), Record::commitRecord(2)};
    EXPECT_EQ(records, expected);
    {
      auto history = db.begin(1);
      expect_mvcc_records(history, {{"a", "value-a", 1}, {"b", "value-b", 1},
                                   {"keep", "value-keep", 1}});
    }
    {
      // 释放迭代器的 SST 读锁后，DB 析构才可以执行后续刷盘。
      auto current = db.begin(0);
      expect_mvcc_records(current, {{"keep", "value-keep", 1}});
    }
  }
  TranManager saved(test_dir);
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 2u);
  EXPECT_EQ(saved.getNextTransactionId(), 3u);
}

// 目的：后部 key 超出 DELETE 编码长度时，前面已构造的记录也不能写 WAL 或删除数据。
// 失败 ID 登记取消，下一批合法删除刷盘后，检查点应越过该编号继续推进。
TEST_F(LSMTest, DirectRemoveBatchLateOversizedKeyCancelsWholeBatch) {
  {
    LSM db(test_dir);
    db.put_batch({{"a", "value-a"}, {"b", "value-b"}, {"keep", "value-keep"}});
    const auto read_wal = [&] {
      auto file = FileObj::open(test_dir + "/wal.0", false);
      return file.read_to_slice(0, file.size());
    };
    const auto before = read_wal();
    const std::vector<std::string> invalid_keys{
        "a", "b", std::string(std::numeric_limits<uint16_t>::max(), 'k')};
    EXPECT_THROW(db.remove_batch(invalid_keys), std::length_error);
    EXPECT_EQ(read_wal(), before);
    EXPECT_EQ(db.get("a"), std::make_optional(std::string("value-a")));
    EXPECT_EQ(db.get("b"), std::make_optional(std::string("value-b")));
    EXPECT_EQ(db.get("keep"), std::make_optional(std::string("value-keep")));

    db.remove_batch({"a", "b"});
    EXPECT_FALSE(db.get("a").has_value());
    EXPECT_FALSE(db.get("b").has_value());
    EXPECT_EQ(db.get("keep"), std::make_optional(std::string("value-keep")));
    db.flush_all();
  }
  TranManager saved(test_dir);
  EXPECT_TRUE(saved.is_aborted(2));
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 3u);
  EXPECT_EQ(saved.getNextTransactionId(), 4u);
}

// 目的：正常 clear 与重复空 clear 都保留 ID 进度；新写入进入重新创建的 WAL。
// 即使仍持有已结束的事务句柄也允许清空；关闭重开后旧数据消失，新数据和编号继续有效。
TEST_F(LSMTest, ClearPreservesIdsAndWritesFreshWalAcrossRestart) {
  {
    LSM db(test_dir);
    db.clear();
    db.clear();
    auto old = db.begin_tran(IsolationLevel::READ_COMMITTED);
    ASSERT_EQ(old->get_tranc_id(), 1u);
    old->put("old", "value");
    ASSERT_TRUE(old->commit());
    db.flush_all();
    auto cancelled = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
    ASSERT_EQ(cancelled->get_tranc_id(), 2u);
    cancelled->put("cancelled", "dirty");
    ASSERT_TRUE(cancelled->abort());

    db.clear();
    db.clear();
    EXPECT_FALSE(db.get("old").has_value());
    EXPECT_FALSE(db.get("cancelled").has_value());
    EXPECT_TRUE(TxAccess::is_committed(*old));
    EXPECT_TRUE(TxAccess::is_aborted(*cancelled));
    db.put("new", "value");
    auto file = FileObj::open(test_dir + "/wal.0", false);
    const auto records = Record::decode(file.read_to_slice(0, file.size()));
    const std::vector<Record> expected{
        Record::createRecord(3), Record::putRecord(3, "new", "value"),
        Record::commitRecord(3)};
    EXPECT_EQ(records, expected);
  }
  {
    LSM reopened(test_dir);
    EXPECT_FALSE(reopened.get("old").has_value());
    EXPECT_FALSE(reopened.get("cancelled").has_value());
    EXPECT_EQ(reopened.get("new"), std::make_optional(std::string("value")));
    auto next = reopened.begin_tran(IsolationLevel::READ_COMMITTED);
    EXPECT_EQ(next->get_tranc_id(), 4u);
    ASSERT_TRUE(next->abort());
  }
}

// 目的：存在活跃 RC 或 RU 事务时，clear 必须在删数据或停止原 WAL 之前拒绝。
// 拒绝后保留旧数据和日志，原事务仍能继续写入、提交；全部结束后可以正常清空。
TEST_F(LSMTest, ClearRejectsActiveTransactionsWithoutChangingDataOrWal) {
  LSM db(test_dir);
  auto base = db.begin_tran(IsolationLevel::READ_COMMITTED);
  base->put("kept", "old");
  ASSERT_TRUE(base->commit());
  db.flush_all();
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };

  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::READ_UNCOMMITTED}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto context = db.begin_tran(level);
    const auto key = "active-" + std::to_string(context->get_tranc_id());
    context->put(key, "before");
    const auto value_before = db.get(key);
    const auto wal_before = read_wal();

    EXPECT_THROW(db.clear(), std::logic_error);
    EXPECT_EQ(db.get("kept"), std::make_optional(std::string("old")));
    EXPECT_EQ(db.get(key), value_before);
    EXPECT_EQ(read_wal(), wal_before);
    context->put(key, "after");
    ASSERT_TRUE(context->commit());
    EXPECT_EQ(db.get(key), std::make_optional(std::string("after")));
  }
  EXPECT_NO_THROW(db.clear());
  EXPECT_FALSE(db.get("kept").has_value());
}

#ifndef _WIN32
// 目的：删除文件失败后，LSM 不重置事务状态，也不启动新的 WAL；恢复权限后可以重试。
// 不要求失败时内存数据自动回退。权限 RAII 晚于 DB 创建，保证早于 DB 析构恢复权限。
TEST_F(LSMTest, ClearDeletionFailurePreservesStateAndAllowsRetry) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "root may bypass directory write permissions";
  LSM db(test_dir);
  auto base = db.begin_tran(IsolationLevel::READ_COMMITTED);
  base->put("old", "value");
  ASSERT_TRUE(base->commit());
  db.flush_all();
  auto cancelled = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
  cancelled->put("cancelled", "dirty");
  ASSERT_TRUE(cancelled->abort());
  auto manager = TxAccess::manager(*cancelled).lock();
  ASSERT_TRUE(manager);
  manager->write_tranc_id_file();
  const auto dir = std::filesystem::path(test_dir);
  const auto kept = dir / "must-stay.bin";
  FileObj::create_and_write(kept.string(), {11, 22, 33});
  const auto read_bytes = [](const std::filesystem::path &path) {
    auto file = FileObj::open(path.string(), false);
    return file.read_to_slice(0, file.size());
  };
  const auto state_before = read_bytes(dir / "tranc_id");
  const auto wal_before = read_bytes(dir / "wal.0");
  struct RestorePermissions {
    std::filesystem::path path;
    std::filesystem::perms permissions;
    ~RestorePermissions() {
      std::error_code ignored;
      std::filesystem::permissions(path, permissions,
                                   std::filesystem::perm_options::replace, ignored);
    }
  } restore{dir, std::filesystem::status(dir).permissions()};
  std::filesystem::permissions(
      dir, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec,
      std::filesystem::perm_options::replace);

  EXPECT_THROW(db.clear(), std::filesystem::filesystem_error);
  EXPECT_TRUE(std::filesystem::exists(kept));
  EXPECT_EQ(read_bytes(dir / "tranc_id"), state_before);
  EXPECT_EQ(read_bytes(dir / "wal.0"), wal_before);
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), base->get_tranc_id());
  EXPECT_TRUE(manager->is_aborted(cancelled->get_tranc_id()));
  EXPECT_FALSE(manager->write_to_wal({}));
  EXPECT_FALSE(std::filesystem::exists(dir / "wal.1"));

  std::filesystem::permissions(dir, restore.permissions,
                               std::filesystem::perm_options::replace);
  ASSERT_NO_THROW(db.clear());
  EXPECT_FALSE(std::filesystem::exists(kept));
  EXPECT_FALSE(db.get("old").has_value());
  EXPECT_FALSE(db.get("cancelled").has_value());
  EXPECT_FALSE(manager->is_aborted(cancelled->get_tranc_id()));
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), cancelled->get_tranc_id());
  db.put("new", "works");
  EXPECT_EQ(db.get("new"), std::make_optional(std::string("works")));
  const std::vector<Record> expected{
      Record::createRecord(cancelled->get_tranc_id() + 1),
      Record::putRecord(cancelled->get_tranc_id() + 1, "new", "works"),
      Record::commitRecord(cancelled->get_tranc_id() + 1)};
  EXPECT_EQ(Record::decode(read_bytes(dir / "wal.0")), expected);
}
#endif

#if GTEST_HAS_DEATH_TEST
// 目的：同一种真实 SST 创建失败，显式 flush 仍抛异常，LSM 析构则记录错误并正常返回。
// 在子进程中销毁 DB，避免旧实现的 terminate 杀死整套测试；threadsafe 模式避免继承线程锁。
// 只用目录占住目标文件路径，不制造部分 SST 写入，也不注入私有字段或内存分配错误。
TEST_F(LSMTest, LSMDestructorContainsFlushFailureWithoutHidingExplicitErrors) {
  struct RestoreDeathTestStyle {
    std::string value;
    ~RestoreDeathTestStyle() { ::testing::FLAGS_gtest_death_test_style = value; }
  } restore{::testing::FLAGS_gtest_death_test_style};
  ::testing::FLAGS_gtest_death_test_style = "threadsafe";

  ASSERT_EXIT(
      {
        try {
          // 只调整子进程内的配置，保证这笔小事务仍在内存，等待本用例主动触发刷盘。
          auto &config = const_cast<TomlConfig &>(TomlConfig::getInstance());
          config.modify_lsm_per_mem_size_limit(1024 * 1024);
          config.modify_lsm_tol_mem_size_limit(4 * 1024 * 1024);
          {
            LSM db(test_dir);
            auto probe = db.begin_tran(IsolationLevel::READ_COMMITTED);
            probe->put("key", "value");
            if (!probe->commit())
              std::_Exit(11);
            auto engine = TxAccess::engine(*probe);
            probe.reset(); // 已结束且释放上下文，没有活跃事务或迭代器。
            if (engine->memtable.get_total_size() == 0)
              std::_Exit(12);
            std::filesystem::create_directory(
                engine->get_sst_path(engine->next_sst_id, 0));

            bool reported = false;
            try {
              db.flush();
            } catch (const std::exception &) {
              reported = true;
            }
            if (!reported || engine->memtable.get_total_size() == 0)
              std::_Exit(13);

            // 失败的 flush 已经分配过 SST ID，析构会使用下一个 ID 重试。
            // 必须再次占住当前目标，否则析构可能写成功，无法验证异常处理。
            std::filesystem::create_directory(
                engine->get_sst_path(engine->next_sst_id, 0));
          } // 在这里执行 LSM 析构；旧实现会 terminate，修正后应继续运行。
          std::_Exit(0);
        } catch (...) {
          std::_Exit(14);
        }
      },
      ::testing::ExitedWithCode(0), "");

  // 析构没有终止进程，不代表刷盘成功；原 COMMIT 日志和待恢复进度必须保留。
  auto file = FileObj::open(test_dir + "/wal.0", false);
  const auto records = Record::decode(file.read_to_slice(0, file.size()));
  const std::vector<Record> expected{
      Record::createRecord(1), Record::putRecord(1, "key", "value"),
      Record::commitRecord(1)};
  EXPECT_EQ(records, expected);
  TranManager saved(test_dir);
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), 0u);
  EXPECT_FALSE(saved.is_aborted(1));
}
#endif

// 目的：只读事务也能完成刷盘登记，不为其完成标记创建空 SST。
// 场景：通过公开事务入口查询一个不存在的 key，提交后显式刷盘并正常关闭。
// 预期：没有 SST 文件，持久化检查点覆盖这个事务，下一事务 ID 正确延续。
TEST_F(LSMTest, ReadOnlyCommitFlushesMarkerWithoutCreatingSst) {
  uint64_t committed_id = 0;
  {
    LSM db(test_dir);
    auto context = db.begin_tran(IsolationLevel::REPEATABLE_READ);
    committed_id = context->get_tranc_id();
    EXPECT_FALSE(context->get("missing").has_value());
    ASSERT_TRUE(context->commit());
    ASSERT_NO_THROW(db.flush_all());

    for (const auto &entry : std::filesystem::directory_iterator(test_dir)) {
      EXPECT_FALSE(entry.path().filename().string().starts_with("sst_"));
    }
  }

  TranManager saved(test_dir);
  EXPECT_EQ(saved.get_checkpoint_tranc_id(), committed_id);
  EXPECT_EQ(saved.getNextTransactionId(), committed_id + 1);
}

// 目的：Engine 的刷盘返回值不依赖是否绑定事务管理器。
// 场景：底层 Engine 单独处理只有完成标记的表，没有管理器接收通知。
// 预期：返回本次最大 ID 8，清空内存且不登记 SST；再次刷空表返回 0。
TEST_F(LSMTest, EngineMarkerOnlyFlushReturnsIdWithoutManager) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  engine->memtable.put("", "", 5);
  engine->memtable.put("", "", 8);
  EXPECT_EQ(engine->flush(), 8u);
  EXPECT_EQ(engine->memtable.get_total_size(), 0u);
  EXPECT_TRUE(engine->ssts.empty());
  EXPECT_TRUE(engine->level_sst_ids.empty());
  EXPECT_EQ(engine->flush(), 0u);
}

// 目的：6000 次普通独立写入使用不同的 key 和小 value，应能正常刷盘并重开读取。
// 这不是用户给同一个 key 写入大量版本：每次 put 产生的内部完成标记虽然共用空 key，
// 也不应让这组正常业务写入因标记集中在一个 Block 而触发 16 位偏移超限。
TEST_F(LSMTest, ManyIndependentWritesCanFlush) {
  auto &config = const_cast<TomlConfig &>(TomlConfig::getInstance());
  struct RestoreLimits {
    TomlConfig &config;
    long long per_limit;
    long long total_limit;
    ~RestoreLimits() {
      config.modify_lsm_per_mem_size_limit(per_limit);
      config.modify_lsm_tol_mem_size_limit(total_limit);
    }
  } restore{config, config.getLsmPerMemSizeLimit(),
             config.getLsmTolMemSizeLimit()};
  // 让这组小记录完整留在内存，统一由下面的显式 flush 触发刷盘。
  config.modify_lsm_per_mem_size_limit(16 * 1024 * 1024);
  config.modify_lsm_tol_mem_size_limit(64 * 1024 * 1024);
  constexpr int count = 6000;
  {
    LSM db(test_dir);
    for (int i = 0; i < count; ++i)
      db.put("independent-" + std::to_string(i), "v-" + std::to_string(i));
    ASSERT_NO_THROW(db.flush_all());
    for (int i : {0, count / 2, count - 1})
      EXPECT_EQ(db.get("independent-" + std::to_string(i)),
                std::make_optional("v-" + std::to_string(i)));
  }
  {
    LSM reopened(test_dir);
    for (int i : {0, count / 2, count - 1})
      EXPECT_EQ(reopened.get("independent-" + std::to_string(i)),
                std::make_optional("v-" + std::to_string(i)));
  }
}

TEST_F(LSMTest, BasicOperations) {
  LSM lsm(test_dir);

  // Test put and get
  lsm.put("key1", "value1");
  EXPECT_EQ(lsm.get("key1").value(), "value1");

  // Test update
  lsm.put("key1", "new_value");
  EXPECT_EQ(lsm.get("key1").value(), "new_value");

  // Test remove
  lsm.remove("key1");
  EXPECT_FALSE(lsm.get("key1").has_value());

  // Test non-existent key
  EXPECT_FALSE(lsm.get("nonexistent").has_value());
}

// 目的：验证普通写入和删除在正常关闭、重开后仍然正确。
// 场景：写入 key0～key99999，每逢 i 为非零的 10 的倍数就删除 key(i-10)，
//       共 100000 次 put、9999 次 remove；离开作用域触发析构刷盘，然后重开。
// 预期：存活 key 的 value 与参考 map 一致，被删除及从未写入的 key 不存在。
//       这是正常重启测试，不模拟异常退出；计时覆盖整个用例，不只是 flush。
TEST_F(LSMTest, Persistence) {
  std::unordered_map<std::string, std::string> kvs;
  int num = 100000;
  {
    LSM lsm(test_dir);
    for (int i = 0; i < num; ++i) {
      std::string key = "key" + std::to_string(i);
      std::string value = "value" + std::to_string(i);
      lsm.put(key, value);
      kvs[key] = value;

      // 删除之前被10整除的key
      if (i % 10 == 0 && i != 0) {
        std::string del_key = "key" + std::to_string(i - 10);
        lsm.remove(del_key);
        kvs.erase(del_key);
      }
    }
  } // LSM destructor called here

  // Create new LSM instance
  LSM lsm(test_dir);
  for (int i = 0; i < num; ++i) {
    std::string key = "key" + std::to_string(i);
    if (kvs.find(key) != kvs.end()) {
      EXPECT_EQ(lsm.get(key).value(), kvs[key]);
    } else {
      if (key == "key4410") {
        // debug
        auto res = lsm.get("key4410");
      }
      if (lsm.get(key).has_value()) {
        std::cout << "key" << i << " not exist but found" << std::endl;
        exit(-1);
      }
      // EXPECT_FALSE(lsm.get(key).has_value());
    }
  }

  // Query a not exist key
  EXPECT_FALSE(lsm.get("nonexistent").has_value());
}

// Test large scale operations
TEST_F(LSMTest, LargeScaleOperations) {
  LSM lsm(test_dir);
  std::vector<std::pair<std::string, std::string>> data;

  // Insert enough data to trigger multiple flushes
  for (int i = 0; i < 1000; i++) {
    std::string key = "key" + std::to_string(i);
    std::string value = "value" + std::to_string(i);
    lsm.put(key, value);
    data.emplace_back(key, value);
  }

  // Verify all data
  for (const auto &[key, value] : data) {
    EXPECT_EQ(lsm.get(key).value(), value);
  }
}

// Test iterator functionality
TEST_F(LSMTest, IteratorOperations) {
  LSM lsm(test_dir);
  std::map<std::string, std::string> reference;

  // Insert data
  for (int i = 0; i < 100; i++) {
    std::string key = "key" + std::to_string(i);
    std::string value = "value" + std::to_string(i);
    lsm.put(key, value);
    reference[key] = value;
  }

  // Test iterator
  auto it = lsm.begin(0);
  auto ref_it = reference.begin();

  while (it != lsm.end() && ref_it != reference.end()) {
    EXPECT_EQ(it->first, ref_it->first);
    EXPECT_EQ(it->second, ref_it->second);
    ++it;
    ++ref_it;
  }

  EXPECT_EQ(it == lsm.end(), ref_it == reference.end());
}

// 目的：验证内部事务完成标记不会影响最终用户遍历的 key 顺序。
// 场景：MemTable 含空 key 标记和 A，L0 SST 含 Z；归并时必须先处理标记，
//       才能露出被它挡住的 A。直接构造提交后的数据状态，不依赖尚未完成的 WAL。
// 预期：最终只输出 A、Z，顺序正确；不限定标记必须在哪一层过滤。
TEST_F(LSMTest, TransactionMarkerDoesNotReorderMergedIteration) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);

  SSTBuilder builder(256, false);
  builder.add("Z", "disk-value", 3);
  const size_t sst_id = engine->next_sst_id++;
  engine->ssts[sst_id] = builder.build(
      sst_id, engine->get_sst_path(sst_id, 0), engine->block_cache);
  engine->level_sst_ids[0].push_front(sst_id);

  engine->memtable.put("A", "memory-value", 5);
  engine->memtable.put("", "", 5);

  auto it = engine->begin(0);
  ASSERT_TRUE(it.is_valid());
  EXPECT_EQ(it->first, "A");
  EXPECT_EQ(it->second, "memory-value");
  ++it;
  ASSERT_TRUE(it.is_valid());
  EXPECT_EQ(it->first, "Z");
  EXPECT_EQ(it->second, "disk-value");
  ++it;
  EXPECT_TRUE(it.is_end());
}

// 目的：内部事务完成标记既不出现在查询结果中，也不能传给用户的谓词。
// 场景：MemTable 与 SST 都包含标记和普通数据；用户谓词接受所有用户 key。
//       即使最终 HeapIterator 去掉了空值，也不能掩盖此前回调收到空 key 的问题。
// 回归：Engine 在查询入口包装谓词后，所有来源都应拦截空 key。
TEST_F(LSMTest, PredicateDoesNotExposeTransactionMarkersToCallback) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  SSTBuilder builder(256, false);
  builder.add("", "", 3);
  builder.add("Z", "disk-value", 3);
  const size_t sst_id = engine->next_sst_id++;
  engine->ssts[sst_id] = builder.build(
      sst_id, engine->get_sst_path(sst_id, 0), engine->block_cache);
  engine->level_sst_ids[0].push_front(sst_id);
  engine->memtable.put("", "", 5);
  engine->memtable.put("A", "memory-value", 5);

  bool saw_internal_key = false;
  auto range = engine->lsm_iters_monotony_predicate(
      0, [&saw_internal_key](const std::string &key) {
        if (key.empty()) {
          saw_internal_key = true;
        }
        return 0;
      });
  EXPECT_FALSE(saw_internal_key)
      << "Internal transaction marker was passed to the user predicate";
  ASSERT_TRUE(range.has_value());
  expect_mvcc_records(range->first,
                      {{"A", "memory-value", 5}, {"Z", "disk-value", 3}});
  EXPECT_TRUE(range->first == range->second);
}





// 目的：验证查询跳过事务标记后，刷盘仍能取得标记对应的事务 ID。
// 场景：MemTable 含 A 和事务 5 的完成标记，先遍历用户数据，再刷出该表。
// 预期：查询只返回 A；flush_last 仍输出事务 ID 5，说明推进查询迭代器
//       不会删除底层记录。直接构造提交后的状态，不依赖 WAL 的实现。
TEST_F(LSMTest, QuerySkippingTransactionMarkerPreservesFlushMetadata) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  engine->memtable.put("A", "value", 5);
  engine->memtable.put("", "", 5);

  {
    auto it = engine->begin(0);
    ASSERT_TRUE(it.is_valid());
    EXPECT_EQ(it->first, "A");
    EXPECT_EQ(it->second, "value");
    ++it;
    EXPECT_TRUE(it.is_end());
  } // 查询结束，释放 Level_Iterator 持有的 SST 读锁。

  SSTBuilder builder(256, false);
  const size_t sst_id = engine->next_sst_id++;
  auto path = engine->get_sst_path(sst_id, 0);
  std::vector<uint64_t> flushed_ids;
  auto sst = engine->memtable.flush_last(
      builder, path, sst_id, flushed_ids, engine->block_cache);
  ASSERT_NE(sst, nullptr);
  ASSERT_EQ(flushed_ids.size(), 1u);
  EXPECT_EQ(flushed_ids.front(), 5u);
}

// 目的：验证引擎刷盘正确处理空表，并且不会在重复刷盘时登记空 SST。
// 场景：先刷空表，再写 K@5 刷盘，最后再次刷已清空的 MemTable。
// 预期：返回值依次为 0、5、0，仅登记一张有效 SST，数据仍然可读。
TEST_F(LSMTest, EngineFlushEmptyAndNonemptyTables) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  EXPECT_EQ(engine->flush(), 0u);
  EXPECT_TRUE(engine->ssts.empty());
  EXPECT_TRUE(engine->level_sst_ids.empty());

  engine->memtable.put("K", "value", 5);
  EXPECT_EQ(engine->flush(), 5u);
  EXPECT_EQ(engine->memtable.get_total_size(), 0u);
  EXPECT_EQ(engine->flush(), 0u);

  ASSERT_EQ(engine->ssts.size(), 1u);
  const auto level = engine->level_sst_ids.find(0);
  ASSERT_NE(level, engine->level_sst_ids.end());
  ASSERT_EQ(level->second.size(), 1u);
  ASSERT_NE(engine->ssts.at(level->second.front()), nullptr);
  auto result = engine->get("K", 0);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->first, "value");
  EXPECT_EQ(result->second, 5u);
}

// 目的：验证并发刷盘不会重复登记同一张表或留下空 SST。
// 场景：多个线程一起请求刷出唯一一张 MemTable，只有一个线程应生成 SST。
// 预期：一个调用返回 5，其余返回 0；最终仅有一张有效 SST，数据可读。
//       此用例检查并发结果，不保证每次调度都进入加锁前检查的竞争窗口。
TEST_F(LSMTest, ConcurrentFlushRegistersOnlyOneSst) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  engine->memtable.put("K", "value", 5);

  constexpr size_t worker_count = 8;
  std::latch start(1);
  std::vector<uint64_t> results(worker_count, 0);
  std::vector<std::exception_ptr> errors(worker_count);
  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (size_t i = 0; i < worker_count; ++i) {
    workers.emplace_back([&, i] {
      start.wait();
      try {
        results[i] = engine->flush();
      } catch (...) {
        errors[i] = std::current_exception();
      }
    });
  }
  start.count_down();
  for (auto &worker : workers)
    worker.join();

  size_t successful_flushes = 0;
  for (size_t i = 0; i < worker_count; ++i) {
    ASSERT_FALSE(static_cast<bool>(errors[i]));
    EXPECT_TRUE(results[i] == 0 || results[i] == 5);
    successful_flushes += results[i] == 5;
  }
  EXPECT_EQ(successful_flushes, 1u);
  EXPECT_EQ(engine->memtable.get_total_size(), 0u);
  ASSERT_EQ(engine->ssts.size(), 1u);
  const auto level = engine->level_sst_ids.find(0);
  ASSERT_NE(level, engine->level_sst_ids.end());
  ASSERT_EQ(level->second.size(), 1u);
  ASSERT_NE(engine->ssts.at(level->second.front()), nullptr);
  auto result = engine->get("K", 0);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->first, "value");
  EXPECT_EQ(result->second, 5u);
}

// Test mixed operations
TEST_F(LSMTest, MixedOperations) {
  LSM lsm(test_dir);
  std::map<std::string, std::string> reference;

  // Perform mixed operations
  lsm.put("key1", "value1");
  reference["key1"] = "value1";

  lsm.put("key2", "value2");
  reference["key2"] = "value2";

  lsm.remove("key1");
  reference.erase("key1");

  lsm.put("key3", "value3");
  reference["key3"] = "value3";

  // Verify final state
  for (const auto &[key, value] : reference) {
    EXPECT_EQ(lsm.get(key).value(), value);
  }
  EXPECT_FALSE(lsm.get("key1").has_value());
}

TEST_F(LSMTest, MonotonyPredicate) {
  LSM lsm(test_dir);

  // Insert data
  for (int i = 0; i < 100; i++) {
    std::ostringstream oss_key;
    std::ostringstream oss_value;
    oss_key << "key" << std::setw(2) << std::setfill('0') << i;
    oss_value << "value" << std::setw(2) << std::setfill('0') << i;
    std::string key = oss_key.str();
    std::string value = oss_value.str();
    lsm.put(key, value);
    if (i == 50) {
      // 主动刷一次盘
      lsm.flush();
    }
  }

  // Define a predicate function
  auto predicate = [](const std::string &key) -> int {
    // Extract the number from the key
    int key_num = std::stoi(key.substr(3));
    if (key_num < 20) {
      return 1;
    }
    if (key_num > 60) {
      return -1;
    }
    return 0;
  };

  // Call the method under test
  auto result = lsm.lsm_iters_monotony_predicate(0, predicate);

  // Check if the result is not empty
  ASSERT_TRUE(result.has_value());

  // Extract the iterators from the result
  auto [start, end] = result.value();

  // Verify the range of keys returned by the iterators
  std::set<std::string> expected_keys;
  for (int i = 20; i <= 60; i++) {
    std::ostringstream oss;
    oss << "key" << std::setw(2) << std::setfill('0') << i;
    expected_keys.insert(oss.str());
  }

  std::set<std::string> actual_keys;
  for (auto it = start; it != end; ++it) {
    actual_keys.insert(it->first);
  }

  EXPECT_EQ(actual_keys, expected_keys);
}

// 事务由创建线程使用。即使两个线程没有同时操作，另一个线程也不能读取
// 本事务的暂存值；拒绝这次调用后，创建线程仍能正常读取并提交。
TEST_F(LSMTest, TranContextGetRejectsOtherThread) {
  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  tx->put("key", "pending");

  auto foreign_read = std::async(std::launch::async, [tx] {
    return tx->get("key");
  });
  EXPECT_THROW(foreign_read.get(), std::logic_error);

  EXPECT_EQ(tx->get("key"), std::make_optional(std::string("pending")));
  ASSERT_TRUE(tx->commit());
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("pending")));
}

// 外线程的 put 应在立即写入或暂存之前被拒绝；创建线程仍可写另一项并提交。
TEST_F(LSMTest, TranContextPutRejectsOtherThread) {
  LSM db(test_dir);

  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    db.put("existing", "original");
    auto tx = db.begin_tran(level);
    auto foreign_write = std::async(std::launch::async, [tx] {
      tx->put("existing", "foreign");
    });
    EXPECT_THROW(foreign_write.get(), std::logic_error);
    EXPECT_EQ(tx->get("existing"), std::make_optional(std::string("original")));

    const auto owner_key = "owner-" + std::to_string(static_cast<int>(level));
    tx->put(owner_key, "committed");
    ASSERT_TRUE(tx->commit());
    EXPECT_EQ(db.get("existing"), std::make_optional(std::string("original")));
    EXPECT_EQ(db.get(owner_key), std::make_optional(std::string("committed")));
  }
}

// 外线程不能写入或暂存墓碑；创建线程提交后，原值仍应可读。
TEST_F(LSMTest, TranContextRemoveRejectsOtherThread) {
  LSM db(test_dir);
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    db.put("key", "original");
    auto tx = db.begin_tran(level);
    auto foreign_remove = std::async(std::launch::async, [tx] {
      tx->remove("key");
    });
    EXPECT_THROW(foreign_remove.get(), std::logic_error);
    EXPECT_EQ(tx->get("key"), std::make_optional(std::string("original")));
    ASSERT_TRUE(tx->commit());
    EXPECT_EQ(db.get("key"), std::make_optional(std::string("original")));
  }
}

// 外线程尝试提交后，暂存值仍对普通查询不可见；创建线程可以正常提交。
TEST_F(LSMTest, TranContextCommitRejectsOtherThread) {
  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  tx->put("key", "pending");
  auto foreign_commit = std::async(std::launch::async, [tx] {
    return tx->commit();
  });
  EXPECT_THROW(foreign_commit.get(), std::logic_error);
  EXPECT_FALSE(db.get("key").has_value());
  ASSERT_TRUE(tx->commit());
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("pending")));
}

// 外线程尝试回滚后，创建线程应仍能提交原来的暂存值。
TEST_F(LSMTest, TranContextAbortRejectsOtherThread) {
  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  tx->put("key", "pending");
  auto foreign_abort = std::async(std::launch::async, [tx] {
    return tx->abort();
  });
  EXPECT_THROW(foreign_abort.get(), std::logic_error);
  ASSERT_TRUE(tx->commit());
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("pending")));
}

// 读取隔离级别也遵守线程约定；拒绝外线程后，创建线程仍可查询并结束事务。
TEST_F(LSMTest, TranContextGetIsolationLevelRejectsOtherThread) {
  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::READ_COMMITTED);
  auto foreign_level = std::async(std::launch::async, [tx] {
    return tx->get_isolation_level();
  });
  EXPECT_THROW(foreign_level.get(), std::logic_error);
  EXPECT_EQ(tx->get_isolation_level(), IsolationLevel::READ_COMMITTED);
  EXPECT_TRUE(tx->abort());
}

// 同一笔事务的句柄共享 ID。开启第二笔事务后，第一笔的 ID 仍保持不变。
TEST_F(LSMTest, TranContextIdBelongsToTransaction) {
  LSM db(test_dir);
  auto first = db.begin_tran(IsolationLevel::READ_COMMITTED);
  const TranContext &view = *first;
  static_assert(std::is_same_v<decltype(view.get_tranc_id()), uint64_t>);
  const auto id = view.get_tranc_id();
  auto alias = first;
  auto second = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  EXPECT_NE(second->get_tranc_id(), id);
  EXPECT_EQ(alias->get_tranc_id(), id);
  EXPECT_TRUE(second->abort());
  EXPECT_TRUE(first->abort());
}

// 外线程不能通过复制句柄读取事务 ID。拒绝后，创建线程仍能使用原事务。
TEST_F(LSMTest, TranContextGetTrancIdRejectsOtherThread) {
  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::READ_COMMITTED);
  const auto id = tx->get_tranc_id();
  auto foreign_id = std::async(std::launch::async, [tx] {
    return tx->get_tranc_id();
  });
  EXPECT_THROW(foreign_id.get(), std::logic_error);
  EXPECT_EQ(tx->get_tranc_id(), id);
  EXPECT_TRUE(tx->commit());
}

// 外部调用者只能通过工厂取得事务 ID 并登记，不能自己传一个 ID 新建上下文。
TEST_F(LSMTest, TranContextRequiresFactoryToCreateTransaction) {
  using CanConstructDirectly =
      std::is_constructible<TranContext, uint64_t, std::shared_ptr<LSMEngine>,
                            std::shared_ptr<TranManager>, IsolationLevel>;
  EXPECT_FALSE(CanConstructDirectly::value);

  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  EXPECT_EQ(tx->get_isolation_level(), IsolationLevel::REPEATABLE_READ);
  EXPECT_TRUE(tx->abort());
}

// 一个事务只有一份暂存数据和结束状态。同一线程可以复制句柄，共用这份状态。
TEST_F(LSMTest, TranContextDisallowsValueCopiesButAllowsSharedHandles) {
  EXPECT_FALSE(std::is_copy_constructible_v<TranContext>);
  EXPECT_FALSE(std::is_move_constructible_v<TranContext>);
  EXPECT_FALSE(std::is_copy_assignable_v<TranContext>);
  EXPECT_FALSE(std::is_move_assignable_v<TranContext>);

  LSM db(test_dir);
  auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  auto alias = tx;
  alias->put("key", "pending");
  EXPECT_EQ(tx->get("key"), std::make_optional(std::string("pending")));
  ASSERT_TRUE(tx->commit());
  EXPECT_FALSE(alias->abort());
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("pending")));
}

// 目的：新事务应处于未结束状态，并为后续操作保留正确的事务身份和开始记录。
// 场景：分别创建三种隔离级别的上下文；构造本身不执行读写、提交或 WAL 持久化。
TEST_F(LSMTest, TranContextConstructorInitializesTransaction) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = std::make_shared<TranManager>(test_dir);
  uint64_t id = 7;
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto context = make_context(id, engine, manager, level);

    EXPECT_EQ(context.get_tranc_id(), id);
    EXPECT_EQ(TxAccess::engine(context), engine);
    EXPECT_EQ(TxAccess::manager(context).lock(), manager);
    EXPECT_EQ(context.get_isolation_level(), level);
    EXPECT_FALSE(TxAccess::is_committed(context));
    EXPECT_FALSE(TxAccess::is_aborted(context));
    EXPECT_TRUE(TxAccess::pending(context).empty());
    const auto &operations = TxAccess::operations(context);
    ASSERT_EQ(operations.size(), 1u);
    EXPECT_EQ(operations.front().getOperationType(),
              OperationType::OP_CREATE);
    EXPECT_EQ(operations.front().getTrancId(), id);
    ++id;
  }
}

// 目的：上下文保持引擎存活，但不通过强引用延长管理器生命周期，避免双方互持。
// 场景：释放外部引用后，引擎随上下文存活，管理器可以先销毁；不调用提交或回滚。
TEST_F(LSMTest, TranContextConstructorPreservesOwnershipRules) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = std::make_shared<TranManager>(test_dir);
  std::weak_ptr<LSMEngine> engine_observer = engine;
  std::weak_ptr<TranManager> manager_observer = manager;
  {
    auto context = make_context(7, engine, manager, IsolationLevel::REPEATABLE_READ);
    engine.reset();
    manager.reset();
    EXPECT_FALSE(engine_observer.expired());
    EXPECT_TRUE(manager_observer.expired());
    EXPECT_TRUE(TxAccess::manager(context).expired());
  }
  EXPECT_TRUE(engine_observer.expired());
}

// 同一线程在同一库里开启两笔事务，再执行一次普通写。
// 先回滚第一笔，第二笔仍能提交。重开后仅保留第二笔和普通写的结果。
TEST_F(LSMTest, BeginTranAllowsIndependentTransactionsOnSameThread) {
  {
    LSM db(test_dir);
    const auto level = IsolationLevel::REPEATABLE_READ;
    auto first = db.begin_tran(level);
    first->put("first", "pending");
    auto second = db.begin_tran(level);
    ASSERT_EQ(second->get_tranc_id(), first->get_tranc_id() + 1);
    second->put("second", "keep");
    EXPECT_FALSE(second->get("first"));
    EXPECT_FALSE(first->get("second"));

    db.put("direct", "independent");
    ASSERT_TRUE(first->abort());
    EXPECT_EQ(second->get("second"), "keep");
    ASSERT_TRUE(second->commit());

    // 两个旧句柄都还在。中间的普通写只使用了一个独立 ID。
    auto third = db.begin_tran(level);
    EXPECT_EQ(third->get_tranc_id(), second->get_tranc_id() + 2);
    ASSERT_TRUE(third->abort());
  }
  LSM reopened(test_dir);
  EXPECT_FALSE(reopened.get("first"));
  EXPECT_EQ(reopened.get("second"), "keep");
  EXPECT_EQ(reopened.get("direct"), "independent");
}

// 两个新库各自分配第一个 ID。同一线程先提交第二个库的事务，
// 再回滚第一个库的同号事务，两个库的暂存值和结束状态应互不影响。
TEST_F(LSMTest, BeginTranAllowsSameIdInDifferentDatabasesOnSameThread) {
  LSM first_db(test_dir + "/first");
  LSM second_db(test_dir + "/second");
  const auto level = IsolationLevel::READ_COMMITTED;
  auto first = first_db.begin_tran(level);
  auto second = second_db.begin_tran(level);
  ASSERT_EQ(first->get_tranc_id(), second->get_tranc_id());
  first->put("key", "first");
  second->put("key", "second");
  ASSERT_TRUE(second->commit());
  EXPECT_EQ(first->get("key"), "first");
  ASSERT_TRUE(first->abort());
  EXPECT_FALSE(first_db.get("key"));
  EXPECT_EQ(second_db.get("key"), "second");

  auto next = second_db.begin_tran(level);
  EXPECT_EQ(next->get_tranc_id(), 2u);
  EXPECT_TRUE(next->commit());
}

// 同一线程先开 A，再开 B。B 先提交时，管理器必须只移除 B。
// 如果误删了 A，clear 会提前成功，读已提交的查询也会看到 A 的未提交值。
TEST_F(LSMTest, BeginTranFinishingNewerTransactionKeepsOlderWriterActive) {
  LSM db(test_dir);
  db.put("k", "old");
  auto writer = db.begin_tran(IsolationLevel::READ_UNCOMMITTED);
  writer->put("k", "new");
  auto newer = db.begin_tran(IsolationLevel::READ_COMMITTED);
  newer->put("other", "committed");
  ASSERT_TRUE(newer->commit());

  // 此时只有 writer 还活跃。普通读能看到它的写入，读已提交只能看到旧值。
  ASSERT_THROW(db.clear(), std::logic_error);
  EXPECT_EQ(db.get("k"), "new");
  auto reader = db.begin_tran(IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(reader->get("k"), "old");
  EXPECT_EQ(reader->get("other"), "committed");

  ASSERT_TRUE(writer->commit());
  EXPECT_EQ(reader->get("k"), "new");
  ASSERT_THROW(db.clear(), std::logic_error);
  ASSERT_TRUE(reader->abort());
  EXPECT_NO_THROW(db.clear());
}

// 目的：new_tranc 创建具有独立 ID 的上下文，并将它们登记为活跃事务。
// 场景：同一线程依次创建不同隔离级别的事务。通过弱引用验证，管理器在活跃期间
//       持有上下文，结束登记或管理器析构后可正常释放。
//       查询未登记 ID 不消耗事务 ID；活跃事务也不应被误判为已回滚。
TEST_F(LSMTest, NewTransactionRegistersContexts) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = std::make_shared<TranManager>(test_dir);
  manager->set_engine(engine);

  const TranManager &read_only_manager = *manager;
  EXPECT_FALSE(read_only_manager.is_aborted(1));

  auto first = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  ASSERT_NE(first, nullptr);
  EXPECT_FALSE(read_only_manager.is_aborted(first->get_tranc_id()));
  ASSERT_EQ(TxAccess::operations(*first).size(), 1u);
  EXPECT_EQ(TxAccess::operations(*first).front().getTrancId(),
            first->get_tranc_id());
  std::weak_ptr<TranContext> first_observer = first;
  first.reset();
  first = first_observer.lock();
  ASSERT_NE(first, nullptr);
  ASSERT_TRUE(first->abort());

  auto second = manager->new_tranc(IsolationLevel::REPEATABLE_READ);
  ASSERT_NE(second, nullptr);
  EXPECT_NE(first, second);
  EXPECT_EQ(first->get_tranc_id(), 1u);
  EXPECT_EQ(second->get_tranc_id(), 2u);
  EXPECT_FALSE(read_only_manager.is_aborted(second->get_tranc_id()));
  EXPECT_EQ(TxAccess::engine(*first), engine);
  EXPECT_EQ(TxAccess::engine(*second), engine);
  EXPECT_EQ(TxAccess::manager(*first).lock(), manager);
  EXPECT_EQ(TxAccess::manager(*second).lock(), manager);
  EXPECT_EQ(first->get_isolation_level(), IsolationLevel::READ_COMMITTED);
  EXPECT_EQ(second->get_isolation_level(), IsolationLevel::REPEATABLE_READ);
  ASSERT_EQ(TxAccess::operations(*second).size(), 1u);
  EXPECT_EQ(TxAccess::operations(*second).front().getTrancId(),
            second->get_tranc_id());

  std::weak_ptr<TranContext> second_observer = second;
  first.reset();
  second.reset();
  EXPECT_TRUE(first_observer.expired());
  EXPECT_FALSE(second_observer.expired());
  manager.reset();
  EXPECT_TRUE(first_observer.expired());
  EXPECT_TRUE(second_observer.expired());
}

// 隔离级别改名后，按原编号创建事务仍应得到对应的公开枚举值。
TEST_F(LSMTest, BeginTranPreservesIsolationLevelNumbers) {
  LSM db(test_dir);
  const IsolationLevel levels[] = {IsolationLevel::READ_UNCOMMITTED,
                                   IsolationLevel::READ_COMMITTED,
                                   IsolationLevel::REPEATABLE_READ};
  for (int number = 0; number < 3; ++number) {
    SCOPED_TRACE(number);
    auto tx = db.begin_tran(static_cast<IsolationLevel>(number));
    EXPECT_EQ(tx->get_isolation_level(), levels[number]);
    ASSERT_TRUE(tx->abort());
  }
}

// 旧版的隔离级别编号 3 和未知编号都必须被拒绝。
// 失败后创建的第一笔合法事务仍应拿到 ID 1，且没有遗留的活跃事务阻止清库。
TEST_F(LSMTest, BeginTranRejectsUnsupportedLevelsBeforeAllocatingId) {
  LSM db(test_dir);
  for (int raw : {3, -1, 4}) {
    SCOPED_TRACE(raw);
    EXPECT_THROW(db.begin_tran(static_cast<IsolationLevel>(raw)),
                 std::invalid_argument);
  }

  auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  EXPECT_EQ(tx->get_tranc_id(), 1u);
  EXPECT_EQ(tx->get_isolation_level(), IsolationLevel::REPEATABLE_READ);
  ASSERT_TRUE(tx->abort());
  EXPECT_NO_THROW(db.clear());
}

// 目的：缺少引擎时立即报告初始化错误，不返回无法使用的事务句柄。
// 场景：首次创建失败，绑定引擎后重试；失败的调用不应提前分配 ID。
TEST_F(LSMTest, NewTransactionRequiresEngine) {
  auto manager = std::make_shared<TranManager>(test_dir);
  EXPECT_THROW(manager->new_tranc(IsolationLevel::REPEATABLE_READ),
               std::logic_error);

  auto engine = std::make_shared<LSMEngine>(test_dir);
  manager->set_engine(engine);
  auto context = manager->new_tranc(IsolationLevel::REPEATABLE_READ);
  ASSERT_NE(context, nullptr);
  EXPECT_EQ(context->get_tranc_id(), 1u);
  EXPECT_TRUE(context->abort());
}

// 目的：并发创建事务时，ID 不重复，且每个上下文都成功登记。
// 场景：4 个线程各自创建并结束 64 笔事务；每个线程在活跃期间检查管理器持有关系。
TEST_F(LSMTest, NewTransactionConcurrentCreation) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = std::make_shared<TranManager>(test_dir);
  manager->set_engine(engine);

  constexpr size_t worker_count = 4;
  constexpr size_t per_worker = 64;
  std::vector<std::vector<uint64_t>> worker_ids(worker_count);
  std::vector<std::exception_ptr> errors(worker_count);
  std::vector<std::thread> workers;
  std::latch start(1);
  for (size_t worker = 0; worker < worker_count; ++worker) {
    workers.emplace_back([&, worker] {
      start.wait();
      try {
        for (size_t i = 0; i < per_worker; ++i) {
          auto context = manager->new_tranc(IsolationLevel::REPEATABLE_READ);
          ASSERT_NE(context, nullptr);
          worker_ids[worker].push_back(context->get_tranc_id());
          EXPECT_EQ(TxAccess::engine(*context), engine);
          EXPECT_EQ(TxAccess::manager(*context).lock(), manager);

          std::weak_ptr<TranContext> observer = context;
          context.reset();
          context = observer.lock();
          ASSERT_NE(context, nullptr);
          ASSERT_TRUE(context->abort());
          context.reset();
          EXPECT_TRUE(observer.expired());
        }
      } catch (...) {
        errors[worker] = std::current_exception();
      }
    });
  }
  start.count_down();
  for (auto &worker : workers) {
    worker.join();
  }

  for (const auto &error : errors) {
    ASSERT_FALSE(static_cast<bool>(error));
  }
  std::set<uint64_t> ids;
  for (const auto &batch : worker_ids) {
    for (const auto id : batch) {
      EXPECT_TRUE(ids.insert(id).second);
    }
  }
  ASSERT_EQ(ids.size(), worker_count * per_worker);
  EXPECT_EQ(*ids.begin(), 1u);
  EXPECT_EQ(*ids.rbegin(), worker_count * per_worker);
}







// 目的：暂存型事务的 put 不提前修改引擎，重复写同一 key 时保留最后一次值。
// 读已提交和可重复读分别修改已有 key 并新增 key，检查提交前的暂存数据和操作记录。
TEST_F(LSMTest, TranContextPutStagesWritesAndRecordsOperations) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  engine->put("existing", "old", 1);

  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto context = make_context(7, engine, nullptr, level);
    context.put("existing", "first");
    context.put("existing", "last");
    context.put("new", "new-value");

    const auto &pending = TxAccess::pending(context);
    ASSERT_EQ(pending.size(), 2u);
    EXPECT_EQ(pending.at("existing"), "last");
    EXPECT_EQ(pending.at("new"), "new-value");
    EXPECT_EQ(engine->get("existing", 0),
              std::make_optional(std::make_pair(std::string("old"), uint64_t{1})));
    EXPECT_FALSE(engine->get("new", 0).has_value());

    const auto &operations = TxAccess::operations(context);
    ASSERT_EQ(operations.size(), 4u);
    EXPECT_EQ(operations.front().getOperationType(), OperationType::OP_CREATE);
    for (size_t i = 1; i < operations.size(); ++i) {
      EXPECT_EQ(operations[i].getOperationType(), OperationType::OP_PUT);
      EXPECT_EQ(operations[i].getTrancId(), 7u);
    }
    EXPECT_EQ(operations[1].getKey(), "existing");
    EXPECT_EQ(operations[1].getValue(), "first");
    EXPECT_EQ(operations[2].getKey(), "existing");
    EXPECT_EQ(operations[2].getValue(), "last");
    EXPECT_EQ(operations[3].getKey(), "new");
    EXPECT_EQ(operations[3].getValue(), "new-value");
  }
}

// 目的：读未提交的 put 立即写入引擎，使用本事务 ID，并保留更老版本。
// 场景：k@3 原值 old，事务 7 连续两次修改 k；读上限 3 仍应读到 old，
//       最新查询读到事务 7 的最后一次修改。此测试不调用待实现的 abort。
TEST_F(LSMTest, TranContextPutReadUncommittedWritesOwnVersion) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  // RU put 已接入预写日志：提供真实管理器，并在新测试目录初始化 WAL。
  manager->init_new_wal();
  engine->put("k", "old", 3);
  auto context = make_context(7, engine, manager, IsolationLevel::READ_UNCOMMITTED);

  context.put("k", "first");
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(std::string("first"), uint64_t{7})));
  context.put("k", "last");
  context.put("new", "created");
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(std::string("last"), uint64_t{7})));
  EXPECT_EQ(engine->get("k", 3),
            std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
  EXPECT_EQ(engine->get("new", 0),
            std::make_optional(std::make_pair(std::string("created"), uint64_t{7})));
  EXPECT_FALSE(engine->get("new", 3).has_value());
  EXPECT_TRUE(TxAccess::pending(context).empty());
  const auto &operations = TxAccess::operations(context);
  ASSERT_EQ(operations.size(), 4u);
  EXPECT_EQ(operations.back().getOperationType(), OperationType::OP_PUT);
  EXPECT_EQ(operations.back().getTrancId(), 7u);
}

// 目的：事务结束后拒绝继续 put，且不追加操作记录、不修改暂存表或引擎。
// 场景：通过测试辅助类模拟已结束状态，单独检查 put 能否在追加操作记录前拒绝写入。
TEST_F(LSMTest, TranContextPutRejectsFinishedTransactions) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (auto state :
         {TransactionState::ABORTED, TransactionState::OP_COMMITTED}) {
      SCOPED_TRACE(static_cast<int>(level));
      SCOPED_TRACE(static_cast<int>(state));
      auto context = make_context(7, engine, nullptr, level);
      TxAccess::mark_finished(context, state);

      EXPECT_THROW(context.put("blocked", "value"), std::logic_error);
      EXPECT_EQ(TxAccess::operations(context).size(), 1u);
      EXPECT_TRUE(TxAccess::pending(context).empty());
      EXPECT_FALSE(engine->get("blocked", 0).has_value());
    }
  }
}

// 目的：三个级别的 put 都在追加记录、改变暂存表、WAL 或引擎数据之前拒绝空参数。
// 已有合法修改不能被错误调用清掉；拒绝之后仍可继续合法写入并正常提交。
TEST_F(LSMTest, TranContextPutRejectsEmptyArgumentsWithoutSideEffects) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  manager->write_tranc_id_file();
  manager->init_new_wal();
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  base->put("existing", "old");
  ASSERT_TRUE(base->commit());
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };

  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto context = manager->new_tranc(level);
    const auto key = "kept-" + std::to_string(context->get_tranc_id());
    const auto later = "later-" + std::to_string(context->get_tranc_id());
    context->put(key, "first");
    const auto operations_before = TxAccess::operations(*context);
    const auto pending_before = TxAccess::pending(*context);
    const auto wal_before = read_wal();
    const auto size_before = engine->memtable.get_total_size();
    const auto value_before = engine->get(key, 0);
    const auto existing_before = engine->get("existing", 0);
    const std::vector<std::pair<std::string, std::string>> invalid_inputs{
        {"", "value"}, {"existing", ""}, {key, ""}, {"", ""}};

    for (const auto &[bad_key, bad_value] : invalid_inputs) {
      SCOPED_TRACE(bad_key);
      EXPECT_THROW(context->put(bad_key, bad_value), std::invalid_argument);
      EXPECT_EQ(TxAccess::operations(*context), operations_before);
      EXPECT_EQ(TxAccess::pending(*context), pending_before);
      EXPECT_EQ(read_wal(), wal_before);
      EXPECT_EQ(engine->memtable.get_total_size(), size_before);
      EXPECT_EQ(engine->get(key, 0), value_before);
      EXPECT_EQ(engine->get("existing", 0), existing_before);
      EXPECT_EQ(context->get(key), std::make_optional(std::string("first")));
      EXPECT_FALSE(TxAccess::is_committed(*context));
      EXPECT_FALSE(TxAccess::is_aborted(*context));
    }

    context->put(key, "last");
    context->put(later, "accepted");
    ASSERT_TRUE(context->commit());
    EXPECT_EQ(engine->get(key, 0),
              std::make_optional(std::make_pair(std::string("last"),
                                               context->get_tranc_id())));
    EXPECT_EQ(engine->get(later, 0),
              std::make_optional(std::make_pair(std::string("accepted"),
                                               context->get_tranc_id())));
  }
}

// 目的：事务已提交或取消时，先报告“事务已结束”，不能改成空参数错误。
// invalid_argument 继承自 logic_error，所以这里分别捕获，避免 EXPECT_THROW(logic_error)
// 把错误的检查顺序也当作通过；同时确认记录、暂存值、WAL 和引擎内容均保持不变。
TEST_F(LSMTest, TranContextPutFinishedStatePrecedesArgumentValidation) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  manager->write_tranc_id_file();
  manager->init_new_wal();
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };

  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (bool committed : {false, true}) {
      SCOPED_TRACE(static_cast<int>(level));
      SCOPED_TRACE(committed);
      auto context = manager->new_tranc(level);
      const auto key = "ended-" + std::to_string(context->get_tranc_id());
      context->put(key, "value");
      if (committed)
        ASSERT_TRUE(context->commit());
      else
        ASSERT_TRUE(context->abort());
      const auto operations_before = TxAccess::operations(*context);
      const auto pending_before = TxAccess::pending(*context);
      const auto wal_before = read_wal();
      const auto size_before = engine->memtable.get_total_size();
      const auto value_before = engine->get(key, 0);
      const std::vector<std::pair<std::string, std::string>> invalid_inputs{
          {"", "value"}, {key, ""}};

      for (const auto &[bad_key, bad_value] : invalid_inputs) {
        try {
          context->put(bad_key, bad_value);
          ADD_FAILURE() << "Ended transaction accepted put";
        } catch (const std::invalid_argument &) {
          ADD_FAILURE() << "Argument validation ran before finished-state check";
        } catch (const std::logic_error &) {
          // 预期：先拒绝使用已结束的事务。
        }
        EXPECT_EQ(TxAccess::operations(*context), operations_before);
        EXPECT_EQ(TxAccess::pending(*context), pending_before);
        EXPECT_EQ(read_wal(), wal_before);
        EXPECT_EQ(engine->memtable.get_total_size(), size_before);
        EXPECT_EQ(engine->get(key, 0), value_before);
      }
    }
  }
}

// 目的：本事务自己的修改优先于旧读缓存，暂存墓碑应返回“不存在”。
// 场景：先读取引擎旧值，再暂存新值、通过 remove 删除、重写值，依次观察 get 的结果。
TEST_F(LSMTest, TranContextGetOwnWritesOverrideReadCache) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  engine->put("k", "old", 3);
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto context = make_context(10, engine, nullptr, level);
    EXPECT_EQ(context.get("k"), std::make_optional(std::string("old")));
    context.put("k", "own");
    EXPECT_EQ(context.get("k"), std::make_optional(std::string("own")));
    context.remove("k");
    EXPECT_FALSE(context.get("k").has_value());
    context.put("k", "rewritten");
    EXPECT_EQ(context.get("k"), std::make_optional(std::string("rewritten")));
    EXPECT_EQ(engine->get("k", 0),
              std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
  }
}

// 目的：已缓存的结果保持稳定，每个事务各自维护读缓存。
// 场景：事务 10 先读到 k@3，之后引擎出现同样满足 <=10 的 k@7；
//       旧事务仍读 k@3，新事务 11 首次读取则选 k@7。
TEST_F(LSMTest, TranContextGetReadCacheBelongsToEachTransaction) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  constexpr auto level = IsolationLevel::REPEATABLE_READ;
  const std::string key = "k";
  engine->put(key, "old", 3);
  auto first = make_context(10, engine, nullptr, level);
  EXPECT_EQ(first.get(key), std::make_optional(std::string("old")));
  engine->put(key, "new", 7);
  EXPECT_EQ(first.get(key), std::make_optional(std::string("old")));
  auto second = make_context(11, engine, nullptr, level);
  EXPECT_EQ(second.get(key), std::make_optional(std::string("new")));
}

// 目的：首次未命中和首次读到墓碑，都应缓存为 nullopt。
// 场景：事务 10 查询无记录/已删除的 key 后，版本 8 的新值进入引擎；
//       原事务保持“不存在”，新事务可以读到新值，避免只缓存有值的查询。
TEST_F(LSMTest, TranContextGetReadCachePreservesMissingResults) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  constexpr auto level = IsolationLevel::REPEATABLE_READ;
  const std::string missing = "missing";
  const std::string deleted = "deleted";
  engine->put(deleted, "old", 3);
  engine->remove(deleted, 7);
  auto first = make_context(10, engine, nullptr, level);
  EXPECT_FALSE(first.get(missing).has_value());
  EXPECT_FALSE(first.get(deleted).has_value());
  engine->put(missing, "created", 8);
  engine->put(deleted, "restored", 8);
  EXPECT_FALSE(first.get(missing).has_value());
  EXPECT_FALSE(first.get(deleted).has_value());
  auto second = make_context(11, engine, nullptr, level);
  EXPECT_EQ(second.get(missing), std::make_optional(std::string("created")));
  EXPECT_EQ(second.get(deleted), std::make_optional(std::string("restored")));
}

// 目的：不缓存查询的分支，每次都能看到引擎当前版本，不固定使用事务开始 ID。
// 场景：事务 5 查询后，引擎出现版本 7 的更新和新增记录；再次查询看到新值。
//       这里只验证刷新行为，不验证混合隔离级别下尚未完成的提交状态过滤。
TEST_F(LSMTest, TranContextGetRefreshesCurrentVersions) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED}) {
    const auto suffix = std::to_string(static_cast<int>(level));
    const auto key = "k" + suffix;
    const auto missing = "missing" + suffix;
    SCOPED_TRACE(suffix);
    engine->put(key, "old", 3);
    auto context = make_context(5, engine, nullptr, level);
    EXPECT_EQ(context.get(key), std::make_optional(std::string("old")));
    EXPECT_FALSE(context.get(missing).has_value());
    engine->put(key, "new", 7);
    engine->put(missing, "created", 7);
    EXPECT_EQ(context.get(key), std::make_optional(std::string("new")));
    EXPECT_EQ(context.get(missing), std::make_optional(std::string("created")));
    engine->remove(key, 8);
    EXPECT_FALSE(context.get(key).has_value());
  }
}

// 目的：首次读取按版本上限选择候选，能跨内存和 SST 获取正确的历史值。
// 场景：k@3、k@7 已刷盘，k@12 在内存；事务 10、4、2 首次查询应分别得到
//       版本 7、版本 3 和“不存在”，不能直接读取不受限的最新版本 12。
TEST_F(LSMTest, TranContextGetFirstReadRespectsVersionBound) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  engine->put("k", "v3", 3);
  engine->flush();
  engine->put("k", "v7", 7);
  engine->flush();
  engine->put("k", "v12", 12);
  constexpr auto level = IsolationLevel::REPEATABLE_READ;
  auto at10 = make_context(10, engine, nullptr, level);
  auto at4 = make_context(4, engine, nullptr, level);
  auto at2 = make_context(2, engine, nullptr, level);
  EXPECT_EQ(at10.get("k"), std::make_optional(std::string("v7")));
  EXPECT_EQ(at4.get("k"), std::make_optional(std::string("v3")));
  EXPECT_FALSE(at2.get("k").has_value());
}

// 目的：结束后的事务不能继续 get，即使自己的暂存表里有命中项也不能绕过检查。
// 场景：先 put，再通过测试辅助类模拟事务结束，保留暂存值以检查 get 的判断顺序。
TEST_F(LSMTest, TranContextGetRejectsFinishedTransactions) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  // 前置 put 包含 RU 分支，需要有效管理器和 WAL，才能执行到 get 的结束检查。
  auto manager = bind_test_manager(engine);
  manager->init_new_wal();
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (auto state :
         {TransactionState::ABORTED, TransactionState::OP_COMMITTED}) {
      SCOPED_TRACE(static_cast<int>(level));
      SCOPED_TRACE(static_cast<int>(state));
      auto context = make_context(7, engine, manager, level);
      context.put("k", "own");
      TxAccess::mark_finished(context, state);
      EXPECT_THROW(context.get("k"), std::logic_error);
    }
  }
}

// 目的：结束登记区分提交与回滚，重复登记回滚不会影响其他事务。
// 场景：5 取消、6 提交、7 未登记；再次取消 5 后，只有 5 属于回滚名单。
TEST_F(LSMTest, TransactionEndRegistrationTracksOnlyAbortedIds) {
  TranManager manager(test_dir);
  EXPECT_FALSE(manager.is_aborted(5));
  EXPECT_FALSE(manager.is_aborted(6));

  manager.add_ready_to_flush_tranc_id(5, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(6, TransactionState::OP_COMMITTED);
  EXPECT_TRUE(manager.is_aborted(5));
  EXPECT_FALSE(manager.is_aborted(6));
  EXPECT_FALSE(manager.is_aborted(7));

  manager.add_ready_to_flush_tranc_id(5, TransactionState::ABORTED);
  EXPECT_TRUE(manager.is_aborted(5));
  EXPECT_FALSE(manager.is_aborted(6));
  EXPECT_FALSE(manager.is_aborted(7));
}


// 目的：多个线程登记结束状态，同时查询回滚名单，不能丢登记或误判提交事务。
// 场景：4 个线程各登记 64 个不同 ID，奇数取消、偶数提交；每次登记后立即查询，
//       全部线程结束后再逐一核对。并发用例之外，仍需检查所有集合访问均持锁。
TEST_F(LSMTest, TransactionEndRegistrationSupportsConcurrentQueries) {
  TranManager manager(test_dir);
  constexpr size_t worker_count = 4;
  constexpr size_t per_worker = 64;
  std::vector<std::exception_ptr> errors(worker_count);
  std::vector<int> queries_correct(worker_count, 1);
  std::vector<std::thread> workers;
  std::latch start(1);

  for (size_t worker = 0; worker < worker_count; ++worker) {
    workers.emplace_back([&, worker] {
      start.wait();
      try {
        for (size_t offset = 0; offset < per_worker; ++offset) {
          const uint64_t id = worker * per_worker + offset + 1;
          const bool aborted = (id % 2 != 0);
          manager.add_ready_to_flush_tranc_id(
              id, aborted ? TransactionState::ABORTED
                          : TransactionState::OP_COMMITTED);
          if (manager.is_aborted(id) != aborted || manager.is_aborted(0)) {
            queries_correct[worker] = 0;
          }
        }
      } catch (...) {
        errors[worker] = std::current_exception();
      }
    });
  }
  start.count_down();
  for (auto &worker : workers) {
    worker.join();
  }

  for (size_t worker = 0; worker < worker_count; ++worker) {
    ASSERT_FALSE(static_cast<bool>(errors[worker])) << worker;
    EXPECT_EQ(queries_correct[worker], 1) << worker;
  }
  for (uint64_t id = 1; id <= worker_count * per_worker; ++id) {
    EXPECT_EQ(manager.is_aborted(id), id % 2 != 0) << id;
  }
}


// 目的：结束登记释放管理器对已结束上下文的持有，仍活跃的事务继续被保留。
// 场景：工厂创建提交、回滚和未结束的三个事务。外部句柄还在时上下文仍有效；
//       外部句柄释放后，已结束的上下文应销毁，未结束的上下文仍由管理器持有。
TEST_F(LSMTest, TransactionEndRegistrationReleasesOnlyFinishedContexts) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  auto committed = manager->new_tranc(IsolationLevel::REPEATABLE_READ);
  TransactionTestThread aborted_owner, active_owner;
  auto open = [&] { return manager->new_tranc(IsolationLevel::REPEATABLE_READ); };
  auto aborted = aborted_owner.run(open);
  auto active = active_owner.run(open);
  const auto committed_id = committed->get_tranc_id();
  const auto aborted_id =
      aborted_owner.run([&] { return aborted->get_tranc_id(); });
  std::weak_ptr<TranContext> committed_observer = committed;
  std::weak_ptr<TranContext> aborted_observer = aborted;
  std::weak_ptr<TranContext> active_observer = active;

  aborted.reset();
  active.reset();
  ASSERT_FALSE(aborted_observer.expired());
  ASSERT_FALSE(active_observer.expired());

  manager->add_ready_to_flush_tranc_id(committed_id,
                                      TransactionState::OP_COMMITTED);
  EXPECT_FALSE(committed_observer.expired());
  committed.reset();
  EXPECT_TRUE(committed_observer.expired());
  EXPECT_FALSE(manager->is_aborted(committed_id));

  aborted_owner.run([&] {
    manager->add_ready_to_flush_tranc_id(aborted_id, TransactionState::ABORTED);
  });
  EXPECT_TRUE(aborted_observer.expired());
  EXPECT_TRUE(manager->is_aborted(aborted_id));
  EXPECT_FALSE(active_observer.expired());
  active_owner.run([&] {
    auto remaining = active_observer.lock();
    ASSERT_NE(remaining, nullptr);
    EXPECT_TRUE(remaining->abort());
  });
}

// commit 测试单独管理容量配置；测试结束后恢复，避免影响其他用例。
class TranCommitTest : public LSMTest {
protected:
  void SetUp() override {
    LSMTest::SetUp();
    config = &const_cast<TomlConfig &>(TomlConfig::getInstance());
    saved_per_limit = config->getLsmPerMemSizeLimit();
    saved_total_limit = config->getLsmTolMemSizeLimit();
    config->modify_lsm_per_mem_size_limit(1024 * 1024);
    config->modify_lsm_tol_mem_size_limit(4 * 1024 * 1024);
    engine = std::make_shared<LSMEngine>(test_dir);
    manager = std::make_shared<TranManager>(test_dir);
    manager->set_engine(engine);
    engine->set_tran_manager(manager);
    // commit 现在必须先写 WAL。夹具每次使用新目录，显式接通日志依赖；
    // 不经过尚未实现的 LSM 启动恢复，也不改变原来的提交断言。
    manager->init_new_wal();
  }

  void TearDown() override {
    manager.reset();
    engine.reset();
    config->modify_lsm_per_mem_size_limit(saved_per_limit);
    config->modify_lsm_tol_mem_size_limit(saved_total_limit);
    LSMTest::TearDown();
  }

  TomlConfig *config = nullptr;
  long long saved_per_limit = 0;
  long long saved_total_limit = 0;
  std::shared_ptr<LSMEngine> engine;
  std::shared_ptr<TranManager> manager;
};

// 目的：停止 WAL 后清空活跃表、冻结表和 SST 索引，并删除旧普通文件。
// VLog 仅验证沿用的重新打开行为，不测试尚未实现的值分离读写；所有事务先正常结束。
TEST_F(TranCommitTest, EngineClearRemovesStoredDataAndReopensVlog) {
  auto disk = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  disk->put("disk", "old");
  ASSERT_TRUE(disk->commit());
  engine->flush();
  auto frozen = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  frozen->put("frozen", "old");
  ASSERT_TRUE(frozen->commit());
  engine->memtable.frozen_cur_table();
  auto current = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  current->put("current", "old");
  ASSERT_TRUE(current->commit());
  ASSERT_GT(engine->memtable.get_cur_size(), 0u);
  ASSERT_GT(engine->memtable.get_frozen_size(), 0u);
  ASSERT_FALSE(engine->ssts.empty());
  ASSERT_FALSE(engine->level_sst_ids.empty());
  ASSERT_TRUE(engine->vlog_);
  const auto dir = std::filesystem::path(test_dir);
  FileObj::create_and_write((dir / "old-extra.bin").string(), {1, 2, 3});
  manager->stop_wal();
  std::vector<std::filesystem::path> old_files;
  for (const auto &entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().filename() != "vlog.data")
      old_files.push_back(entry.path());
  }

  ASSERT_NO_THROW(engine->clear());
  EXPECT_EQ(engine->memtable.get_cur_size(), 0u);
  EXPECT_EQ(engine->memtable.get_frozen_size(), 0u);
  EXPECT_EQ(engine->memtable.get_total_size(), 0u);
  EXPECT_TRUE(engine->ssts.empty());
  EXPECT_TRUE(engine->level_sst_ids.empty());
  for (const auto &path : old_files)
    EXPECT_FALSE(std::filesystem::exists(path)) << path.string();
  for (const char *key : {"disk", "frozen", "current"})
    EXPECT_FALSE(engine->get(key, 0).has_value());
  ASSERT_TRUE(engine->vlog_);
  ASSERT_TRUE(std::filesystem::is_regular_file(dir / "vlog.data"));
  auto reopened_vlog_file = FileObj::open((dir / "vlog.data").string(), false);
  EXPECT_EQ(reopened_vlog_file.size(), 0u);
}

#ifndef _WIN32
// 目的：目录可读取／遍历但不可写时，删除普通文件会真实失败，并向调用者抛出原异常。
// 原文件仍可读写，旧实现即使吞掉删除异常，也能重新打开 VLog，因此本测试能区分两者。
// 失败前的内存清理不要求自动撤销；权限在夹具析构管理器之前恢复，避免干扰收尾保存。
TEST_F(TranCommitTest, EngineClearReportsFileDeletionFailure) {
  if (::geteuid() == 0)
    GTEST_SKIP() << "root may bypass directory write permissions";
  manager->stop_wal();
  const auto dir = std::filesystem::path(test_dir);
  const auto kept = dir / "must-stay.bin";
  const std::vector<uint8_t> bytes{11, 22, 33};
  FileObj::create_and_write(kept.string(), bytes);
  struct RestorePermissions {
    std::filesystem::path path;
    std::filesystem::perms permissions;
    ~RestorePermissions() {
      std::error_code ignored;
      std::filesystem::permissions(path, permissions,
                                   std::filesystem::perm_options::replace, ignored);
    }
  } restore{dir, std::filesystem::status(dir).permissions()};
  std::filesystem::permissions(
      dir, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec,
      std::filesystem::perm_options::replace);
  ASSERT_NO_THROW((void)FileObj::open((dir / "vlog.data").string(), false));

  EXPECT_THROW(engine->clear(), std::filesystem::filesystem_error);
  EXPECT_TRUE(std::filesystem::exists(kept));
  auto file = FileObj::open(kept.string(), false);
  EXPECT_EQ(file.read_to_slice(0, file.size()), bytes);
}
#endif

// 点查回滚测试显式绑定组件，直接验证 Engine 层；LSM 启动恢复由独立用例验证。
class EngineGetRollbackTest : public TranCommitTest {};











// 删除测试复用组件绑定与容量配置，分别检查暂存删除和立即删除。
class TranRemoveTest : public TranCommitTest {};

// 目的：三个隔离级别都在追加 DELETE、修改暂存表、WAL 或引擎数据之前拒绝空 key。
// 错误调用保留此前合法修改，事务仍可继续删除合法 key 并提交其他修改。
TEST_F(TranRemoveTest, RejectsEmptyKeyWithoutSideEffectsAndCanContinue) {
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto context = manager->new_tranc(level);
    const auto suffix = std::to_string(context->get_tranc_id());
    const auto kept = "kept-" + suffix;
    const auto removed = "removed-" + suffix;
    context->put(kept, "value");
    context->put(removed, "value");
    const auto operations_before = TxAccess::operations(*context);
    const auto pending_before = TxAccess::pending(*context);
    const auto wal_before = read_wal();
    const auto size_before = engine->memtable.get_total_size();
    const auto kept_before = engine->get(kept, 0);
    const auto removed_before = engine->get(removed, 0);

    EXPECT_THROW(context->remove(""), std::invalid_argument);
    EXPECT_EQ(TxAccess::operations(*context), operations_before);
    EXPECT_EQ(TxAccess::pending(*context), pending_before);
    EXPECT_EQ(read_wal(), wal_before);
    EXPECT_EQ(engine->memtable.get_total_size(), size_before);
    EXPECT_EQ(engine->get(kept, 0), kept_before);
    EXPECT_EQ(engine->get(removed, 0), removed_before);
    EXPECT_FALSE(TxAccess::is_committed(*context));
    EXPECT_FALSE(TxAccess::is_aborted(*context));
    EXPECT_EQ(context->get(kept), std::make_optional(std::string("value")));

    context->remove(removed);
    ASSERT_TRUE(context->commit());
    EXPECT_EQ(engine->get(kept, 0),
              std::make_optional(std::make_pair(std::string("value"),
                                               context->get_tranc_id())));
    EXPECT_FALSE(engine->get(removed, 0).has_value());
  }
}

// 目的：事务已提交或取消时，remove("") 应先报告事务已结束，而不是参数错误。
// invalid_argument 继承 logic_error，分别捕获才能验证优先级；错误调用不得改变记录或数据。
TEST_F(TranRemoveTest, FinishedStatePrecedesEmptyKeyValidation) {
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (bool committed : {false, true}) {
      SCOPED_TRACE(static_cast<int>(level));
      SCOPED_TRACE(committed);
      auto context = manager->new_tranc(level);
      const auto key = "ended-" + std::to_string(context->get_tranc_id());
      context->put(key, "value");
      if (committed) {
        ASSERT_TRUE(context->commit());
      } else {
        ASSERT_TRUE(context->abort());
      }
      const auto operations_before = TxAccess::operations(*context);
      const auto pending_before = TxAccess::pending(*context);
      const auto wal_before = read_wal();
      const auto size_before = engine->memtable.get_total_size();
      const auto value_before = engine->get(key, 0);

      try {
        context->remove("");
        ADD_FAILURE() << "Ended transaction accepted remove";
      } catch (const std::invalid_argument &) {
        ADD_FAILURE() << "Empty-key validation ran before finished-state check";
      } catch (const std::logic_error &) {
        // 预期：先拒绝使用已结束的事务。
      }
      EXPECT_EQ(TxAccess::operations(*context), operations_before);
      EXPECT_EQ(TxAccess::pending(*context), pending_before);
      EXPECT_EQ(read_wal(), wal_before);
      EXPECT_EQ(engine->memtable.get_total_size(), size_before);
      EXPECT_EQ(engine->get(key, 0), value_before);
    }
  }
}

// 目的：暂存删除要保留墓碑，覆盖本事务先前的写入和读缓存；提交前不影响引擎。
// 场景：读已提交和可重复读分别删除已有 key、重复删除和删除不存在的 key，
//       检查 DELETE 记录，并在提交后核对墓碑的真实版本号。
TEST_F(TranRemoveTest, StagesTombstonesUntilCommit) {
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    const uint64_t id = 10 + static_cast<int>(level);
    const auto existing = "existing-" + std::to_string(id);
    const auto missing = "missing-" + std::to_string(id);
    engine->put(existing, "old", 3);
    auto context = make_context(id, engine, manager, level);
    EXPECT_EQ(context.get(existing), std::make_optional(std::string("old")));
    context.put(existing, "pending");
    context.remove(existing);
    context.remove(existing);
    context.remove(missing);

    EXPECT_FALSE(context.get(existing));
    EXPECT_FALSE(context.get(missing));
    const auto &pending = TxAccess::pending(context);
    ASSERT_EQ(pending.size(), 2u);
    EXPECT_EQ(pending.at(existing), "");
    EXPECT_EQ(pending.at(missing), "");
    EXPECT_EQ(engine->get(existing, 0),
              std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
    EXPECT_FALSE(engine->memtable.get_record(missing, 0));
    const auto &operations = TxAccess::operations(context);
    ASSERT_EQ(operations.size(), 5u);
    for (size_t i = 2; i < operations.size(); ++i) {
      EXPECT_EQ(operations[i].getOperationType(), OperationType::OP_DELETE);
      EXPECT_EQ(operations[i].getTrancId(), id);
      EXPECT_EQ(operations[i].getKey(), i == 4 ? missing : existing);
    }

    ASSERT_TRUE(context.commit());
    for (const auto &key : {existing, missing}) {
      EXPECT_FALSE(engine->get(key, 0));
      EXPECT_EQ(engine->memtable.get_record(key, 0),
                std::make_optional(std::make_pair(std::string(""), id)));
    }
    EXPECT_EQ(engine->get(existing, 3),
              std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
  }
}

// 目的：读未提交的 remove 立即写入本事务版本的墓碑，而不是物理删除历史记录。
// 场景：k@3=old，事务 5 删除两次；最新查询不存在，读上限 3 仍能读到 old。
//       删除不存在的 key 也记录删除意图，并且不使用暂存表。
TEST_F(TranRemoveTest, ReadUncommittedDeletesImmediatelyAndKeepsHistory) {
  engine->put("k", "old", 3);
  auto context = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  context.remove("k");
  context.remove("k");
  context.remove("missing");

  EXPECT_TRUE(TxAccess::pending(context).empty());
  for (const auto &key : {"k", "missing"}) {
    EXPECT_FALSE(context.get(key));
    EXPECT_FALSE(engine->get(key, 0));
    EXPECT_EQ(engine->memtable.get_record(key, 0),
              std::make_optional(std::make_pair(std::string(""), uint64_t{5})));
  }
  EXPECT_EQ(engine->get("k", 3),
            std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
  EXPECT_FALSE(engine->memtable.get_record("missing", 3));
  const auto &operations = TxAccess::operations(context);
  ASSERT_EQ(operations.size(), 4u);
  for (size_t i = 1; i < operations.size(); ++i) {
    EXPECT_EQ(operations[i].getOperationType(), OperationType::OP_DELETE);
    EXPECT_EQ(operations[i].getTrancId(), 5u);
    EXPECT_EQ(operations[i].getKey(), i == 3 ? "missing" : "k");
  }
}

// 目的：同一事务交替 put/remove 时，查询及提交结果取决于最后一次操作。
// 场景：三种隔离级别分别执行 put→remove→put 和 remove→put→remove，
//       前者最终保留新值，后者最终保留删除墓碑。
TEST_F(TranRemoveTest, LastOperationWinsWhenMixedWithPut) {
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    const uint64_t id = 10 + static_cast<int>(level);
    const auto kept = "kept-" + std::to_string(id);
    const auto removed = "removed-" + std::to_string(id);
    engine->put(kept, "old", 3);
    engine->put(removed, "old", 3);
    auto context = make_context(id, engine, manager, level);
    context.put(kept, "first");
    context.remove(kept);
    EXPECT_FALSE(context.get(kept));
    context.put(kept, "last");
    EXPECT_EQ(context.get(kept), std::make_optional(std::string("last")));

    context.remove(removed);
    context.put(removed, "temporary");
    EXPECT_EQ(context.get(removed), std::make_optional(std::string("temporary")));
    context.remove(removed);
    EXPECT_FALSE(context.get(removed));

    ASSERT_TRUE(context.commit());
    EXPECT_EQ(engine->get(kept, 0),
              std::make_optional(std::make_pair(std::string("last"), id)));
    EXPECT_FALSE(engine->get(removed, 0));
    EXPECT_EQ(engine->memtable.get_record(removed, 0),
              std::make_optional(std::make_pair(std::string(""), id)));
  }
}

// 目的：事务已提交或已取消后，remove 必须在产生任何副作用之前报错。
// 场景：三种隔离级别实际执行 commit/abort，再尝试删除已有和不存在的 key；
//       引擎记录、内存大小、操作记录数量及暂存内容都应保持不变。
TEST_F(TranRemoveTest, RejectsFinishedTransactionsWithoutSideEffects) {
  uint64_t id = 10;
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (bool committed : {false, true}) {
      SCOPED_TRACE(static_cast<int>(level));
      SCOPED_TRACE(committed);
      const auto existing = "existing-" + std::to_string(id);
      const auto missing = "missing-" + std::to_string(id);
      engine->put(existing, "old", 3);
      auto context = make_context(id++, engine, manager, level);
      if (committed) {
        ASSERT_TRUE(context.commit());
      } else {
        ASSERT_TRUE(context.abort());
      }
      const auto operation_count = TxAccess::operations(context).size();
      const auto pending = TxAccess::pending(context);
      const auto bytes = engine->memtable.get_total_size();

      EXPECT_THROW(context.remove(existing), std::logic_error);
      EXPECT_THROW(context.remove(missing), std::logic_error);
      EXPECT_EQ(TxAccess::operations(context).size(), operation_count);
      EXPECT_EQ(TxAccess::pending(context), pending);
      EXPECT_EQ(engine->memtable.get_total_size(), bytes);
      EXPECT_EQ(engine->get(existing, 0),
                std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
      EXPECT_FALSE(engine->memtable.get_record(missing, 0));
      EXPECT_EQ(TxAccess::is_committed(context), committed);
      EXPECT_EQ(TxAccess::is_aborted(context), !committed);
    }
  }
}

// 复用事务测试的引擎、管理器绑定和容量恢复，避免测试依赖尚未完成的 LSM 入口。
class TranAbortTest : public TranCommitTest {};





// 目的：无法登记回滚时必须报错，不能提前结束事务或丢弃仍在暂存的修改。
// 场景：事务暂存了写入，但管理器已销毁；abort 抛异常，状态和暂存内容保持原样。
TEST_F(TranAbortTest, ExpiredManagerPreservesUnfinishedContext) {
  auto context = make_context(5, engine, manager, IsolationLevel::REPEATABLE_READ);
  context.put("k", "pending");
  const auto pending = TxAccess::pending(context);
  const auto operation_count = TxAccess::operations(context).size();
  manager.reset();
  ASSERT_TRUE(TxAccess::manager(context).expired());

  EXPECT_THROW(context.abort(), std::logic_error);
  EXPECT_FALSE(TxAccess::is_aborted(context));
  EXPECT_FALSE(TxAccess::is_committed(context));
  EXPECT_EQ(TxAccess::pending(context), pending);
  EXPECT_EQ(TxAccess::operations(context).size(), operation_count);
  EXPECT_EQ(context.get("k"), std::make_optional(std::string("pending")));
  // 公开查询不能绕过已经失效的管理器；底层检查确认暂存值没有写入。
  EXPECT_THROW(engine->get("k", 0), std::runtime_error);
  EXPECT_FALSE(engine->memtable.get_record("k", 0));
}







// 目的：已提交的事务不能再被改成已取消，也不能撤销已经提交的数据。
// 场景：读未提交事务新增 k 并 commit，随后误调用 abort，应返回 false 且无副作用。
TEST_F(TranAbortTest, CannotAbortAnAlreadyCommittedTransaction) {
  auto context = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  context.put("k", "committed");
  ASSERT_TRUE(context.commit());
  EXPECT_FALSE(context.abort());
  EXPECT_TRUE(TxAccess::is_committed(context));
  EXPECT_FALSE(TxAccess::is_aborted(context));
  EXPECT_FALSE(manager->is_aborted(context.get_tranc_id()));
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(std::string("committed"), uint64_t{5})));
}









// 事务读取验收：管理器状态、Engine 筛选及上下文的隔离选择与读缓存。
class TranReadVisibilityTest : public TranCommitTest {};

// 目的：要求已提交的查询跳过活跃事务，提交完成后才允许其记录参与读取。
// 场景：两笔事务同时活跃；提交其中一笔只放行它，另一笔仍应被严格读取排除。
//       允许脏读的查询可读取活跃版本；原 is_aborted 不应把活跃误判为回滚。
TEST_F(TranReadVisibilityTest, ManagerReadPolicyTracksCommit) {
  const TranManager &read_only_manager = *manager;
  auto first = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  ThreadOwnedTransaction second([&] { return manager->new_tranc(IsolationLevel::REPEATABLE_READ); });
  const uint64_t first_id = first->get_tranc_id();
  first->put("policy-first", "value");
  const auto second_id = second.run([](TranContext &tx) {
    tx.put("policy-second", "value");
    return tx.get_tranc_id();
  });

  EXPECT_FALSE(read_only_manager.is_aborted(first_id));
  EXPECT_FALSE(read_only_manager.should_skip_read(first_id, false));
  EXPECT_TRUE(read_only_manager.should_skip_read(first_id, true));
  EXPECT_TRUE(read_only_manager.should_skip_read(second_id, true));

  ASSERT_TRUE(first->commit());
  EXPECT_FALSE(read_only_manager.should_skip_read(first_id, false));
  EXPECT_FALSE(read_only_manager.should_skip_read(first_id, true));
  EXPECT_TRUE(read_only_manager.should_skip_read(second_id, true));

  ASSERT_TRUE(second.run([](TranContext &tx) { return tx.commit(); }));
  EXPECT_FALSE(read_only_manager.should_skip_read(second_id, false));
  EXPECT_FALSE(read_only_manager.should_skip_read(second_id, true));
}

// 目的：事务回滚后，允许脏读与要求已提交的查询都必须跳过其记录。
// 场景：分别取消已经立即写入的 RU 事务、仅有暂存修改的 RR 事务；
//       另一笔已提交事务仍应通过检查，不能因别人回滚而被一并过滤。
TEST_F(TranReadVisibilityTest, ManagerReadPolicyRejectsAbort) {
  auto committed = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  committed->put("policy-committed", "keep");
  ASSERT_TRUE(committed->commit());

  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto cancelled = manager->new_tranc(level);
    const uint64_t cancelled_id = cancelled->get_tranc_id();
    cancelled->put("policy-cancelled", "discard");
    EXPECT_FALSE(manager->should_skip_read(cancelled_id, false));
    EXPECT_TRUE(manager->should_skip_read(cancelled_id, true));

    ASSERT_TRUE(cancelled->abort());
    EXPECT_TRUE(manager->is_aborted(cancelled_id));
    EXPECT_TRUE(manager->should_skip_read(cancelled_id, false));
    EXPECT_TRUE(manager->should_skip_read(cancelled_id, true));
    EXPECT_FALSE(manager->should_skip_read(committed->get_tranc_id(), false));
    EXPECT_FALSE(manager->should_skip_read(committed->get_tranc_id(), true));
  }
}

// 目的：刷盘结算清理待处理状态后，仍必须排除已经回滚的事务版本。
// 场景：RU 记录先进入 SST 再回滚，后续事务提交、刷盘推动检查点；
//       原 SST 仍保留取消记录，管理器不能因为结算完成就重新放行它。
TEST_F(TranReadVisibilityTest, ManagerReadPolicySurvivesFlushSettlement) {
  auto cancelled = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  const uint64_t cancelled_id = cancelled->get_tranc_id();
  cancelled->put("policy-cancelled", "discard");
  engine->flush();
  ASSERT_EQ(engine->ssts.size(), 1u);
  auto cancelled_sst = engine->ssts.begin()->second;
  EXPECT_FALSE(manager->should_skip_read(cancelled_id, false));
  EXPECT_TRUE(manager->should_skip_read(cancelled_id, true));

  ASSERT_TRUE(cancelled->abort());
  auto committed = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  committed->put("policy-committed", "keep");
  ASSERT_TRUE(committed->commit());
  engine->flush();

  ASSERT_EQ(manager->get_checkpoint_tranc_id(), committed->get_tranc_id());
  auto raw = cancelled_sst->get("policy-cancelled", 0);
  ASSERT_TRUE(raw.is_valid());
  EXPECT_EQ(raw->second, "discard");
  EXPECT_EQ(raw.get_cur_tranc_id(), cancelled_id);
  EXPECT_TRUE(manager->should_skip_read(cancelled_id, false));
  EXPECT_TRUE(manager->should_skip_read(cancelled_id, true));
  EXPECT_FALSE(manager->should_skip_read(committed->get_tranc_id(), true));
}

// 目的：Engine 在选择胜出版本之前过滤未提交记录，内存与 SST 使用同一规则。
// 场景：已提交旧值和墓碑在 SST，RU 的更新、删除、新增、复活依次位于
//       活跃表、冻结表、SST；严格读取保持旧结果，默认读取仍允许脏读。
//       RU 回滚后，两种读取都排除它，但仍保留有效的旧墓碑。
TEST_F(TranReadVisibilityTest, EngineReadPolicyAcrossMemoryAndSst) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  const uint64_t base_id = base->get_tranc_id();
  base->put("updated", "old");
  base->put("restored", "keep");
  base->remove("deleted");
  ASSERT_TRUE(base->commit());
  engine->flush();

  auto writer = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  const uint64_t writer_id = writer->get_tranc_id();
  writer->put("updated", "dirty");
  writer->remove("restored");
  writer->put("added", "dirty");
  writer->put("deleted", "dirty");
  const auto old = std::make_optional(std::make_pair(std::string("old"), base_id));
  const auto keep = std::make_optional(std::make_pair(std::string("keep"), base_id));
  const auto dirty = std::make_optional(std::make_pair(std::string("dirty"), writer_id));

  for (int phase = 0; phase < 3; ++phase) {
    SCOPED_TRACE(phase); // 0：活跃表；1：冻结表；2：SST。
    if (phase == 1) {
      engine->memtable.frozen_cur_table();
      ASSERT_EQ(engine->memtable.get_cur_size(), 0u);
      ASSERT_GT(engine->memtable.get_frozen_size(), 0u);
    } else if (phase == 2) {
      engine->flush();
      ASSERT_EQ(engine->memtable.get_total_size(), 0u);
    }

    EXPECT_EQ(engine->get("updated", 0, true), old);
    EXPECT_EQ(engine->get("restored", 0, true), keep);
    EXPECT_FALSE(engine->get("added", 0, true));
    EXPECT_FALSE(engine->get("deleted", 0, true));
    EXPECT_FALSE(engine->get("missing", 0, true));
    EXPECT_EQ(engine->get("updated", 0), dirty);
    EXPECT_EQ(engine->get("updated", 0, false), dirty);
    EXPECT_FALSE(engine->get("restored", 0, false));
    EXPECT_EQ(engine->get("added", 0, false), dirty);
    EXPECT_EQ(engine->get("deleted", 0, false), dirty);
  }

  ASSERT_TRUE(writer->abort());
  for (bool require_committed : {false, true}) {
    EXPECT_EQ(engine->get("updated", 0, require_committed), old);
    EXPECT_EQ(engine->get("restored", 0, require_committed), keep);
    EXPECT_FALSE(engine->get("added", 0, require_committed));
    EXPECT_FALSE(engine->get("deleted", 0, require_committed));
  }
}

// 目的：读取状态按每次查询重新检查，版本上限与是否要求提交分别生效。
// 场景：RU 新版本提交前被严格读取跳过，提交后可见；读取旧版本上限时，
//       新版本即使已经提交也不能越界。过程分别在内存和刷盘后检查。
TEST_F(TranReadVisibilityTest, EngineReadPolicyTracksCommitAndVersionBound) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  const uint64_t base_id = base->get_tranc_id();
  base->put("k", "old");
  ASSERT_TRUE(base->commit());
  auto writer = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  const uint64_t writer_id = writer->get_tranc_id();
  writer->put("k", "new");
  const auto old = std::make_optional(std::make_pair(std::string("old"), base_id));
  const auto latest = std::make_optional(std::make_pair(std::string("new"), writer_id));

  EXPECT_EQ(engine->get("k", 0, true), old);
  EXPECT_EQ(engine->get("k", writer_id, true), old);
  EXPECT_EQ(engine->get("k", 0, false), latest);
  ASSERT_TRUE(writer->commit());
  for (bool on_disk : {false, true}) {
    SCOPED_TRACE(on_disk);
    if (on_disk) engine->flush();
    EXPECT_EQ(engine->get("k", 0, true), latest);
    EXPECT_EQ(engine->get("k", writer_id, true), latest);
    EXPECT_EQ(engine->get("k", base_id, true), old);
    EXPECT_EQ(engine->get("k", base_id, false), old);
  }
}

// 目的：连续遇到回滚版本和活跃版本时，严格读取仍能继续找到已提交旧值。
// 场景：SST 中按新到旧保存取消墓碑、活跃值，另一张 SST 保存已提交值；
//       允许脏读只跳过取消墓碑，严格读取跳过两项，再跨 SST 找到旧值。
TEST_F(TranReadVisibilityTest,
       EngineReadPolicySkipsConsecutiveActiveAndAbortedVersions) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  const uint64_t base_id = base->get_tranc_id();
  base->put("k", "old");
  ASSERT_TRUE(base->commit());
  engine->flush();
  auto active = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  const uint64_t active_id = active->get_tranc_id();
  active->put("k", "active");
  std::async(std::launch::async, [&] {
    auto cancelled = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
    cancelled->remove("k");
    engine->flush();
    ASSERT_EQ(engine->memtable.get_total_size(), 0u);
    ASSERT_TRUE(cancelled->abort());
  }).get();

  const auto old = std::make_optional(std::make_pair(std::string("old"), base_id));
  EXPECT_EQ(engine->get("k", 0, true), old);
  EXPECT_EQ(engine->get("k", 0, false), std::make_optional(
                std::make_pair(std::string("active"), active_id)));
  ASSERT_TRUE(active->abort());
  EXPECT_EQ(engine->get("k", 0, true), old);
  EXPECT_EQ(engine->get("k", 0, false), old);
}

// 目的：RC/RR 不应读取其他 RU 事务尚未提交的值或墓碑。
// 场景：通过 new_tranc 创建全部事务，先提交 old，再启动 RU 写入和较晚的读事务；
// 在 RU 取消前后都应读到 old。该测试同时捕获缓存脏值和缓存错误“不存在”的问题。
TEST_F(TranReadVisibilityTest, RejectsDirtyValuesAndTombstonesBeforeCaching) {
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (bool tombstone : {false, true}) {
      SCOPED_TRACE(static_cast<int>(level));
      SCOPED_TRACE(tombstone);
      const auto key = "visibility-" + std::to_string(static_cast<int>(level)) +
                       (tombstone ? "-deleted" : "-updated");
      auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
      base->put(key, "old");
      ASSERT_TRUE(base->commit());
      auto writer = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
      if (tombstone) writer->remove(key);
      else writer->put(key, "dirty");
      ThreadOwnedTransaction reader([&] { return manager->new_tranc(level); });
      auto read_key = [&](TranContext &tx) { return tx.get(key); };
      EXPECT_EQ(reader.run(read_key), std::make_optional(std::string("old")))
          << "First read must exclude the other transaction's uncommitted record";
      ASSERT_TRUE(writer->abort());
      EXPECT_EQ(reader.run(read_key), std::make_optional(std::string("old")))
          << "A cached dirty value or false absence must not survive abort";
      ASSERT_TRUE(reader.run([](TranContext &tx) { return tx.abort(); }));
    }
  }
}



// 目的：事务入口按读取者的隔离级别筛选 SST 中的未提交记录。
// 场景：已提交旧值和有效墓碑先刷盘，RU 的更新、删除、新增、复活随后刷盘；
//       RC 和 RR 首次读取时都要排除未提交记录，RU 仍允许脏读，写事务回滚后都读旧结果。
TEST_F(TranReadVisibilityTest, ContextReadsFilterUncommittedSstVersions) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  base->put("updated", "old");
  base->put("restored", "keep");
  base->put("deleted", "ancient");
  ASSERT_TRUE(base->commit());
  auto deletion = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  deletion->remove("deleted");
  ASSERT_TRUE(deletion->commit());
  engine->flush();

  auto writer = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  writer->put("updated", "dirty");
  writer->remove("restored");
  writer->put("added", "dirty");
  writer->put("deleted", "dirty");
  engine->flush();
  ASSERT_EQ(engine->memtable.get_total_size(), 0u);

  // Lab 7 回归会另用阈值 1 运行本例；确认脏值确实进入 VLog，
  // 避免只验证普通 SST，就误认为已覆盖值分离后的读取隔离。
  if (TomlConfig::getInstance().getWisckeyValueThreshold() == 1) {
    ASSERT_GT(engine->vlog_->tail_offset(), 0u);
    for (const auto &[id, sst] : engine->ssts) {
      EXPECT_TRUE(sst->is_wisckey());
    }
  }

  auto check_committed = [](TranContext &reader) {
    EXPECT_EQ(reader.get("updated"), std::make_optional(std::string("old")));
    EXPECT_EQ(reader.get("restored"), std::make_optional(std::string("keep")));
    EXPECT_FALSE(reader.get("added"));
    EXPECT_FALSE(reader.get("deleted"));
  };
  std::vector<std::unique_ptr<ThreadOwnedTransaction>> readers;
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    readers.push_back(std::make_unique<ThreadOwnedTransaction>(
        [&] { return manager->new_tranc(level); }));
    SCOPED_TRACE(static_cast<int>(level));
    readers.back()->run(check_committed);
  }
  ThreadOwnedTransaction dirty_reader([&] {
    return manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  });
  dirty_reader.run([](TranContext &reader) {
    EXPECT_EQ(reader.get("updated"), std::make_optional(std::string("dirty")));
    EXPECT_FALSE(reader.get("restored"));
    EXPECT_EQ(reader.get("added"), std::make_optional(std::string("dirty")));
    EXPECT_EQ(reader.get("deleted"), std::make_optional(std::string("dirty")));
  });

  ASSERT_TRUE(writer->abort());
  for (const auto &reader : readers) {
    reader->run(check_committed);
    EXPECT_TRUE(reader->run([](TranContext &tx) { return tx.abort(); }));
  }
  dirty_reader.run(check_committed);
  EXPECT_TRUE(dirty_reader.run([](TranContext &tx) { return tx.abort(); }));
}

// 目的：RC 在写事务提交后重查新值，RR 保持首次合法结果及不存在缓存。
// 场景：RU 写事务先创建，读事务后创建，保证其版本号本来就在读取上限内；
//       提交前过滤它，提交后靠读缓存保持稳定，避免仅因版本上限而偶然通过。
//       再提交一个更大 ID 的写事务，确认旧 RC 事务仍可读取后来提交的版本。
TEST_F(TranReadVisibilityTest, ContextCacheAndRefreshFollowIsolation) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  base->put("k", "old");
  base->remove("deleted");
  ASSERT_TRUE(base->commit());
  auto writer = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  writer->put("k", "new");
  writer->put("missing", "created");
  writer->put("deleted", "revived");
  const auto check_old = [](TranContext &reader) {
    EXPECT_EQ(reader.get("k"), std::make_optional(std::string("old")));
    EXPECT_FALSE(reader.get("missing"));
    EXPECT_FALSE(reader.get("deleted"));
  };
  std::vector<std::unique_ptr<ThreadOwnedTransaction>> readers;
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    readers.push_back(std::make_unique<ThreadOwnedTransaction>(
        [&] { return manager->new_tranc(level); }));
    readers.back()->run(check_old);
  }

  ASSERT_TRUE(writer->commit());
  readers.front()->run([](TranContext &reader) {
    EXPECT_EQ(reader.get("k"), std::make_optional(std::string("new")));
    EXPECT_EQ(reader.get("missing"), std::make_optional(std::string("created")));
    EXPECT_EQ(reader.get("deleted"), std::make_optional(std::string("revived")));
  });
  for (size_t i = 1; i < readers.size(); ++i) {
    readers[i]->run(check_old);
  }
  auto fresh = manager->new_tranc(IsolationLevel::REPEATABLE_READ);
  EXPECT_EQ(fresh->get("missing"), std::make_optional(std::string("created")));
  EXPECT_EQ(fresh->get("deleted"), std::make_optional(std::string("revived")));
  EXPECT_TRUE(fresh->abort());

  auto later = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  later->put("k", "latest");
  ASSERT_TRUE(later->commit());
  readers.front()->run([](TranContext &reader) {
    EXPECT_EQ(reader.get("k"), std::make_optional(std::string("latest")));
  });
  for (const auto &reader : readers) {
    EXPECT_TRUE(reader->run([](TranContext &tx) { return tx.abort(); }));
  }
}

// 目的：严格读取过滤他人的未提交版本后，自身暂存修改仍优先于合法旧值与缓存。
// 场景：RC/RR 先读 old，再依次 put、remove、重写同一个 key；
//       自己能读到最后一次操作，Engine 仍只有旧提交值和另一个 RU 事务的脏值。
TEST_F(TranReadVisibilityTest, ContextOwnChangesOverrideFilteredCache) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  base->put("k", "old");
  ASSERT_TRUE(base->commit());
  ThreadOwnedTransaction writer([&] {
    return manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  });
  const auto writer_id = writer.run([](TranContext &tx) {
    tx.put("k", "dirty");
    return tx.get_tranc_id();
  });
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto reader = manager->new_tranc(level);
    EXPECT_EQ(reader->get("k"), std::make_optional(std::string("old")));
    reader->put("k", "own");
    EXPECT_EQ(reader->get("k"), std::make_optional(std::string("own")));
    reader->remove("k");
    EXPECT_FALSE(reader->get("k"));
    reader->put("k", "rewritten");
    EXPECT_EQ(reader->get("k"), std::make_optional(std::string("rewritten")));
    EXPECT_EQ(engine->get("k", 0, true), std::make_optional(
                  std::make_pair(std::string("old"), base->get_tranc_id())));
    EXPECT_EQ(engine->get("k", 0, false), std::make_optional(
              std::make_pair(std::string("dirty"), writer_id)));
    EXPECT_TRUE(reader->abort());
  }
  EXPECT_TRUE(writer.run([](TranContext &tx) { return tx.abort(); }));
}

// 目的：内存/SST 中的新值和新墓碑都拒绝旧事务，且整个暂存集合零写入。
// 读已提交和可重复读各测四种冲突来源，另放一个无冲突 key，防止部分提交。
TEST_F(TranCommitTest, ConflictCancelsWithoutApplyingAnyPendingWrite) {
  uint64_t id = 10;
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (bool on_disk : {false, true}) {
      for (bool tombstone : {false, true}) {
        const auto key = "conflict-" + std::to_string(id);
        const auto extra = "must-not-appear-" + std::to_string(id);
        SCOPED_TRACE(key);
        const std::string existing = tombstone ? "" : "newer";
        engine->put(key, existing, id + 1);
        if (on_disk) {
          while (engine->memtable.get_total_size() > 0) {
            engine->flush();
          }
          ASSERT_FALSE(engine->memtable.get_record(key, 0));
        }
        auto context = make_context(id, engine, manager, level);
        context.put(key, "stale");
        context.put(extra, "pending");
        const auto operation_count = TxAccess::operations(context).size();
        const auto memory_size = engine->memtable.get_total_size();
        ASSERT_FALSE(context.commit());
        EXPECT_TRUE(TxAccess::is_aborted(context));
        EXPECT_FALSE(TxAccess::is_committed(context));
        EXPECT_FALSE(engine->get(extra, 0));
        EXPECT_FALSE(engine->get(key, id));
        if (tombstone) {
          EXPECT_FALSE(engine->get(key, 0));
        } else {
          EXPECT_EQ(engine->get(key, 0),
                    std::make_optional(std::make_pair(existing, id + 1)));
        }
        EXPECT_EQ(engine->memtable.get_total_size(), memory_size);
        EXPECT_EQ(TxAccess::operations(context).size(), operation_count);
        EXPECT_FALSE(context.commit());
        EXPECT_THROW(context.put(extra, "retry"), std::logic_error);
        id += 2;
      }
    }
  }
}

// 先启动写事务，让它的版本号落在读事务的可见范围内，再等首次读取后提交。
// 可重复读应保留首次结果（包括不存在），只写 output 时仍能正常提交。
TEST_F(TranCommitTest, RepeatableReadDoesNotValidateUnwrittenReadKeys) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  for (auto key : {"updated", "deleted", "same"})
    base->put(key, "old");
  ASSERT_TRUE(base->commit());

  auto writer = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  auto reader = manager->new_tranc(IsolationLevel::REPEATABLE_READ);
  const auto check_first_read = [&] {
    EXPECT_EQ(reader->get("updated"), "old");
    EXPECT_EQ(reader->get("deleted"), "old");
    EXPECT_EQ(reader->get("same"), "old");
    EXPECT_FALSE(reader->get("missing"));
  };
  check_first_read();
  reader->put("output", "value");
  writer->put("updated", "new");
  writer->remove("deleted");
  writer->put("same", "old");
  writer->put("missing", "created");
  ASSERT_TRUE(writer->commit());

  // 直接查存储层，确认修改已经生效，同值覆盖也确实产生了新版本。
  const auto version = writer->get_tranc_id();
  EXPECT_EQ(engine->get("updated", 0),
            std::make_optional(std::make_pair(std::string("new"), version)));
  EXPECT_FALSE(engine->get("deleted", 0));
  EXPECT_EQ(engine->get("same", 0),
            std::make_optional(std::make_pair(std::string("old"), version)));
  EXPECT_EQ(engine->get("missing", 0),
            std::make_optional(std::make_pair(std::string("created"), version)));

  check_first_read();
  ASSERT_TRUE(reader->commit());
  EXPECT_EQ(engine->get("output", 0),
            std::make_optional(
                std::make_pair(std::string("value"), reader->get_tranc_id())));
}

// 目的：一次提交能连续刷出多张旧冻结表，使总量低于阈值。
// 场景：先积累三张冻结表，再调低总量阈值并提交；只调用一次 flush 无法达标。
TEST_F(TranCommitTest, FlushesMultipleTablesUntilBelowTotalLimit) {
  config->modify_lsm_per_mem_size_limit(128);
  const std::string value(180, 'v');
  for (int i = 0; i < 3; ++i) {
    engine->put("old-" + std::to_string(i), value, 1);
  }
  ASSERT_GT(engine->memtable.get_frozen_size(), 500u);
  config->modify_lsm_tol_mem_size_limit(200);
  auto context = make_context(5, engine, manager, IsolationLevel::REPEATABLE_READ);
  context.put("new", "value");
  ASSERT_TRUE(context.commit());
  EXPECT_LT(engine->memtable.get_total_size(), 200u);
  EXPECT_EQ(engine->memtable.get_frozen_size(), 0u);
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(engine->get("old-" + std::to_string(i), 0),
              std::make_optional(std::make_pair(value, uint64_t{1})));
  }
  EXPECT_EQ(engine->get("new", 0),
            std::make_optional(std::make_pair(std::string("value"), uint64_t{5})));
}

// 目的：刷盘编码失败会抛出异常，但不能把已经生效的提交误判为取消。
// 场景：每个 40000B value 都符合 Record 的长度限制，先在内存保留 k 的两个旧版本。
//       再提交同 key 的第三个版本并触发刷盘；同 key 不能拆块，第三条在 Block 中
//       的起始偏移超过 uint16_t 上限，制造真正发生在提交之后的刷盘编码失败。
//       检查已提交状态、内存版本保留、刷盘状态未登记以及不可重复提交。
TEST_F(TranCommitTest, FlushFailurePreservesCommittedStateAndMemory) {
  ASSERT_EQ(config->getWisckeyValueThreshold(), 0u);
  const std::string value(40000, 'v');
  engine->put("k", value, 1);
  engine->put("k", value, 2);
  config->modify_lsm_per_mem_size_limit(128);
  config->modify_lsm_tol_mem_size_limit(256);
  auto context = make_context(5, engine, manager, IsolationLevel::REPEATABLE_READ);
  context.put("k", value);
  EXPECT_THROW(context.commit(), std::length_error);
  EXPECT_TRUE(TxAccess::is_committed(context));
  EXPECT_FALSE(TxAccess::is_aborted(context));
  EXPECT_FALSE(manager->get_flushed_tranc_ids().contains(5));
  EXPECT_TRUE(engine->ssts.empty());
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(value, uint64_t{5})));
  EXPECT_EQ(engine->get("k", 2),
            std::make_optional(std::make_pair(value, uint64_t{2})));
  // 即使后续 SST 编码失败，之前确认写出的 COMMIT 也不能变成回滚。
  auto wal_file = FileObj::open(test_dir + "/wal.0");
  const std::vector<Record> expected_log = {
      Record::createRecord(5), Record::putRecord(5, "k", value),
      Record::commitRecord(5)};
  EXPECT_EQ(Record::decode(wal_file.read_to_slice(0, wal_file.size())),
            expected_log);
  EXPECT_FALSE(context.abort());
  const auto operation_count = TxAccess::operations(context).size();
  EXPECT_FALSE(context.commit());
  EXPECT_EQ(TxAccess::operations(context).size(), operation_count);
}



// 目的：缺失必要组件时，在追加 COMMIT 或应用数据前报错；测试开关也不能绕过检查。
TEST_F(TranCommitTest, MissingComponentsDoNotApplyWritesOrEndTransaction) {
  auto no_manager = make_context(6, engine, nullptr, IsolationLevel::REPEATABLE_READ);
  no_manager.put("missing-manager", "v");
  const auto manager_operations = TxAccess::operations(no_manager);
  EXPECT_THROW(no_manager.commit(), std::logic_error);
  EXPECT_THROW(TxAccess::commit_for_recovery_test(no_manager),
               std::logic_error);
  EXPECT_FALSE(TxAccess::is_committed(no_manager));
  EXPECT_FALSE(TxAccess::is_aborted(no_manager));
  EXPECT_EQ(TxAccess::operations(no_manager), manager_operations);
  EXPECT_FALSE(engine->get("missing-manager", 0));
  auto no_engine = make_context(7, nullptr, manager, IsolationLevel::REPEATABLE_READ);
  const auto engine_operations = TxAccess::operations(no_engine);
  EXPECT_THROW(no_engine.commit(), std::logic_error);
  EXPECT_THROW(TxAccess::commit_for_recovery_test(no_engine),
               std::logic_error);
  EXPECT_FALSE(TxAccess::is_committed(no_engine));
  EXPECT_FALSE(TxAccess::is_aborted(no_engine));
  EXPECT_EQ(TxAccess::operations(no_engine), engine_operations);
}

// 目的：模拟暂存型事务已写出 COMMIT，但尚未写入数据和完成标记。
// 读已提交和可重复读都要写出完整 WAL，保持内存数据不变，并结束事务。
TEST_F(TranCommitTest, TestFailStagedCommitWritesOnlyWal) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    base->put("existing-" + std::to_string(static_cast<int>(level)), "old");
  }
  ASSERT_TRUE(base->commit());
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return Record::decode(file.read_to_slice(0, file.size()));
  };

  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    const auto suffix = std::to_string(static_cast<int>(level));
    const auto existing = "existing-" + suffix;
    const auto added = "new-" + suffix;
    auto context = manager->new_tranc(level);
    const auto id = context->get_tranc_id();
    context->put(added, "pending");
    context->remove(existing);
    const auto size_before = engine->memtable.get_total_size();
    const auto old = engine->get(existing, 0);
    auto expected_wal = read_wal();
    EXPECT_TRUE(manager->should_skip_read(id, true));

    ASSERT_TRUE(TxAccess::commit_for_recovery_test(*context));
    EXPECT_TRUE(TxAccess::is_committed(*context));
    EXPECT_FALSE(TxAccess::is_aborted(*context));
    EXPECT_FALSE(manager->should_skip_read(id, true));
    EXPECT_FALSE(manager->is_aborted(id));
    EXPECT_EQ(engine->memtable.get_total_size(), size_before);
    EXPECT_EQ(engine->get(existing, 0), old);
    EXPECT_FALSE(engine->get(added, 0).has_value());
    const auto &operations = TxAccess::operations(*context);
    expected_wal.insert(expected_wal.end(), operations.begin(),
                        operations.end());
    EXPECT_EQ(read_wal(), expected_wal);
    EXPECT_EQ(operations.back().getOperationType(),
              OperationType::OP_COMMIT);
    EXPECT_FALSE(TxAccess::commit_for_recovery_test(*context));
    EXPECT_FALSE(context->abort());
    EXPECT_EQ(read_wal(), expected_wal);
  }
}

// 目的：测试提交缺少数据和完成标记，即使较新事务刷盘，检查点也不能越过这个缺口。
// 正常关闭后重新构造 LSM，必须从保留的 WAL 恢复 PUT/DELETE，再补齐刷盘进度。
TEST_F(LSMTest, TestFailCommitPreservesGapAndRecoversAfterRestart) {
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    const auto dir = test_dir + "/test-fail-" +
                     std::to_string(static_cast<int>(level));
    uint64_t skipped_id = 0;
    uint64_t later_id = 0;
    {
      LSM db(dir);
      auto base = db.begin_tran(IsolationLevel::READ_COMMITTED);
      base->put("changed", "old");
      base->put("removed", "old");
      ASSERT_TRUE(base->commit());
      db.flush_all();

      auto skipped = db.begin_tran(level);
      skipped_id = skipped->get_tranc_id();
      skipped->put("changed", "recovered");
      skipped->remove("removed");
      skipped->put("new", "recovered");
      ASSERT_TRUE(TxAccess::commit_for_recovery_test(*skipped));
      auto later = db.begin_tran(IsolationLevel::READ_COMMITTED);
      later_id = later->get_tranc_id();
      later->put("later", "value");
      ASSERT_TRUE(later->commit());
      db.flush_all();

      auto manager = TxAccess::manager(*skipped).lock();
      ASSERT_TRUE(manager);
      EXPECT_EQ(manager->get_checkpoint_tranc_id(), base->get_tranc_id());
      EXPECT_FALSE(manager->get_flushed_tranc_ids().contains(skipped_id));
      EXPECT_TRUE(manager->get_flushed_tranc_ids().contains(later_id));
      EXPECT_FALSE(manager->should_skip_read(skipped_id, true));
      EXPECT_EQ(db.get("changed"), std::make_optional(std::string("old")));
      EXPECT_EQ(db.get("removed"), std::make_optional(std::string("old")));
      EXPECT_FALSE(db.get("new").has_value());
    }
    {
      LSM reopened(dir);
      EXPECT_EQ(reopened.get("changed"),
                std::make_optional(std::string("recovered")));
      EXPECT_FALSE(reopened.get("removed").has_value());
      EXPECT_EQ(reopened.get("new"),
                std::make_optional(std::string("recovered")));
      EXPECT_EQ(reopened.get("later"), std::make_optional(std::string("value")));
      reopened.flush_all();
    }
    TranManager saved(dir);
    EXPECT_EQ(saved.get_checkpoint_tranc_id(), later_id);
    EXPECT_FALSE(saved.is_aborted(skipped_id));
  }
}

// 目的：RU 的数据已在 put/remove 时应用，走恢复测试入口仍应写出 COMMIT 和完成标记。
// 后续真实刷盘可登记完成，不能将 RU 错当成需要跳过数据应用的暂存事务。
TEST_F(TranCommitTest, TestFailReadUncommittedStillFinishesNormally) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  base->put("deleted", "old");
  ASSERT_TRUE(base->commit());
  engine->flush();
  auto context = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  const auto id = context->get_tranc_id();
  context->put("added", "dirty");
  context->remove("deleted");
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return Record::decode(file.read_to_slice(0, file.size()));
  };
  auto expected_wal = read_wal();
  expected_wal.push_back(Record::commitRecord(id));
  EXPECT_TRUE(manager->should_skip_read(id, true));

  ASSERT_TRUE(TxAccess::commit_for_recovery_test(*context));
  EXPECT_TRUE(TxAccess::is_committed(*context));
  EXPECT_FALSE(TxAccess::is_aborted(*context));
  EXPECT_FALSE(manager->should_skip_read(id, true));
  EXPECT_EQ(read_wal(), expected_wal);
  EXPECT_EQ(engine->get("added", 0),
            std::make_optional(std::make_pair(std::string("dirty"), id)));
  EXPECT_FALSE(engine->get("deleted", 0).has_value());
  engine->flush();
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), id);
}

// 目的：恢复测试入口仍须检查写冲突。冲突后不写 COMMIT，也不应用暂存值。
TEST_F(TranCommitTest, TestFailDoesNotBypassWriteConflicts) {
  const auto read_wal = [&] {
    auto file = FileObj::open(test_dir + "/wal.0", false);
    return file.read_to_slice(0, file.size());
  };
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    const auto suffix = std::to_string(static_cast<int>(level));
    const auto key = "conflict-" + suffix;
    const auto only_old = "only-old-" + suffix;
    auto older = manager->new_tranc(level);
    older->put(key, "staged");
    older->put(only_old, "staged");
    const auto pending = TxAccess::operations(*older);
    const auto newer_id = std::async(std::launch::async, [&] {
      auto newer = manager->new_tranc(IsolationLevel::READ_COMMITTED);
      newer->put(key, "newer");
      EXPECT_TRUE(newer->commit());
      return newer->get_tranc_id();
    }).get();
    const auto before = read_wal();

    EXPECT_FALSE(TxAccess::commit_for_recovery_test(*older));
    EXPECT_FALSE(TxAccess::is_committed(*older));
    EXPECT_TRUE(TxAccess::is_aborted(*older));
    EXPECT_TRUE(manager->is_aborted(older->get_tranc_id()));
    EXPECT_EQ(TxAccess::operations(*older), pending);
    EXPECT_EQ(read_wal(), before);
    EXPECT_EQ(engine->get(key, 0),
              std::make_optional(std::make_pair(std::string("newer"),
                                               newer_id)));
    EXPECT_FALSE(engine->get(only_old, 0).has_value());
  }
}

// 目的：并发提交和刷盘不形成锁顺序死锁，同 key 的新版本不会被旧事务覆盖。
// 场景：事务 5/6 同时提交，允许 5 先成功或因 6 抢先而被取消；6 必须成功。
TEST_F(TranCommitTest, ConcurrentCommitsAndFlushRespectVersionOrder) {
  std::promise<void> older_staged, newer_staged;
  auto older_ready = older_staged.get_future();
  auto newer_ready = newer_staged.get_future();

  // 若创建线程或暂存数据失败，start 会先于两个任务的 future 析构，
  // 等待开始信号的线程会收到 broken_promise，测试仍能退出。
  std::future<bool> older_commit, newer_commit;
  std::promise<void> start;
  auto worker = [&, go = start.get_future().share()](
                    uint64_t id, const char *value, std::promise<void> staged) {
    auto tx = make_context(id, engine, manager, IsolationLevel::REPEATABLE_READ);
    tx.put("k", value);
    if (id == 5)
      tx.put("older-only", "value");

    staged.set_value();
    go.get();
    const bool result = tx.commit();
    EXPECT_EQ(TxAccess::is_committed(tx), result);
    EXPECT_EQ(TxAccess::is_aborted(tx), !result);
    return result;
  };

  older_commit = std::async(std::launch::async, worker, 5, "old",
                            std::move(older_staged));
  newer_commit = std::async(std::launch::async, worker, 6, "new",
                            std::move(newer_staged));

  // 两个事务都由各自的线程写好暂存数据，再让它们与刷盘竞争。
  older_ready.get();
  newer_ready.get();
  start.set_value();
  for (int i = 0; i < 10; ++i)
    engine->flush();

  const bool older_result = older_commit.get();
  EXPECT_TRUE(newer_commit.get());
  EXPECT_EQ(engine->get("older-only", 0).has_value(), older_result);
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(std::string("new"), uint64_t{6})));
}

TEST_F(LSMTest, TranContextTest) {
  LSM lsm(test_dir);
  {
    auto tran_ctx = lsm.begin_tran(IsolationLevel::REPEATABLE_READ);

    tran_ctx->put("key1", "value1");
    tran_ctx->put("key2", "value2");

    auto query = lsm.get("key1");
    // 事务还没有提交, 应该查不到数据
    EXPECT_FALSE(query.has_value());

    auto commit_res = tran_ctx->commit();
    EXPECT_TRUE(commit_res);

    // 事务已经提交, 应该可以查到数据
    query = lsm.get("key1");
    EXPECT_EQ(query.value(), "value1");
    query = lsm.get("key2");
    EXPECT_EQ(query.value(), "value2");

    auto tran_ctx2 = lsm.begin_tran(IsolationLevel::REPEATABLE_READ);
    tran_ctx2->put("key1", "value1");
    tran_ctx2->put("key2", "value2");

    std::async(std::launch::async, [&lsm] { lsm.put("key2", "value22"); }).get();

    commit_res = tran_ctx2->commit();
    EXPECT_FALSE(commit_res);
  }
}

TEST_F(LSMTest, TrancIdTest) {
  // 注意是 LSMEngine 而不是 LSM
  // 因为 LSMEngine 才能手动控制事务id
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  auto &lsm = *engine;

  // key00-key20 先插入, 此时事务id为1
  for (int i = 0; i < 20; i++) {
    std::ostringstream oss_key;
    oss_key << "key" << std::setw(2) << std::setfill('0') << i;
    std::string key = oss_key.str();
    lsm.put(key, "tranc1", 1);
  }
  lsm.flush();

  // key10-key10 再插入, 此时事务id为2
  for (int i = 0; i < 10; i++) {
    std::ostringstream oss_key;
    oss_key << "key" << std::setw(2) << std::setfill('0') << i;
    std::string key = oss_key.str();
    lsm.put(key, "tranc2", 2);
  }

  // 在事务id为1时进行遍历, 事务id为2的记录是不可见的
  for (int i = 0; i < 20; i++) {
    std::ostringstream oss_key;
    oss_key << "key" << std::setw(2) << std::setfill('0') << i;
    std::string key = oss_key.str();

    auto res = lsm.get(key, 1);

    EXPECT_EQ(res.value().first, "tranc1");
  }

  // 在事务id为2时进行遍历, 事务id为2的记录现在是可见的了
  for (int i = 0; i < 20; i++) {
    std::ostringstream oss_key;
    oss_key << "key" << std::setw(2) << std::setfill('0') << i;
    std::string key = oss_key.str();

    auto res = lsm.get(key, 2);
    if (i < 10) {
      EXPECT_EQ(res.value().first, "tranc2");
    } else {
      EXPECT_EQ(res.value().first, "tranc1");
    }
  }
}

namespace {

// 按指定顺序写入 WAL 字节，让启动测试能独立构造需要重放的日志。
void write_startup_wal(const std::filesystem::path &path,
                       const std::vector<Record> &records) {
  std::vector<uint8_t> bytes;
  for (const auto &record : records) {
    const auto encoded = record.encode();
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
  }
  FileObj::create_and_write(path.string(), std::move(bytes));
}

} // namespace

// 目的：首次启动完成组件绑定和 WAL 初始化，用户可以直接通过 begin_tran 操作。
// 验证事务读到自身暂存修改、其他事务提交前不可见，以及正常提交后的公开读取。
TEST_F(LSMTest, StartupRecoveryBindsComponentsForExplicitTransactions) {
  LSM db(test_dir);
  auto writer = db.begin_tran(IsolationLevel::READ_COMMITTED);
  TransactionTestThread reader_thread;
  auto reader = reader_thread.run([&] { return db.begin_tran(IsolationLevel::READ_COMMITTED); });
  ASSERT_NE(writer, nullptr);
  ASSERT_NE(reader, nullptr);
  EXPECT_GT(reader_thread.run([&] { return reader->get_tranc_id(); }),
            writer->get_tranc_id());

  writer->put("key", "value");
  EXPECT_EQ(writer->get("key"), std::make_optional(std::string("value")));
  auto read_key = [&] { return reader->get("key"); };
  EXPECT_FALSE(reader_thread.run(read_key).has_value());
  ASSERT_TRUE(writer->commit());
  EXPECT_EQ(reader_thread.run(read_key), std::make_optional(std::string("value")));
  EXPECT_EQ(db.get("key"), std::make_optional(std::string("value")));
  ASSERT_TRUE(reader_thread.run([&] { return reader->abort(); }));

  auto file = FileObj::open((std::filesystem::path(test_dir) / "wal.0").string());
  const auto records = Record::decode(file.read_to_slice(0, file.size()));
  ASSERT_FALSE(records.empty());
  EXPECT_EQ(records.back().getTrancId(), writer->get_tranc_id());
  EXPECT_EQ(records.back().getOperationType(), OperationType::OP_COMMIT);
}

// 目的：从旧 WAL 恢复已提交的 PUT/DELETE，并排除回滚、未结束事务。
// 重复正常关闭和启动仍保持结果；恢复补出的完成标记应在刷盘后推进事务检查点。
// 本用例准备磁盘日志作为输入，不把普通 LSM::put 的 WAL 接入视为已经完成。
TEST_F(LSMTest, StartupRecoveryReplaysWalAndSurvivesRepeatedRestart) {
  {
    TranManager manager(test_dir);
    manager.write_tranc_id_file();
  }
  write_startup_wal(
      std::filesystem::path(test_dir) / "wal.0",
      {Record::createRecord(1), Record::putRecord(1, "keep", "old"),
       Record::putRecord(1, "deleted", "old"), Record::commitRecord(1),
       Record::createRecord(2), Record::putRecord(2, "keep", "new"),
       Record::deleteRecord(2, "deleted"),
       Record::putRecord(2, "temporary", "value"),
       Record::deleteRecord(2, "temporary"),
       Record::putRecord(2, "inserted", "value"), Record::commitRecord(2),
       Record::createRecord(3), Record::putRecord(3, "keep", "cancelled"),
       Record::putRecord(3, "cancelled_only", "value"),
       Record::rollbackRecord(3), Record::createRecord(4),
       Record::putRecord(4, "keep", "unfinished"),
       Record::putRecord(4, "unfinished_only", "value")});

  for (int restart = 0; restart < 3; ++restart) {
    SCOPED_TRACE(restart);
    {
      LSM db(test_dir);
      auto next = db.begin_tran(IsolationLevel::READ_COMMITTED);
      EXPECT_GT(next->get_tranc_id(), 4u);
      ASSERT_TRUE(next->abort());
      EXPECT_EQ(db.get("keep"), std::make_optional(std::string("new")));
      EXPECT_EQ(db.get("inserted"), std::make_optional(std::string("value")));
      EXPECT_FALSE(db.get("deleted").has_value());
      EXPECT_FALSE(db.get("temporary").has_value());
      EXPECT_FALSE(db.get("cancelled_only").has_value());
      EXPECT_FALSE(db.get("unfinished_only").has_value());

      // 保留原事务 ID，不能用普通 LSM::put 为重放分配新版本。
      auto it = db.begin(0);
      expect_mvcc_records(it, {{"inserted", "value", 2}, {"keep", "new", 2}});
    }

    // DB 已完全关闭后再检查保存的状态，避免两个管理器同时保存同一个文件。
    TranManager saved(test_dir);
    EXPECT_GE(saved.get_checkpoint_tranc_id(), 2u);
    EXPECT_TRUE(saved.is_aborted(3));
    EXPECT_TRUE(saved.is_aborted(4));
  }
}

// 目的：取消／未结束事务已把修改、删除和新增版本刷入 SST 时，启动恢复仍须过滤它们。
// 用合法 SST 和 WAL 准备重启前的状态，然后只通过重新构造的 LSM 查询与遍历。
TEST_F(LSMTest, StartupRecoveryFiltersInvalidVersionsInExistingSst) {
  {
    auto engine = std::make_shared<LSMEngine>(test_dir);
    auto manager = bind_test_manager(engine);
    for (uint64_t id = 1; id <= 3; ++id)
      ASSERT_EQ(manager->getNextTransactionId(), id);
    add_sst_for_point_query(
        engine, 0, 1,
        {{"deleted", "", 2}, {"deleted", "old_deleted", 1},
         {"inserted", "cancelled", 2},
         {"unfinished", "dirty", 3}, {"unfinished", "old_unfinished", 1},
         {"updated", "cancelled", 2}, {"updated", "old_updated", 1}});
    manager->add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
    manager->add_flushed_tranc_id(1);
  }
  write_startup_wal(
      std::filesystem::path(test_dir) / "wal.0",
      {Record::createRecord(2), Record::deleteRecord(2, "deleted"),
       Record::putRecord(2, "inserted", "cancelled"),
       Record::putRecord(2, "updated", "cancelled"), Record::rollbackRecord(2),
       Record::createRecord(3), Record::putRecord(3, "unfinished", "dirty")});

  for (int restart = 0; restart < 2; ++restart) {
    SCOPED_TRACE(restart);
    LSM db(test_dir);
    EXPECT_EQ(db.get("deleted"), std::make_optional(std::string("old_deleted")));
    EXPECT_EQ(db.get("updated"), std::make_optional(std::string("old_updated")));
    EXPECT_EQ(db.get("unfinished"),
              std::make_optional(std::string("old_unfinished")));
    EXPECT_FALSE(db.get("inserted").has_value());
    auto it = db.begin(0);
    expect_mvcc_records(it, {{"deleted", "old_deleted", 1},
                            {"unfinished", "old_unfinished", 1},
                            {"updated", "old_updated", 1}});
  }
}

// 目的：初始 flushed={2,4,5}，重放事务 3 时触发刷盘，使集合压缩为 {5}。
// 事务 4 虽然不再单独存放，也应被连续检查点覆盖；不能再次写入它的物理版本。
// 将已有数据放在 L1，并用小内存阈值触发真实刷盘；不依赖假的回调或私有成员。
TEST_F(LSMTest, StartupRecoverySkipsCompletedIdsAfterCheckpointCompression) {
  auto &config = const_cast<TomlConfig &>(TomlConfig::getInstance());
  struct RestoreLimits {
    TomlConfig &config;
    long long per_limit;
    long long total_limit;
    ~RestoreLimits() {
      config.modify_lsm_per_mem_size_limit(per_limit);
      config.modify_lsm_tol_mem_size_limit(total_limit);
    }
  } restore{config, config.getLsmPerMemSizeLimit(),
             config.getLsmTolMemSizeLimit()};

  {
    auto engine = std::make_shared<LSMEngine>(test_dir);
    auto manager = bind_test_manager(engine);
    for (uint64_t id = 1; id <= 5; ++id)
      ASSERT_EQ(manager->getNextTransactionId(), id);
    add_sst_for_point_query(
        engine, 1, 1,
        {{"", "", 5}, {"", "", 4}, {"", "", 2}, {"", "", 1},
         {"done4", "value4", 4}, {"done5", "value5", 5}});
    for (uint64_t id : {uint64_t{1}, uint64_t{2}, uint64_t{4}, uint64_t{5}}) {
      manager->add_ready_to_flush_tranc_id(id, TransactionState::OP_COMMITTED);
      manager->add_flushed_tranc_id(id);
    }
    ASSERT_EQ(manager->get_flushed_tranc_ids(), (std::set<uint64_t>{2, 4, 5}));
  }
  write_startup_wal(
      std::filesystem::path(test_dir) / "wal.0",
      {Record::createRecord(3), Record::putRecord(3, "needed3", "value3"),
       Record::commitRecord(3), Record::createRecord(4),
       Record::putRecord(4, "done4", "value4"), Record::commitRecord(4),
       Record::createRecord(5), Record::putRecord(5, "done5", "value5"),
       Record::commitRecord(5)});
  config.modify_lsm_per_mem_size_limit(0);
  config.modify_lsm_tol_mem_size_limit(0);

  {
    LSM db(test_dir);
    EXPECT_EQ(db.get("needed3"), std::make_optional(std::string("value3")));
    EXPECT_EQ(db.get("done4"), std::make_optional(std::string("value4")));
    EXPECT_EQ(db.get("done5"), std::make_optional(std::string("value5")));
  }
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), 5u);
  size_t copies4 = 0;
  size_t copies5 = 0;
  for (const auto &[sst_id, sst] : engine->ssts) {
    for (auto it = sst->begin(0, true); it.is_valid(); ++it) {
      if (it->first == "done4")
        ++copies4;
      if (it->first == "done5")
        ++copies5;
    }
  }
  EXPECT_EQ(copies4, 1u);
  EXPECT_EQ(copies5, 1u);
}

TEST_F(LSMTest, Recover) {
  {
    LSM lsm(test_dir);

    lsm.put("xxx  ", "yyy");
    auto tran_ctx = lsm.begin_tran(IsolationLevel::REPEATABLE_READ);

    for (int i = 0; i < 100; i++) {
      std::ostringstream oss_key;
      std::ostringstream oss_value;
      oss_key << "key" << std::setw(2) << std::setfill('0') << i;
      oss_value << "value" << std::setw(2) << std::setfill('0') << i;
      std::string key = oss_key.str();
      std::string value = oss_value.str();

      tran_ctx->put(key, value);
    }

    // 让这 100 次写入只留在 WAL 中，验证重开后能恢复全部数据。
    ASSERT_TRUE(TxAccess::commit_for_recovery_test(*tran_ctx));
  }
  {
    LSM lsm(test_dir);

    for (int i = 0; i < 100; i++) {
      std::ostringstream oss_key;
      std::ostringstream oss_value;
      oss_key << "key" << std::setw(2) << std::setfill('0') << i;
      oss_value << "value" << std::setw(2) << std::setfill('0') << i;
      std::string key = oss_key.str();
      std::string value = oss_value.str();

      EXPECT_EQ(lsm.get(key).value(), value);
    }
  }
}

TEST_F(LSMTest, BigPersistence) {
  std::unordered_map<std::string, std::string> kvs;
  int num = 2000000;
  {
    LSM lsm(test_dir);
    for (int i = 0; i <= num; ++i) {
      std::string key = "key" + std::to_string(i);
      std::string value = "value" + std::to_string(i);
      lsm.put(key, value);
      kvs[key] = value;
      if (i % 400000 == 0 && i != 0) {
        std::cout << "lsm put key at i = " << i << "......" << std::endl;
      }
      // 删除之前被10整除的key
      if (i % 10 == 0 && i != 0) {
        std::string del_key = "key" + std::to_string(i - 10);
        lsm.remove(del_key);
        kvs.erase(del_key);
      }
    }
  } // LSM destructor called here

  // Create new LSM instance
  LSM lsm(test_dir);
  for (int i = 0; i <= num; ++i) {
    std::string key = "key" + std::to_string(i);
    if (i % 400000 == 0 && i != 0) {
      std::cout << "lsm get key at i = " << i << "......" << std::endl;
    }
    if (kvs.find(key) != kvs.end()) {
      EXPECT_EQ(lsm.get(key).value(), kvs[key]);
    } else {
      EXPECT_EQ(lsm.get(key).has_value(), false);
    }
  }
}

// 伪随机，打乱vector
void random_change_vector(std::vector<int> &a) {
  std::vector<int> pri{3, 5, 7, 11, 13};
  int pri_pos = 0;
  int swap_cnt = (std::min)((int)a.size(), 50000);
  for (int i = 0; i < swap_cnt; i++) {
    int x1 = ((i * pri[pri_pos] + i * i + 19) % (a.size()));
    int x2 = ((i * i * pri[(pri_pos + 1) % 5] * pri[(pri_pos + 1) % 5] + i * i +
               31) %
              (a.size()));
    std::swap(a[x1], a[x2]);
  }
}

TEST_F(LSMTest, BigPersistence2) {
  // 固定num的后一半会被删除
  int num = 1000000;
  std::vector<int> idx1, idx2;
  idx1.reserve(num / 2 + 1), idx2.reserve(num / 2 + 1);

  for (int i = 0; i <= num; ++i) {
    if (i <= num / 2)
      idx1.push_back(i);
    else
      idx2.push_back(i);
  }

  random_change_vector(idx1);
  {
    LSM lsm(test_dir);
    for (int i : idx1) {
      std::string key = "key" + std::to_string(i);
      std::string value = "value" + std::to_string(i);
      lsm.put(key, value);
    }
    for (int i : idx2) {
      std::string key = "key" + std::to_string(i);
      std::string value = "value" + std::to_string(i);
      lsm.put(key, value);
    }
    random_change_vector(idx2);
    for (int i : idx2) {
      std::string key = "key" + std::to_string(i);
      lsm.remove(key);
    }
  } // LSM destructor called here

  // Create new LSM instance
  LSM lsm(test_dir);
  for (int i = 0; i <= num; ++i) {
    std::string key = "key" + std::to_string(i);
    if (i <= num / 2) {
      ASSERT_EQ(lsm.get(key).has_value(), true);
      ASSERT_EQ(lsm.get(key).value(),
                (std::string) "value" + std::to_string(i));
    } else {
      ASSERT_EQ(lsm.get(key).has_value(), false);
    }
  }
}

TEST_F(LSMTest, SmallConfigLargeDataPersistent) {
  setNoClear();

  auto &&config = const_cast<TomlConfig &>(TomlConfig::getInstance());
  // 手动设置，把size都调小一些
  config.modify_lsm_tol_mem_size_limit(98304);

  config.modify_lsm_per_mem_size_limit(4096);
  config.modify_lsm_block_size(1024);

  // 固定num的后一半会被删除
  int num = 30000;
  std::vector<int> idx1, idx2;
  idx1.reserve(num / 2 + 1), idx2.reserve(num / 2 + 1);

  for (int i = 0; i <= num; ++i) {
    if (i <= num / 2)
      idx1.push_back(i);
    else
      idx2.push_back(i);
  }

  random_change_vector(idx1);
  {
    LSM lsm(test_dir);

    for (int i : idx1) {
      std::string key = "key" + std::to_string(i);
      std::string value = "value" + std::to_string(i);
      lsm.put(key, value);
    }
    for (int i : idx2) {
      std::string key = "key" + std::to_string(i);
      std::string value = "value" + std::to_string(i);
      lsm.put(key, value);
    }
    random_change_vector(idx2);
    for (int i : idx2) {
      std::string key = "key" + std::to_string(i);
      lsm.remove(key);
    }
  } // LSM destructor called here

  // Create new LSM instance
  LSM lsm(test_dir);
  for (int i = 0; i <= num; ++i) {
    std::string key = "key" + std::to_string(i);
    if (i <= num / 2) {
      ASSERT_EQ(lsm.get(key).has_value(), true);
      ASSERT_EQ(lsm.get(key).value(),
                (std::string) "value" + std::to_string(i));
    } else {
      ASSERT_EQ(lsm.get(key).has_value(), false);
    }
  }
}

// 目的：待刷盘登记清理后，回滚名单仍有效，不能让 SST 中的取消版本重新可见。
// 场景：5 已取消，6 已提交；登记 6 刷盘时会一并清理较小的回滚 ID 5。
//       再对 5 重复登记、清理，仍不得丢失其回滚身份。
TEST_F(LSMTest, TransactionEndRegistrationSurvivesFlushCleanup) {
  TranManager manager(test_dir);
  manager.add_ready_to_flush_tranc_id(5, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(6, TransactionState::OP_COMMITTED);
  manager.add_flushed_tranc_id(6);

  EXPECT_TRUE(manager.get_flushed_tranc_ids().contains(5));
  EXPECT_TRUE(manager.get_flushed_tranc_ids().contains(6));
  EXPECT_TRUE(manager.is_aborted(5));
  EXPECT_FALSE(manager.is_aborted(6));

  manager.add_ready_to_flush_tranc_id(5, TransactionState::ABORTED);
  manager.add_flushed_tranc_id(5);
  EXPECT_TRUE(manager.is_aborted(5));
  EXPECT_FALSE(manager.is_aborted(6));
}


// 目的：达到单表阈值会自动冻结，但没有达到总量阈值时不提前刷盘。
// 场景：小单表阈值、大总量阈值；随后显式刷盘，检查事务完成标记通知管理器。
TEST_F(TranCommitTest, FreezesTableAndRegistersBeforeFlush) {
  config->modify_lsm_per_mem_size_limit(128);
  auto context = make_context(5, engine, manager, IsolationLevel::REPEATABLE_READ);
  const std::string value(256, 'v');
  context.put("k", value);
  ASSERT_TRUE(context.commit());
  EXPECT_EQ(engine->memtable.get_cur_size(), 0u);
  EXPECT_GE(engine->memtable.get_frozen_size(), 128u);
  EXPECT_TRUE(engine->ssts.empty());
  EXPECT_FALSE(manager->get_flushed_tranc_ids().contains(5));
  engine->flush();
  EXPECT_EQ(engine->memtable.get_total_size(), 0u);
  EXPECT_TRUE(manager->get_flushed_tranc_ids().contains(5));
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(value, uint64_t{5})));
}


// 目的：刷盘通知只能结算目标事务及较小的已回滚事务，不能越过未刷盘的提交事务。
// 场景：1 已提交但未刷盘，2 已回滚，3 已提交且先刷盘；检查点应停在 0。
//       收到 1 的通知后推进到 3；更大的回滚事务 4 留待随后 5 的通知处理。
TEST_F(LSMTest, TransactionFlushRegistrationPreservesGaps) {
  TranManager manager(test_dir);
  manager.add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
  manager.add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(3, TransactionState::OP_COMMITTED);
  manager.add_ready_to_flush_tranc_id(4, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(5, TransactionState::OP_COMMITTED);

  manager.add_flushed_tranc_id(3);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{0, 2, 3}));
  EXPECT_EQ(manager.get_checkpoint_tranc_id(), 0u);
  EXPECT_EQ(manager.get_max_flushed_tranc_id(), 3u);

  manager.add_flushed_tranc_id(1);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
  EXPECT_EQ(manager.get_checkpoint_tranc_id(), 3u);
  EXPECT_TRUE(manager.is_aborted(2));
  EXPECT_TRUE(manager.is_aborted(4));

  manager.add_flushed_tranc_id(5);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{5}));
  EXPECT_EQ(manager.get_checkpoint_tranc_id(), 5u);
  EXPECT_EQ(manager.get_max_flushed_tranc_id(), 5u);
  EXPECT_TRUE(manager.is_aborted(2));
  EXPECT_TRUE(manager.is_aborted(4));
}

// 目的：重复结束登记或重复刷盘通知不能把已经推进的检查点拉回旧 ID。
// 场景：检查点已到 3，再登记 1 提交、2 回滚并重复通知；仍保持 3，随后可推进到 4。
TEST_F(LSMTest, TransactionFlushRegistrationDuplicatesKeepCheckpoint) {
  TranManager manager(test_dir);
  manager.add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
  manager.add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(3, TransactionState::OP_COMMITTED);
  manager.add_flushed_tranc_id(1);
  manager.add_flushed_tranc_id(3);
  ASSERT_EQ(manager.get_checkpoint_tranc_id(), 3u);

  manager.add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
  manager.add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
  manager.add_flushed_tranc_id(3);
  manager.add_flushed_tranc_id(1);
  manager.add_flushed_tranc_id(3);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
  EXPECT_EQ(manager.get_checkpoint_tranc_id(), 3u);
  EXPECT_TRUE(manager.is_aborted(2));

  manager.add_ready_to_flush_tranc_id(4, TransactionState::OP_COMMITTED);
  manager.add_flushed_tranc_id(4);
  EXPECT_EQ(manager.get_checkpoint_tranc_id(), 4u);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{4}));
}

// 目的：一批完成通知不能越过尚未刷盘的已提交事务，并继续正确结算回滚事务。
// 场景：最老表含事务 1/3/5 的标记，事务 2 的数据和标记仍在较新的表，4 已回滚。
// 预期：第一次刷盘返回 5，但检查点停在 1；刷出事务 2 后才推进到 5。
//       同时检查旧值被有效墓碑遮住、回滚名单保留，不依赖通知循环的具体写法。
TEST_F(LSMTest, EngineFlushBatchPreservesGapAndRollbackState) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  for (uint64_t id = 1; id <= 5; ++id) {
    ASSERT_EQ(manager->getNextTransactionId(), id);
    manager->add_ready_to_flush_tranc_id(
        id, id == 4 ? TransactionState::ABORTED
                    : TransactionState::OP_COMMITTED);
  }

  engine->memtable.put("K", "old", 1);
  engine->memtable.remove("K", 3);
  engine->memtable.put("Z", "live", 5);
  for (uint64_t id : {1u, 3u, 5u})
    engine->memtable.put("", "", id);
  engine->memtable.frozen_cur_table();

  // 较早分配 ID 的事务可以更晚写入不同的 key，其记录位于较新的内存表。
  engine->memtable.put("pending", "value-2", 2);
  engine->memtable.put("", "", 2);

  EXPECT_EQ(engine->flush(), 5u);
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), 1u);
  EXPECT_EQ(manager->get_flushed_tranc_ids(),
            (std::set<uint64_t>{1, 3, 4, 5}));
  EXPECT_TRUE(manager->is_aborted(4));
  EXPECT_GT(engine->memtable.get_total_size(), 0u);
  EXPECT_FALSE(engine->get("K", 0).has_value());
  EXPECT_EQ(engine->get("pending", 0),
            std::make_optional(std::make_pair(std::string("value-2"), uint64_t{2})));

  EXPECT_EQ(engine->flush(), 2u);
  EXPECT_EQ(engine->memtable.get_total_size(), 0u);
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), 5u);
  EXPECT_EQ(manager->get_flushed_tranc_ids(), (std::set<uint64_t>{5}));
  EXPECT_TRUE(manager->is_aborted(4));
}

// 目的：空管理器也保存下一个 ID 和初始检查点，直接采用固定布局，不写格式标识。
// 场景：首次创建后显式保存，检查固定的小端字节布局，不依赖尚未实现的读取函数。
TEST_F(LSMTest, TransactionStateFileWriteEncodesInitialState) {
  TranManager manager(test_dir);
  manager.write_tranc_id_file();
  auto file = FileObj::open(manager.get_tranc_id_file_path(), false);
  const auto bytes = file.read_to_slice(0, file.size());

  std::vector<uint8_t> expected(40, 0);
  expected[0] = 1; // nextTransactionId = 1
  expected[8] = 1; // flushed 集合只有初始检查点 0
  EXPECT_EQ(bytes, expected);
}

// 目的：保存四类状态，尤其不能在清理 ready 条目后漏掉独立回滚名单。
// 场景：2 回滚、3 先刷盘，1 未刷盘，4 回滚、5 提交仍待结算，6 仅分配 ID。
TEST_F(LSMTest, TransactionStateFileWriteKeepsPendingAndAbortedIds) {
  TranManager manager(test_dir);
  for (uint64_t id = 1; id <= 6; ++id) {
    ASSERT_EQ(manager.getNextTransactionId(), id);
  }
  manager.add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
  manager.add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(3, TransactionState::OP_COMMITTED);
  manager.add_flushed_tranc_id(3);
  manager.add_ready_to_flush_tranc_id(4, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(5, TransactionState::OP_COMMITTED);
  manager.write_tranc_id_file();

  auto file = FileObj::open(manager.get_tranc_id_file_path(), false);
  const auto bytes = file.read_to_slice(0, file.size());
  ASSERT_EQ(bytes.size(), 120u); // 32 字节固定字段 + 3 个 flushed + 3 对 ready + 2 个 aborted
  auto word = [&](size_t offset) {
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) {
      value |= uint64_t{bytes.at(offset + i)} << (8 * i);
    }
    return value;
  };
  EXPECT_EQ(word(0), 7u);
  EXPECT_EQ(word(8), 3u);
  EXPECT_EQ(word(16), 3u);
  EXPECT_EQ(word(24), 2u);
  EXPECT_EQ(word(32), 0u);
  EXPECT_EQ(word(40), 2u);
  EXPECT_EQ(word(48), 3u);
  EXPECT_EQ(word(56), 1u);
  EXPECT_EQ(word(64), 0u); // 0 = OP_COMMITTED
  EXPECT_EQ(word(72), 4u);
  EXPECT_EQ(word(80), 1u); // 1 = ABORTED
  EXPECT_EQ(word(88), 5u);
  EXPECT_EQ(word(96), 0u);
  EXPECT_EQ((std::set<uint64_t>{word(104), word(112)}),
            (std::set<uint64_t>{2, 4})); // unordered_set 不要求输出顺序
  EXPECT_EQ(manager.getNextTransactionId(), 7u); // 保存本身不消耗 ID
}

// 目的：重复保存时，较短的新内容不能残留上次文件末尾的旧记录。
// 场景：待处理集合清理、检查点压缩使文件由 96 字节缩到 48 字节。
TEST_F(LSMTest, TransactionStateFileWriteTruncatesOldTail) {
  TranManager manager(test_dir);
  for (int i = 0; i < 3; ++i) {
    manager.getNextTransactionId();
  }
  manager.add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
  manager.add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(3, TransactionState::OP_COMMITTED);
  manager.write_tranc_id_file();
  EXPECT_EQ(std::filesystem::file_size(manager.get_tranc_id_file_path()), 96u);

  manager.add_flushed_tranc_id(3);
  manager.add_flushed_tranc_id(1);
  manager.write_tranc_id_file();
  EXPECT_EQ(std::filesystem::file_size(manager.get_tranc_id_file_path()), 48u);
  auto first = FileObj::open(manager.get_tranc_id_file_path(), false);
  const auto expected = first.read_to_slice(0, first.size());
  first.close();
  manager.write_tranc_id_file();
  auto second = FileObj::open(manager.get_tranc_id_file_path(), false);
  EXPECT_EQ(second.read_to_slice(0, second.size()), expected);
}

// 目的：显式保存失败要报告异常，析构兜底保存失败不能让异常逃出析构函数。
// 场景：把状态文件路径替换为目录，制造真实的打开失败；不依赖文件权限或 /dev/full。
TEST_F(LSMTest, TransactionStateFileWriteReportsFailureWithoutTerminating) {
  auto manager = std::make_unique<TranManager>(test_dir);
  const auto path = manager->get_tranc_id_file_path();
  ASSERT_TRUE(std::filesystem::remove(path));
  ASSERT_TRUE(std::filesystem::create_directory(path));
  EXPECT_THROW(manager->write_tranc_id_file(), std::runtime_error);
  manager.reset(); // 路径仍不可写，析构应记录失败并正常返回。
}

namespace {
// 按已约定的固定布局准备输入文件，读取测试不依赖业务写入函数。
std::vector<uint8_t> transaction_state_bytes(const std::vector<uint64_t> &words) {
  std::vector<uint8_t> bytes;
  for (uint64_t word : words) {
    for (unsigned shift = 0; shift < 64; shift += 8) {
      bytes.push_back(static_cast<uint8_t>((word >> shift) & 0xffu));
    }
  }
  return bytes;
}

void replace_transaction_state_file(const std::string &path,
                                    std::vector<uint8_t> bytes) {
  auto file = FileObj::open(path, true);
  if (!bytes.empty()) {
    ASSERT_TRUE(file.write(0, bytes));
  }
  ASSERT_TRUE(file.sync());
}
} // namespace

// 目的：恢复四类状态，特别是 ready 的状态值和已被 ready 清理的回滚 ID。
// 场景：文件记录 next=7，flushed={0,2,3}，ready={1提交,4回滚,5提交}，abort={2,4}。
// 恢复后通知 3 不得跨过未刷盘的 1；通知 1、5 后检查点应分别到 3、5。
TEST_F(LSMTest, TransactionStateFileReadRestoresPendingAndAbortedIds) {
  TranManager manager(test_dir);
  replace_transaction_state_file(manager.get_tranc_id_file_path(),
      transaction_state_bytes({7, 3, 3, 2, 0, 2, 3, 1, 0, 4, 1, 5, 0, 2, 4}));

  manager.read_tranc_id_file();
  EXPECT_EQ(manager.getNextTransactionId(), 7u);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{0, 2, 3}));
  EXPECT_TRUE(manager.is_aborted(2));
  EXPECT_TRUE(manager.is_aborted(4));
  EXPECT_FALSE(manager.is_aborted(5));

  manager.add_flushed_tranc_id(3);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{0, 2, 3}));
  manager.add_flushed_tranc_id(1);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
  manager.add_flushed_tranc_id(5);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{5}));
  EXPECT_TRUE(manager.is_aborted(2));
  EXPECT_TRUE(manager.is_aborted(4));
}

// 目的：重复加载应使用文件里的完整状态，不能把它追加到旧容器中。
// 场景：管理器原有 ready 4 和回滚 1；文件只有检查点 3、待处理回滚 6。
// 再次加载前加入回滚 8，重读同一文件后 1、8 都应消失，ready 4 也不应残留。
TEST_F(LSMTest, TransactionStateFileReadReplacesStateOnRepeatedLoads) {
  TranManager manager(test_dir);
  manager.add_ready_to_flush_tranc_id(1, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(4, TransactionState::OP_COMMITTED);
  replace_transaction_state_file(manager.get_tranc_id_file_path(),
      transaction_state_bytes({9, 1, 1, 1, 3, 6, 1, 6}));

  for (int attempt = 0; attempt < 2; ++attempt) {
    SCOPED_TRACE(attempt);
    manager.read_tranc_id_file();
    EXPECT_EQ(manager.getNextTransactionId(), 9u);
    EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
    EXPECT_FALSE(manager.is_aborted(1));
    EXPECT_FALSE(manager.is_aborted(8));
    EXPECT_TRUE(manager.is_aborted(6));
    manager.add_flushed_tranc_id(4);
    EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
    if (attempt == 0) {
      manager.add_ready_to_flush_tranc_id(8, TransactionState::ABORTED);
    }
  }
}

// 目的：读取完整的 64 位 ID，不能只取低 32 位或把高低字节读反。
// 场景：八个字节各不相同，固定小端文件恢复后应得到原来的大整数。
TEST_F(LSMTest, TransactionStateFileReadPreserves64BitId) {
  TranManager manager(test_dir);
  constexpr uint64_t next_id = 0x0102030405060708ULL;
  replace_transaction_state_file(manager.get_tranc_id_file_path(),
      transaction_state_bytes({next_id, 1, 0, 0, 0}));
  manager.read_tranc_id_file();
  EXPECT_EQ(manager.getNextTransactionId(), next_id);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{0}));
}

// 目的：拒绝截断、尾部残留和不合理数量，避免越界、数量计算溢出或静默重置。
// 场景：空文件、不完整字段、计数与实际字节数不匹配、空检查点、零 next ID。
TEST_F(LSMTest, TransactionStateFileReadRejectsInvalidLengthsAndCounts) {
  TranManager manager(test_dir);
  auto truncated = transaction_state_bytes({1, 1, 0, 0, 0});
  truncated.pop_back();
  auto extra_byte = transaction_state_bytes({1, 1, 0, 0, 0});
  extra_byte.push_back(0);
  const uint64_t huge = std::numeric_limits<uint64_t>::max();
  const std::vector<std::vector<uint8_t>> cases{
      {}, std::vector<uint8_t>(31, 0), truncated, extra_byte,
      transaction_state_bytes({1, 1, 0, 0, 0, 9}),
      transaction_state_bytes({0, 1, 0, 0, 0}),
      transaction_state_bytes({1, 0, 0, 0}),
      transaction_state_bytes({1, huge, 0, 0, 0}),
      transaction_state_bytes({1, 1, huge, 0, 0}),
      transaction_state_bytes({1, 1, 0, huge, 0})};
  for (size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(i);
    replace_transaction_state_file(manager.get_tranc_id_file_path(), cases[i]);
    EXPECT_THROW(manager.read_tranc_id_file(), std::runtime_error);
  }
}

// 目的：拒绝不符合当前编码约定的条目，避免容器自动去重掩盖损坏内容。
// 场景：flushed/ready 重复或降序、aborted 重复、ready 使用未定义的状态编码。
TEST_F(LSMTest, TransactionStateFileReadRejectsInvalidEntries) {
  TranManager manager(test_dir);
  const std::vector<std::vector<uint64_t>> cases{
      {8, 2, 0, 0, 1, 1},
      {8, 2, 0, 0, 3, 1},
      {8, 1, 2, 0, 0, 2, 0, 2, 0},
      {8, 1, 2, 0, 0, 3, 0, 2, 0},
      {8, 1, 0, 2, 0, 2, 2},
      {8, 1, 1, 0, 0, 2, 2}};
  for (size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(i);
    replace_transaction_state_file(manager.get_tranc_id_file_path(),
                                    transaction_state_bytes(cases[i]));
    EXPECT_THROW(manager.read_tranc_id_file(), std::runtime_error);
  }
}

// 目的：即使读到文件末尾才发现错误，也必须完整保留原先的管理器状态。
// 场景：新文件前半段合法，最后两个回滚 ID 重复；不能留下新 ID 或一半新容器。
TEST_F(LSMTest, TransactionStateFileReadFailurePreservesExistingState) {
  TranManager manager(test_dir);
  for (uint64_t id = 1; id <= 6; ++id) {
    ASSERT_EQ(manager.getNextTransactionId(), id);
  }
  manager.add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
  manager.add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
  manager.add_ready_to_flush_tranc_id(3, TransactionState::OP_COMMITTED);
  manager.add_flushed_tranc_id(3);
  replace_transaction_state_file(manager.get_tranc_id_file_path(),
      transaction_state_bytes({99, 1, 0, 2, 8, 10, 10}));

  EXPECT_THROW(manager.read_tranc_id_file(), std::runtime_error);
  EXPECT_EQ(manager.getNextTransactionId(), 7u);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{0, 2, 3}));
  EXPECT_TRUE(manager.is_aborted(2));
  EXPECT_FALSE(manager.is_aborted(10));
  manager.add_flushed_tranc_id(1);
  EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
}

// 目的：首次构造得到 ID 从 1 开始、检查点为 0、回滚名单为空的状态。
// 场景：调用方已经创建数据目录，但目录里还没有 tranc_id 文件。
TEST_F(LSMTest, TransactionManagerStartupInitializesFreshState) {
  TranManager manager(test_dir);
  EXPECT_TRUE(std::filesystem::exists(manager.get_tranc_id_file_path()));
  ASSERT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{0}));
  EXPECT_EQ(manager.get_checkpoint_tranc_id(), 0u);
  EXPECT_EQ(manager.get_max_flushed_tranc_id(), 0u);
  EXPECT_FALSE(manager.is_aborted(1));
  EXPECT_EQ(manager.getNextTransactionId(), 1u);
  EXPECT_EQ(manager.getNextTransactionId(), 2u);
}

// 目的：正常析构保存、再次构造恢复，串起写入与读取，验证多次重启的 ID 延续。
// 场景：首次关闭保留乱序刷盘缺口、待处理状态、已清理 ready 的回滚 ID；
// 第二次启动补齐刷盘登记，再关闭并启动，检查点和回滚名单仍然正确。
TEST_F(LSMTest, TransactionManagerStartupResumesStateAfterNormalClose) {
  {
    TranManager manager(test_dir);
    for (uint64_t id = 1; id <= 6; ++id) {
      ASSERT_EQ(manager.getNextTransactionId(), id);
    }
    manager.add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
    manager.add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
    manager.add_ready_to_flush_tranc_id(3, TransactionState::OP_COMMITTED);
    manager.add_flushed_tranc_id(3);
    manager.add_ready_to_flush_tranc_id(4, TransactionState::ABORTED);
    manager.add_ready_to_flush_tranc_id(5, TransactionState::OP_COMMITTED);
  }
  {
    TranManager manager(test_dir);
    EXPECT_EQ(manager.getNextTransactionId(), 7u);
    EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{0, 2, 3}));
    EXPECT_TRUE(manager.is_aborted(2));
    EXPECT_TRUE(manager.is_aborted(4));
    EXPECT_FALSE(manager.is_aborted(5));
    manager.add_flushed_tranc_id(1);
    EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
    manager.add_flushed_tranc_id(5);
    EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{5}));
  }
  {
    TranManager manager(test_dir);
    EXPECT_EQ(manager.getNextTransactionId(), 8u);
    EXPECT_EQ(manager.get_flushed_tranc_ids(), (std::set<uint64_t>{5}));
    EXPECT_TRUE(manager.is_aborted(2));
    EXPECT_TRUE(manager.is_aborted(4));
  }
}

// 目的：已有文件读取失败必须使构造失败，不能当作新库并覆盖原文件。
// 场景：文件为空、被截断，或完整长度中含非法状态码；失败后原字节保持不变。
TEST_F(LSMTest, TransactionManagerStartupRejectsInvalidFileWithoutOverwriting) {
  const auto path = (std::filesystem::path(test_dir) / "tranc_id").string();
  auto truncated = transaction_state_bytes({1, 1, 0, 0, 0});
  truncated.pop_back();
  const std::vector<std::vector<uint8_t>> cases{
      {}, truncated, transaction_state_bytes({3, 1, 1, 0, 0, 2, 9})};
  for (size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(i);
    replace_transaction_state_file(path, cases[i]);
    EXPECT_THROW((void)std::make_unique<TranManager>(test_dir),
                 std::runtime_error);
    auto file = FileObj::open(path, false);
    EXPECT_EQ(file.read_to_slice(0, file.size()), cases[i]);
  }
}

// 目的：回滚 ID 即使已经从 ready 清理，重启后第一次 SST 查询也必须排除该版本。
// 场景：直接构建含“修改／删除／新增”三个回滚版本的 SST，正常关闭后重新加载。
// 本用例只验证状态恢复与查询接通；真实事务提交、刷盘及 compaction 链路在阶段④验收。
TEST_F(LSMTest, TransactionManagerStartupRestoresRollbackForSstRecords) {
  {
    auto engine = std::make_shared<LSMEngine>(test_dir);
    auto manager = bind_test_manager(engine);
    for (uint64_t id = 1; id <= 3; ++id) {
      ASSERT_EQ(manager->getNextTransactionId(), id);
    }
    add_sst_for_point_query(engine, 0, 1,
        {{"deleted", "", 2}, {"deleted", "old_deleted", 1},
         {"inserted", "new", 2},
         {"updated", "new", 2}, {"updated", "old_updated", 1}});
    manager->add_ready_to_flush_tranc_id(1, TransactionState::OP_COMMITTED);
    manager->add_ready_to_flush_tranc_id(2, TransactionState::ABORTED);
    manager->add_ready_to_flush_tranc_id(3, TransactionState::OP_COMMITTED);
    manager->add_flushed_tranc_id(1);
    manager->add_flushed_tranc_id(3);
    EXPECT_EQ(manager->get_flushed_tranc_ids(), (std::set<uint64_t>{3}));
  }
  {
    auto engine = std::make_shared<LSMEngine>(test_dir);
    auto manager = bind_test_manager(engine);
    EXPECT_TRUE(manager->is_aborted(2));
    EXPECT_EQ(manager->getNextTransactionId(), 4u);
    const auto updated = engine->get("updated", 0);
    ASSERT_TRUE(updated.has_value());
    EXPECT_EQ(updated->first, "old_updated");
    EXPECT_EQ(updated->second, 1u);
    const auto deleted = engine->get("deleted", 0);
    ASSERT_TRUE(deleted.has_value());
    EXPECT_EQ(deleted->first, "old_deleted");
    EXPECT_EQ(deleted->second, 1u);
    EXPECT_FALSE(engine->get("inserted", 0).has_value());
  }
}

// 目的：begin 返回后，惰性遍历的回调仍持有管理器；销毁迭代器后不形成引用环。
// 场景：L1 有两张 SST，遍历 a 后才进入 b；调用方清空管理器指针，仍须跳过 b@9。
TEST_F(LSMTest, EngineBeginKeepsManagerForLazySstReads) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  manager->add_ready_to_flush_tranc_id(9, TransactionState::ABORTED);
  add_sst_for_point_query(engine, 1, 1, {{"a", "a3", 3}});
  add_sst_for_point_query(engine, 1, 2, {{"b", "", 9}, {"b", "b5", 5}});
  std::weak_ptr<TranManager> weak = manager;
  {
    auto it = engine->begin(0);
    manager.reset();
    EXPECT_FALSE(weak.expired());
    expect_mvcc_records(it, {{"a", "a3", 3}, {"b", "b5", 5}});
  }
  EXPECT_TRUE(weak.expired());
}

// 目的：公开 get 必须有有效管理器，不能把丢失的回滚名单当作空名单。
// 场景：未绑定时拒绝查询；绑定后过滤 SST 中的取消版本；管理器销毁后再次拒绝。
//       空库和缺失 key 也不能绕过依赖检查，正常绑定不要求先调用 begin_tran。
TEST_F(LSMTest, EngineGetRequiresLiveManager) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  EXPECT_THROW(engine->get("missing", 0), std::runtime_error);
  EXPECT_THROW(engine->get("missing", 0, true), std::runtime_error);
  engine->put("disk", "old", 3);
  engine->put("disk", "cancelled", 5);
  engine->flush();
  engine->put("memory", "current", 7);
  for (const auto &key : {"disk", "memory", "missing"}) {
    EXPECT_THROW(engine->get(key, 0), std::runtime_error);
    EXPECT_THROW(engine->get(key, 0, true), std::runtime_error);
  }

  auto manager = bind_test_manager(engine);
  manager->add_ready_to_flush_tranc_id(5, TransactionState::ABORTED);
  EXPECT_EQ(engine->get("disk", 0), std::make_optional(
                std::make_pair(std::string("old"), uint64_t{3})));
  EXPECT_EQ(engine->get("memory", 0), std::make_optional(
                std::make_pair(std::string("current"), uint64_t{7})));
  EXPECT_FALSE(engine->get("missing", 0));

  manager.reset();
  ASSERT_TRUE(engine->tran_manager.expired());
  for (const auto &key : {"disk", "memory", "missing"}) {
    EXPECT_THROW(engine->get(key, 0), std::runtime_error);
    EXPECT_THROW(engine->get(key, 0, true), std::runtime_error);
  }
}

// 目的：公开谓词查询需要有效管理器，并能区分空库、有效删除和全部取消的范围。
// 场景：k@9 已取消、k@6 为有效墓碑、k@3 为旧值；上限 0 无结果，上限 5 可见旧值。
TEST_F(LSMTest, EnginePredicateRequiresLiveManagerAndHandlesEmptyRanges) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto all = [](const std::string &) { return 0; };
  EXPECT_THROW((void)engine->lsm_iters_monotony_predicate(0, all), std::runtime_error);
  auto manager = bind_test_manager(engine);
  EXPECT_FALSE(engine->lsm_iters_monotony_predicate(0, all));
  engine->memtable.put("k", "old", 3);
  engine->memtable.put("k", "", 6);
  engine->memtable.put("k", "cancelled", 9);
  engine->memtable.put("x", "cancelled", 9);
  manager->add_ready_to_flush_tranc_id(9, TransactionState::ABORTED);
  EXPECT_FALSE(engine->lsm_iters_monotony_predicate(0, all));
  auto historical = engine->lsm_iters_monotony_predicate(5, all);
  ASSERT_TRUE(historical);
  expect_mvcc_records(historical->first, {{"k", "old", 3}});
  EXPECT_FALSE(engine->lsm_iters_monotony_predicate(
      0, [](const std::string &key) { return -key.compare("x"); }));
  EXPECT_FALSE(engine->lsm_iters_monotony_predicate(
      0, [](const std::string &key) { return -key.compare("missing"); }));
  manager.reset();
  EXPECT_THROW((void)engine->lsm_iters_monotony_predicate(0, all), std::runtime_error);
}

// 目的：前缀范围跨 MemTable/L0/L1 过滤回滚版本，并保留有效墓碑参与归并。
// 场景：p/a 的内存新值取消，p/b 的 L0 墓碑取消，p/c 的 L1 墓碑取消；
// p/k 的有效 L0 墓碑必须遮住 L1 旧值，取消的 p/z 之后的 q/d 不能越界进入结果。
TEST_F(LSMTest, EnginePredicateRollbackMergesBoundedRange) {
  auto engine = std::make_shared<LSMEngine>(test_dir);
  auto manager = bind_test_manager(engine);
  manager->add_ready_to_flush_tranc_id(9, TransactionState::ABORTED);
  add_sst_for_point_query(engine, 0, 1, {{"p/b", "b5", 5}, {"p/k", "k5", 5}});
  add_sst_for_point_query(engine, 0, 2, {{"p/b", "", 9}, {"p/k", "", 7}});
  add_sst_for_point_query(engine, 1, 3,
      {{"p/c", "", 9}, {"p/c", "c4", 4}, {"p/k", "k3", 3},
       {"p/z", "cancelled", 9}, {"q/d", "outside", 4}});
  engine->memtable.put("", "", 9);
  engine->memtable.put("a-before", "outside", 3);
  engine->memtable.put("p/a", "a3", 3);
  engine->memtable.put("p/a", "cancelled", 9);
  engine->memtable.put("z-after", "outside", 3);
  for (uint64_t read_id : {0, 6, 10}) {
    SCOPED_TRACE(read_id);
    auto range = engine->lsm_iters_monotony_predicate(
        read_id, [](const std::string &key) { return -key.compare(0, 2, "p/"); });
    ASSERT_TRUE(range);
    std::vector<MvccRecord> expected = {
        {"p/a", "a3", 3}, {"p/b", "b5", 5}, {"p/c", "c4", 4}};
    if (read_id == 6) expected.emplace_back("p/k", "k5", 5);
    expect_mvcc_records(range->first, expected);
    EXPECT_TRUE(range->first == range->second);
    for (const auto &[key, value, version] : expected) {
      EXPECT_EQ(engine->get(key, read_id), std::make_optional(std::make_pair(value, version)));
    }
  }
}

// 目的：真实 abort 后，新增/修改/删除均不可见，有效的旧墓碑仍应阻止旧值复活。
// 场景：同一批记录先在活跃表查询，再冻结、刷入 SST；每一步都核对值和真实版本。
TEST_F(EngineGetRollbackTest, ValuesAndTombstonesStayFilteredAcrossFreezeAndFlush) {
  engine->put("updated", "old", 3);
  engine->put("restored", "keep", 3);
  engine->put("deleted", "ancient", 1);
  engine->remove("deleted", 3);
  auto context = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  context.put("updated", "first");
  context.put("updated", "last");
  context.remove("restored");
  context.put("added", "new");
  context.put("deleted", "cancelled-resurrection");
  ASSERT_TRUE(context.abort());

  for (int phase = 0; phase < 3; ++phase) {
    SCOPED_TRACE(phase); // 0：活跃表；1：冻结表；2：SST。
    if (phase == 1) {
      engine->memtable.frozen_cur_table();
      ASSERT_EQ(engine->memtable.get_cur_size(), 0u);
      ASSERT_GT(engine->memtable.get_frozen_size(), 0u);
    } else if (phase == 2) {
      engine->flush();
      ASSERT_EQ(engine->memtable.get_total_size(), 0u);
      ASSERT_FALSE(engine->ssts.empty());
    }
    for (uint64_t read_id : {uint64_t{0}, uint64_t{3}, uint64_t{5}}) {
      SCOPED_TRACE(read_id);
      EXPECT_EQ(engine->get("updated", read_id), std::make_optional(
                    std::make_pair(std::string("old"), uint64_t{3})));
      EXPECT_EQ(engine->get("restored", read_id), std::make_optional(
                    std::make_pair(std::string("keep"), uint64_t{3})));
      EXPECT_FALSE(engine->get("deleted", read_id));
      EXPECT_FALSE(engine->get("added", read_id));
      EXPECT_FALSE(engine->get("missing", read_id));
      // 同一状态从公开遍历入口读取，也应隐藏取消记录及有效墓碑。
      // 迭代器在本轮结束时销毁，下一阶段冻结/刷盘前已经释放 SST 读锁。
      auto it = engine->begin(read_id);
      expect_mvcc_records(it, {{"restored", "keep", 3}, {"updated", "old", 3}});
    }
    EXPECT_FALSE(engine->get("updated", 2));
    EXPECT_EQ(engine->get("deleted", 2), std::make_optional(
                  std::make_pair(std::string("ancient"), uint64_t{1})));
    // 上面的 Level 迭代器已销毁、读锁已释放，再独立验证谓词查询。
    for (uint64_t read_id : {uint64_t{0}, uint64_t{3}, uint64_t{5}}) {
      auto range = engine->lsm_iters_monotony_predicate(
          read_id, [](const std::string &) { return 0; });
      ASSERT_TRUE(range);
      expect_mvcc_records(range->first,
          {{"restored", "keep", 3}, {"updated", "old", 3}});
    }
  }
}

// 目的：回滚过滤不改变 compaction 的全版本保留，整理后仍能找到有效旧值。
// 场景：事务 5 的更新、删除、新增已刷盘后 abort，再通过正常 flush 触发 L0→L1。
// 核对点查、前缀查询及物理版本，避免仅查询正确却把历史记录悄悄丢弃。
TEST_F(EngineGetRollbackTest, RangeRollbackSurvivesActualCompaction) {
  engine->put("p/k", "old", 3);
  engine->put("p/revive", "keep", 3);
  engine->put("p/tomb", "ancient", 1);
  engine->remove("p/tomb", 3);
  engine->flush();
  auto context = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  context.put("p/k", "cancelled");
  context.remove("p/revive");
  context.put("p/new", "cancelled");
  context.put("p/tomb", "cancelled-resurrection");
  engine->flush();
  ASSERT_TRUE(context.abort());

  auto check_range = [&] {
    for (uint64_t read_id : {0, 3, 5}) {
      auto range = engine->lsm_iters_monotony_predicate(
          read_id, [](const std::string &key) { return -key.compare(0, 2, "p/"); });
      ASSERT_TRUE(range);
      expect_mvcc_records(range->first, {{"p/k", "old", 3}, {"p/revive", "keep", 3}});
      EXPECT_FALSE(engine->get("p/new", read_id));
      EXPECT_FALSE(engine->get("p/tomb", read_id));
      EXPECT_EQ(engine->get("p/k", read_id), std::make_optional(
          std::make_pair(std::string("old"), uint64_t{3})));
    }
  };
  EXPECT_EQ(physical_versions(*engine, "p/k"), (std::vector<uint64_t>{3, 5}));
  check_range();
  const int ratio = TomlConfig::getInstance().getLsmSstLevelRatio();
  ASSERT_GE(ratio, 2);
  for (int i = 0; i < ratio; ++i) {
    engine->put("zz-filler-" + std::to_string(i), "v", 100 + i);
    engine->flush();
  }
  ASSERT_FALSE(engine->level_sst_ids[1].empty());
  check_range();

  EXPECT_EQ(physical_versions(*engine, "p/k"), (std::vector<uint64_t>{3}));
}

// 目的：内存与磁盘都过滤后，再按真实版本比较；同版本仍优先内存来源。
// 场景：取消 L0 的 11 和内存的 9，L1 的 7 胜过内存的 3；另检查两个 5
//       中内存的普通值/墓碑分别胜出，防止过滤接入改变原有来源优先级。
TEST_F(EngineGetRollbackTest, ComparesFilteredMemoryAndDiskCandidates) {
  add_sst_for_point_query(engine, 1, 10,
      {{"deleted", "", 7}, {"equal_deleted", "disk5", 5},
       {"equal_kept", "", 5}, {"k", "disk7", 7},
       {"restored", "disk7", 7}});
  auto disk_cancel = make_context(
      11, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  for (const auto &key : {"deleted", "equal_deleted", "equal_kept", "k",
                          "restored"}) {
    disk_cancel.put(key, "cancelled-disk");
  }
  engine->flush();
  engine->put("k", "memory3", 3);
  engine->put("deleted", "memory3", 3);
  engine->remove("restored", 3);
  engine->put("equal_kept", "memory5", 5);
  engine->remove("equal_deleted", 5);
  auto memory_cancel = make_context(
      9, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  for (const auto &key : {"deleted", "equal_deleted", "equal_kept", "k"}) {
    memory_cancel.put(key, "cancelled-memory");
  }
  memory_cancel.remove("restored");
  ASSERT_TRUE(disk_cancel.abort());
  ASSERT_TRUE(memory_cancel.abort());

  for (uint64_t read_id : {uint64_t{0}, uint64_t{7}, uint64_t{11}}) {
    SCOPED_TRACE(read_id);
    for (const auto &key : {"k", "restored"}) {
      EXPECT_EQ(engine->get(key, read_id), std::make_optional(
                    std::make_pair(std::string("disk7"), uint64_t{7})));
    }
    EXPECT_FALSE(engine->get("deleted", read_id));
    EXPECT_FALSE(engine->get("equal_deleted", read_id));
    EXPECT_EQ(engine->get("equal_kept", read_id), std::make_optional(
                  std::make_pair(std::string("memory5"), uint64_t{5})));
    // 批量入口也要遵守相同的跨来源版本和同版本来源优先级。
    const std::vector<std::string> keys = {
        "equal_kept", "deleted", "k", "equal_deleted", "restored", "k"};
    const auto results = engine->get_batch(keys, read_id);
    ASSERT_EQ(results.size(), keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
      EXPECT_EQ(results[i].first, keys[i]);
      EXPECT_EQ(results[i].second, engine->get(keys[i], read_id));
    }
    // 公开 begin 也要同时过滤内存和 L0 的取消版本，再与 L1 比较。
    auto it = engine->begin(read_id);
    expect_mvcc_records(it, {{"equal_kept", "memory5", 5},
                             {"k", "disk7", 7}, {"restored", "disk7", 7}});
  }
  EXPECT_EQ(engine->get("k", 6), std::make_optional(
                std::make_pair(std::string("memory3"), uint64_t{3})));
  EXPECT_FALSE(engine->get("k", 2));
}

// 目的：每次独立查询都重新检查回滚名单，连续取消后能继续向旧版本查找。
// 场景：SST 中 k@3、冻结表中 k@5、活跃表中 k@7；依次取消 7 和 5，
//       最新结果应按 7→5→3 变化，历史查询也必须跳过已经取消的版本。
TEST_F(EngineGetRollbackTest, RechecksCancellationOnEachQuery) {
  engine->put("k", "base", 3);
  engine->flush();
  auto first = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  first.put("k", "first");
  engine->memtable.frozen_cur_table();
  auto second = make_context(7, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  second.put("k", "second");
  EXPECT_EQ(engine->get("k", 0), std::make_optional(
                std::make_pair(std::string("second"), uint64_t{7})));

  ASSERT_TRUE(second.abort());
  EXPECT_EQ(engine->get("k", 0), std::make_optional(
                std::make_pair(std::string("first"), uint64_t{5})));
  ASSERT_TRUE(first.abort());
  for (uint64_t read_id : {uint64_t{0}, uint64_t{5}, uint64_t{7}}) {
    EXPECT_EQ(engine->get("k", read_id), std::make_optional(
                  std::make_pair(std::string("base"), uint64_t{3})));
  }
  EXPECT_FALSE(engine->get("k", 2));
  // 取消只影响可见性，未传回调的底层查询仍能看到物理版本 7。
  EXPECT_EQ(engine->memtable.get_record("k", 0), std::make_optional(
                std::make_pair(std::string("second"), uint64_t{7})));
}

// 目的：批量查询过滤取消值/墓碑后返回有效旧版本，并保持顺序、重复 key 和缺失项。
// 场景：有效旧版本位于 SST，内存中事务 5 和 7 连续被取消；随后冻结、刷盘，
//       各阶段的批量结果都应符合明确预期，并与逐条 get 一致。
TEST_F(EngineGetRollbackTest, BatchKeepsOrderDuplicatesAndHistoricalVersions) {
  engine->put("k", "old", 3);
  engine->put("restored", "keep", 3);
  engine->put("deleted", "ancient", 1);
  engine->remove("deleted", 3);
  engine->flush();

  auto first = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  first.put("k", "cancelled5");
  first.remove("restored");
  first.put("deleted", "cancelled-resurrection");
  first.put("added", "cancelled-new");
  ASSERT_TRUE(first.abort());
  auto second = make_context(7, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  second.put("k", "cancelled7");
  ASSERT_TRUE(second.abort());

  const std::vector<std::string> keys = {
      "restored", "k", "added", "deleted", "missing", "k"};
  for (int phase = 0; phase < 3; ++phase) {
    SCOPED_TRACE(phase); // 0：取消记录在活跃表；1：冻结表；2：SST。
    if (phase == 1) {
      engine->memtable.frozen_cur_table();
      ASSERT_EQ(engine->memtable.get_cur_size(), 0u);
      ASSERT_GT(engine->memtable.get_frozen_size(), 0u);
    } else if (phase == 2) {
      engine->flush();
      ASSERT_EQ(engine->memtable.get_total_size(), 0u);
    }
    for (uint64_t read_id : {uint64_t{0}, uint64_t{2}, uint64_t{5}, uint64_t{7}}) {
      SCOPED_TRACE(read_id);
      auto results = engine->get_batch(keys, read_id);
      ASSERT_EQ(results.size(), keys.size());
      for (size_t i = 0; i < keys.size(); ++i) {
        SCOPED_TRACE(i);
        std::optional<std::pair<std::string, uint64_t>> expected;
        if (read_id == 2) {
          if (keys[i] == "deleted") {
            expected = std::make_pair(std::string("ancient"), uint64_t{1});
          }
        } else if (keys[i] == "k") {
          expected = std::make_pair(std::string("old"), uint64_t{3});
        } else if (keys[i] == "restored") {
          expected = std::make_pair(std::string("keep"), uint64_t{3});
        }
        EXPECT_EQ(results[i].first, keys[i]);
        EXPECT_EQ(results[i].second, expected);
        EXPECT_EQ(results[i].second, engine->get(keys[i], read_id));
      }
    }
  }
}

// 目的：暂存型事务主动取消后，不把修改写入数据库，也不能再提交。
// 场景：修改和删除的原值保持不变，新增 key 不出现；同时检查取消登记、
//       暂存清理、重复取消以及结束后的 put/remove/get/commit。
TEST_F(TranAbortTest, CancelsStagedWritesWithoutChangingDatabase) {
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    const auto suffix = std::to_string(static_cast<int>(level));
    const auto existing = "existing-" + suffix;
    const auto added = "added-" + suffix;
    const auto removed = "removed-" + suffix;
    engine->put(existing, "old", 3);
    engine->put(removed, "keep", 3);
    auto context = make_context(10 + static_cast<int>(level), engine, manager, level);
    EXPECT_EQ(context.get(existing), std::make_optional(std::string("old")));
    context.put(existing, "pending");
    context.put(added, "pending");
    context.remove(removed);
    ASSERT_TRUE(context.abort());
    EXPECT_TRUE(TxAccess::is_aborted(context));
    EXPECT_FALSE(TxAccess::is_committed(context));
    EXPECT_TRUE(manager->is_aborted(context.get_tranc_id()));
    EXPECT_TRUE(TxAccess::pending(context).empty());
    EXPECT_TRUE(TxAccess::operations(context).empty());
    EXPECT_EQ(engine->get(existing, 0),
              std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
    EXPECT_EQ(engine->get(removed, 0),
              std::make_optional(std::make_pair(std::string("keep"), uint64_t{3})));
    EXPECT_FALSE(engine->get(added, 0));
    EXPECT_FALSE(context.abort());
    EXPECT_THROW(context.put(added, "too-late"), std::logic_error);
    EXPECT_THROW(context.remove(existing), std::logic_error);
    EXPECT_THROW(context.get(existing), std::logic_error);
    EXPECT_FALSE(context.commit());
    EXPECT_TRUE(TxAccess::is_aborted(context));
    EXPECT_FALSE(TxAccess::is_committed(context));
    EXPECT_TRUE(TxAccess::pending(context).empty());
    EXPECT_TRUE(TxAccess::operations(context).empty());
  }
}

// 目的：没有执行过写入的事务也能正常取消，不能要求必须先产生数据记录。
// 场景：三种隔离级别分别创建空事务，首次取消成功，再次取消返回 false。
TEST_F(TranAbortTest, CancelsEmptyTransactionsOnlyOnce) {
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    SCOPED_TRACE(static_cast<int>(level));
    auto context = make_context(10 + static_cast<int>(level), engine, manager, level);
    ASSERT_TRUE(context.abort());
    EXPECT_TRUE(manager->is_aborted(context.get_tranc_id()));
    EXPECT_TRUE(TxAccess::is_aborted(context));
    EXPECT_FALSE(TxAccess::is_committed(context));
    EXPECT_TRUE(TxAccess::pending(context).empty());
    EXPECT_TRUE(TxAccess::operations(context).empty());
    EXPECT_FALSE(context.abort());
    EXPECT_FALSE(context.commit());
  }
}

// 目的：读未提交的取消只登记 ID，不通过改写原节点或补写墓碑来模拟撤销。
// 场景：修改、新增、删除后保留原节点的迭代器，取消后检查物理记录和内存大小不变。
//       这里检查原节点，不用用户查询结果判断回滚；查询过滤由后续阶段验收。
TEST_F(TranAbortTest, ReadUncommittedRegistersWithoutRewritingRecords) {
  engine->put("existing", "old", 3);
  engine->put("removed", "keep", 3);
  auto context = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  context.put("existing", "first");
  context.put("existing", "last");
  context.put("added", "new");
  context.remove("removed");

  auto updated = engine->memtable.get("existing", 0);
  auto original = engine->memtable.get("existing", 3);
  auto added = engine->memtable.get("added", 0);
  auto removed = engine->memtable.get("removed", 0);
  ASSERT_TRUE(updated.is_valid());
  ASSERT_TRUE(original.is_valid());
  ASSERT_TRUE(added.is_valid());
  ASSERT_TRUE(removed.is_valid());
  const auto bytes = engine->memtable.get_total_size();

  ASSERT_TRUE(context.abort());
  EXPECT_TRUE(TxAccess::is_aborted(context));
  EXPECT_FALSE(TxAccess::is_committed(context));
  EXPECT_TRUE(manager->is_aborted(5));
  EXPECT_FALSE(manager->is_aborted(3));
  EXPECT_TRUE(TxAccess::operations(context).empty());
  EXPECT_EQ(engine->memtable.get_total_size(), bytes);
  EXPECT_EQ(updated.get_value(), "last");
  EXPECT_EQ(updated.get_cur_tranc_id(), 5u);
  EXPECT_EQ(original.get_value(), "old");
  EXPECT_EQ(original.get_cur_tranc_id(), 3u);
  EXPECT_EQ(added.get_value(), "new");
  EXPECT_EQ(added.get_cur_tranc_id(), 5u);
  EXPECT_EQ(removed.get_value(), "");
  EXPECT_EQ(removed.get_cur_tranc_id(), 5u);
}

// 目的：撤销读未提交事务的更新或删除后，应重新读到原记录及其真实版本号。
// 场景：k@3=old，事务写入 k@10=new 或墓碑，再 abort；分别覆盖内存与 SST。
//       只重写 k@3 无法遮住 k@10；写一个 k@10 的墓碑也会错误遮住原值。
TEST_F(TranAbortTest, ReadUncommittedRestoresPreviousVersionInMemoryAndSst) {
  uint64_t id = 10;
  for (bool flushed : {false, true}) {
    for (bool deleted : {false, true}) {
      SCOPED_TRACE(flushed);
      SCOPED_TRACE(deleted);
      const auto key = "k-" + std::to_string(id);
      engine->put(key, "old", 3);
      auto context = make_context(
          id, engine, manager, IsolationLevel::READ_UNCOMMITTED);
      if (deleted) {
        context.remove(key);
      } else {
        context.put(key, "first");
        context.put(key, "last");
      }
      if (flushed)
        engine->flush();

      ASSERT_TRUE(context.abort());
      const auto original =
          std::make_optional(std::make_pair(std::string("old"), uint64_t{3}));
      EXPECT_EQ(engine->get(key, 0), original);
      EXPECT_EQ(engine->get(key, id), original);
      EXPECT_EQ(engine->get(key, 3), original);
      ++id;
    }
  }
}

// 目的：取消事务 5 不能改掉事务 6 的提交结果，也不能让旧快照继续看到已取消的 5。
// 场景：k@3=old -> 未提交 k@5=dirty -> 已提交 k@6=newest -> abort(5)。
//       最新查询应得到 6，读上限 5 应退回 3；只检查最新值会漏掉后一种错误。
TEST_F(TranAbortTest, KeepsNewerCommitButHidesAbortedVersionFromOlderSnapshot) {
  engine->put("k", "old", 3);
  auto older = make_context(5, engine, manager, IsolationLevel::READ_UNCOMMITTED);
  older.put("k", "dirty");
  engine->flush();
  auto newer = make_context(6, engine, manager, IsolationLevel::READ_COMMITTED);
  newer.put("k", "newest");
  ASSERT_TRUE(newer.commit());

  ASSERT_TRUE(older.abort());
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(std::string("newest"), uint64_t{6})));
  EXPECT_EQ(engine->get("k", 5),
            std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
}

// 目的：正常提交应用最后一次暂存值、墓碑和事务标记，重复提交没有副作用。
// 场景：读未提交已提前写入，读已提交和可重复读在 commit 前暂存修改。
TEST_F(TranCommitTest, AppliesWritesAndEndsOnlyOnce) {
  for (auto level : {IsolationLevel::READ_UNCOMMITTED,
                     IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    const auto suffix = std::to_string(static_cast<int>(level));
    const auto key = "written-" + suffix;
    const auto removed = "deleted-" + suffix;
    const uint64_t id = 10 + static_cast<int>(level);
    SCOPED_TRACE(suffix);
    engine->put(removed, "old", 3);
    auto context = make_context(id, engine, manager, level);
    context.put(key, "first");
    context.put(key, "last");
    context.remove(removed);
    if (level != IsolationLevel::READ_UNCOMMITTED) {
      EXPECT_FALSE(engine->get(key, 0));
      ASSERT_TRUE(engine->get(removed, 0));
    }
    ASSERT_TRUE(context.commit());
    EXPECT_TRUE(TxAccess::is_committed(context));
    EXPECT_FALSE(TxAccess::is_aborted(context));
    EXPECT_EQ(engine->get(key, 0),
              std::make_optional(std::make_pair(std::string("last"), id)));
    EXPECT_FALSE(engine->get(removed, 0));
    EXPECT_EQ(engine->memtable.get_record(removed, 0),
              std::make_optional(std::make_pair(std::string(""), id)));
    // 事务标记不会作为普通点查询结果返回；用刷盘通知验证它确实存在。
    engine->flush();
    EXPECT_TRUE(manager->get_flushed_tranc_ids().contains(id));
    ASSERT_EQ(TxAccess::operations(context).back().getOperationType(),
              OperationType::OP_COMMIT);
    const auto operation_count = TxAccess::operations(context).size();
    EXPECT_FALSE(context.commit());
    EXPECT_EQ(TxAccess::operations(context).size(), operation_count);
    EXPECT_THROW(context.put("after-end", "value"), std::logic_error);
    EXPECT_THROW(context.get(key), std::logic_error);
  }
}

// 目的：已取消的较新值或墓碑不能阻止旧事务提交；两路内部查询均应过滤。
// 场景：有效 k@3，旧事务暂存写 k，随后较新 RU 事务写值/墓碑并取消；
// 取消版本分别在活跃表、冻结表和 SST，覆盖读已提交和可重复读。
TEST_F(TranCommitTest, IgnoresAbortedNewerVersionsAcrossStorage) {
  uint64_t id = 10;
  for (auto level : {IsolationLevel::READ_COMMITTED,
                     IsolationLevel::REPEATABLE_READ}) {
    for (int storage = 0; storage < 3; ++storage) {
      for (bool tombstone : {false, true}) {
        SCOPED_TRACE(static_cast<int>(level));
        SCOPED_TRACE(storage);
        SCOPED_TRACE(tombstone);
        const auto key = "commit-cancelled-" + std::to_string(id);
        engine->put(key, "old", 3);
        auto older = make_context(id, engine, manager, level);
        older.put(key, "accepted");
        auto newer = make_context(
            id + 1, engine, manager, IsolationLevel::READ_UNCOMMITTED);
        if (tombstone) newer.remove(key);
        else newer.put(key, "cancelled");
        if (storage == 1) engine->memtable.frozen_cur_table();
        if (storage == 2) {
          while (engine->memtable.get_total_size() != 0) engine->flush();
        }
        ASSERT_TRUE(newer.abort());
        ASSERT_TRUE(older.commit());
        EXPECT_TRUE(TxAccess::is_committed(older));
        EXPECT_FALSE(manager->is_aborted(id));
        EXPECT_EQ(engine->get(key, 0),
                  std::make_optional(std::make_pair(std::string("accepted"), id)));
        id += 2;
      }
    }
  }
}

// 目的：跳过取消版本后，仍须发现下面的有效新版本，不能误放行或部分应用写入。
// 场景：旧事务 id 暂存 k 和另一 key；id+1 已提交值/墓碑，id+2 的遮盖版本被取消。
TEST_F(TranCommitTest, StillRejectsValidConflictBelowAbortedVersion) {
  uint64_t id = 10;
  for (bool disk : {false, true}) {
    for (bool tombstone : {false, true}) {
      SCOPED_TRACE(disk);
      SCOPED_TRACE(tombstone);
      const auto key = "conflict-" + std::to_string(id);
      const auto other = "unwritten-" + std::to_string(id);
      auto older = make_context(id, engine, manager, IsolationLevel::REPEATABLE_READ);
      older.put(key, "must-not-apply");
      older.put(other, "must-not-apply");
      auto committed = make_context(
          id + 1, engine, manager, IsolationLevel::READ_COMMITTED);
      if (tombstone) committed.remove(key);
      else committed.put(key, "committed");
      ASSERT_TRUE(committed.commit());
      auto cancelled = make_context(
          id + 2, engine, manager, IsolationLevel::READ_UNCOMMITTED);
      cancelled.put(key, "cancelled");
      if (disk) engine->flush();
      ASSERT_TRUE(cancelled.abort());
      EXPECT_FALSE(older.commit());
      EXPECT_TRUE(manager->is_aborted(id));
      EXPECT_FALSE(engine->get(other, 0));
      if (tombstone) EXPECT_FALSE(engine->get(key, 0));
      else EXPECT_EQ(engine->get(key, 0), std::make_optional(
          std::make_pair(std::string("committed"), id + 1)));
      id += 3;
    }
  }
}

// 另一笔读未提交事务刷盘后回滚。新查询要跳过 SST 中的回滚记录，
// 可重复读仍能读到缓存的旧结果，并提交对其他 key 的修改。
TEST_F(TranCommitTest, RepeatableReadCommitsAfterFlushedChangesAreAborted) {
  uint64_t id = 10;
  for (bool tombstone : {false, true}) {
    const auto key = "read-" + std::to_string(id);
    const auto missing = "missing-" + std::to_string(id);
    const auto written = "written-" + std::to_string(id);
    engine->put(key, "old", 3);
    auto reader = make_context(id, engine, manager, IsolationLevel::REPEATABLE_READ);
    ASSERT_EQ(reader.get(key), std::make_optional(std::string("old")));
    ASSERT_FALSE(reader.get(missing));
    auto cancelled = make_context(
        id + 1, engine, manager, IsolationLevel::READ_UNCOMMITTED);
    if (tombstone) cancelled.remove(key);
    else cancelled.put(key, "cancelled");
    cancelled.put(missing, "cancelled");
    engine->flush();
    ASSERT_TRUE(cancelled.abort());
    EXPECT_EQ(engine->get(key, 0),
              std::make_optional(std::make_pair(std::string("old"), uint64_t{3})));
    EXPECT_FALSE(engine->get(missing, 0));
    EXPECT_EQ(reader.get(key), "old");
    EXPECT_FALSE(reader.get(missing));
    reader.put(written, "accepted");
    ASSERT_TRUE(reader.commit());
    EXPECT_EQ(engine->get(written, 0),
              std::make_optional(std::make_pair(std::string("accepted"), id)));
    id += 2;
  }
}

// 目的：0 容量阈值触发刷盘后可以正常退出，避免对空 MemTable 无限循环。
TEST_F(TranCommitTest, ZeroLimitsStopAfterMemoryBecomesEmpty) {
  config->modify_lsm_per_mem_size_limit(0);
  config->modify_lsm_tol_mem_size_limit(0);
  auto context = make_context(5, engine, manager, IsolationLevel::REPEATABLE_READ);
  context.put("k", "v");
  ASSERT_TRUE(context.commit());
  EXPECT_EQ(engine->memtable.get_total_size(), 0u);
  EXPECT_TRUE(manager->get_flushed_tranc_ids().contains(5));
  EXPECT_EQ(engine->get("k", 0),
            std::make_optional(std::make_pair(std::string("v"), uint64_t{5})));
}

// 目的：串起真实事务的提交／取消、刷盘登记、compaction 和正常重启。
// 场景：先提交旧值及有效删除，再把 RU 的修改／删除／新增刷入 SST 后取消；
// 后续提交推动检查点越过取消 ID。整理和重启后，回滚名单仍恢复，旧值仍可见。
TEST_F(TranCommitTest, RollbackStateSurvivesFlushCompactionAndRestart) {
  auto base = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  const uint64_t base_id = base->get_tranc_id();
  base->put("p/update", "old");
  base->put("p/revive", "keep");
  base->put("p/tomb", "ancient");
  ASSERT_TRUE(base->commit());
  engine->flush();

  auto deletion = manager->new_tranc(IsolationLevel::READ_COMMITTED);
  deletion->remove("p/tomb");
  ASSERT_TRUE(deletion->commit());
  engine->flush();

  auto cancelled = manager->new_tranc(IsolationLevel::READ_UNCOMMITTED);
  const uint64_t cancelled_id = cancelled->get_tranc_id();
  cancelled->put("p/update", "cancelled");
  cancelled->remove("p/revive");
  cancelled->put("p/new", "cancelled");
  cancelled->put("p/tomb", "cancelled-resurrection");
  engine->flush();
  ASSERT_TRUE(cancelled->abort());

  auto check_visible = [&] {
    EXPECT_EQ(engine->get("p/update", 0),
              std::make_optional(std::make_pair(std::string("old"), base_id)));
    EXPECT_EQ(engine->get("p/revive", 0),
              std::make_optional(std::make_pair(std::string("keep"), base_id)));
    EXPECT_FALSE(engine->get("p/new", 0));
    EXPECT_FALSE(engine->get("p/tomb", 0));
    const std::vector<std::string> keys{"p/update", "p/new", "p/revive", "p/tomb"};
    const auto batch = engine->get_batch(keys, 0);
    ASSERT_EQ(batch.size(), keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
      EXPECT_EQ(batch[i].first, keys[i]);
      EXPECT_EQ(batch[i].second, engine->get(keys[i], 0));
    }
    auto range = engine->lsm_iters_monotony_predicate(
        0, [](const std::string &key) { return -key.compare(0, 2, "p/"); });
    ASSERT_TRUE(range);
    expect_mvcc_records(range->first,
                        {{"p/revive", "keep", base_id}, {"p/update", "old", base_id}});
  };
  EXPECT_EQ(physical_versions(*engine, "p/update"),
            (std::vector<uint64_t>{base_id, cancelled_id}));
  check_visible();

  const int ratio = config->getLsmSstLevelRatio();
  ASSERT_GE(ratio, 2);
  uint64_t last_id = cancelled_id;
  for (int i = 0; i < ratio; ++i) {
    auto filler = manager->new_tranc(IsolationLevel::READ_COMMITTED);
    last_id = filler->get_tranc_id();
    filler->put("zz-filler-" + std::to_string(i), "v");
    ASSERT_TRUE(filler->commit());
    engine->flush();
  }
  ASSERT_FALSE(engine->level_sst_ids[1].empty());
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), last_id);
  EXPECT_TRUE(manager->is_aborted(cancelled_id));
  // 阈值 1 的专项运行必须真实经过 WiscKey 合并，再核对范围与回滚结果。
  if (TomlConfig::getInstance().getWisckeyValueThreshold() == 1) {
    ASSERT_GT(engine->vlog_->tail_offset(), 0u);
    for (const auto &[id, sst] : engine->ssts) {
      EXPECT_TRUE(sst->is_wisckey());
    }
  }
  check_visible();

  // 经过合并后，已回滚版本退出物理输出；旧的有效版本仍应保留。
  EXPECT_EQ(physical_versions(*engine, "p/update"), (std::vector<uint64_t>{base_id}));

  // 释放旧上下文与组件，让析构保存状态，再创建全新的管理器和引擎。
  base.reset();
  deletion.reset();
  cancelled.reset();
  std::weak_ptr<TranManager> old_manager = manager;
  manager.reset();
  ASSERT_TRUE(old_manager.expired());
  engine.reset();
  engine = std::make_shared<LSMEngine>(test_dir);
  manager = bind_test_manager(engine);

  EXPECT_EQ(manager->getNextTransactionId(), last_id + 1);
  EXPECT_EQ(manager->get_checkpoint_tranc_id(), last_id);
  EXPECT_TRUE(manager->is_aborted(cancelled_id));
  check_visible();
}

#ifndef _WIN32
// 目的：SST 写入失败必须报错，并保留 MemTable 中尚未成功落盘的数据。
// 场景：仅在子进程内限制文件最大长度为 512 字节，正常调用 flush 写入更大记录。
// 失败后核对原值和版本仍可读，再恢复长度限制并重试，确认保留的数据能正常刷出。
// 父进程的资源限制不变；这是普通文件写入失败，不涉及 WAL 或崩溃恢复。
TEST_F(TranCommitTest, AuditFlushWriteFailurePreservesMemory) {
  engine->put("disk-error", std::string(8192, 'v'), 1);
  const auto before = engine->memtable.get_total_size();
  ASSERT_GT(before, 512u);
  EXPECT_EXIT(
      {
        struct rlimit limits;
        if (getrlimit(RLIMIT_FSIZE, &limits) != 0) _exit(90);
        const struct rlimit original_limits = limits;
        limits.rlim_cur = 512;
        std::signal(SIGXFSZ, SIG_IGN);
        if (setrlimit(RLIMIT_FSIZE, &limits) != 0) _exit(91);
        try {
          engine->flush();
        } catch (const std::exception &) {
          const auto record = engine->get("disk-error", 0);
          const bool preserved =
              engine->memtable.get_total_size() == before &&
              engine->ssts.empty() && engine->level_sst_ids.empty() && record &&
              record->first == std::string(8192, 'v') && record->second == 1;
          if (!preserved) _exit(3);

          // 故障消失后，仍可把同一批内存数据刷入有效 SST。
          if (setrlimit(RLIMIT_FSIZE, &original_limits) != 0) _exit(92);
          try {
            if (engine->flush() != 1) _exit(4);
            const auto after_retry = engine->get("disk-error", 0);
            const bool retried = engine->memtable.get_total_size() == 0 &&
                                 engine->ssts.size() == 1 &&
                                 engine->level_sst_ids.at(0).size() == 1 &&
                                 after_retry == record;
            _exit(retried ? 0 : 5);
          } catch (const std::exception &) {
            _exit(6);
          }
        }
        // 没有报错，即使仅写出一部分字节也会被上层当成成功。
        std::cerr << "flush returned without error; memory before=" << before
                  << ", after=" << engine->memtable.get_total_size()
                  << ", registered SSTs=" << engine->ssts.size() << std::endl;
        _exit(2);
      },
      ::testing::ExitedWithCode(0), "");
}
#endif

// 目的：compaction 的最后一批恰好完成落盘时，不能继续构建空 SST。
// 场景：每张 L0 SST 含两个大于块容量的合法记录，目标 SST 阈值很小，
// 最后一对记录生成 SST 后 builder 被重置；收尾必须识别它已没有记录。
TEST_F(TranCommitTest, AuditCompactionDoesNotBuildEmptyTail) {
  config->modify_lsm_per_mem_size_limit(1);
  const int ratio = config->getLsmSstLevelRatio();
  ASSERT_GE(ratio, 2);
  const std::string value(config->getLsmBlockSize() + 64, 'v');
  for (int i = 0; i < ratio; ++i) {
    const std::string prefix = "key-" + std::to_string(i);
    engine->put_batch({{prefix + "-a", value}, {prefix + "-b", value}}, i + 1);
    ASSERT_NO_THROW(engine->flush());
  }
  engine->put("zz-trigger", "v", ratio + 1);
  ASSERT_NO_THROW(engine->flush());
  EXPECT_FALSE(engine->level_sst_ids[1].empty());
  for (int i = 0; i < ratio; ++i) {
    for (const std::string suffix : {"-a", "-b"}) {
      const auto result = engine->get("key-" + std::to_string(i) + suffix, 0);
      ASSERT_TRUE(result.has_value());
      EXPECT_EQ(result->first, value);
      EXPECT_EQ(result->second, static_cast<uint64_t>(i + 1));
    }
  }
}

// 目的：已经输出过完整批次后，仍须保存不足阈值的尾部记录及其真实版本。
// 场景：前面的不同 key 使用大 value，触发多张 SST 输出；后面的两个 key
// 各有多个短版本，其中含最新墓碑。尾部不足一个块，也必须生成 SST。
// 同时检查每个 key 的所有版本只落在一张 SST，历史点查仍能找到旧版本。
TEST_F(TranCommitTest, CompactionPreservesTailAndSameKeyVersions) {
  config->modify_lsm_per_mem_size_limit(1);
  const int ratio = config->getLsmSstLevelRatio();
  ASSERT_GE(ratio, 2);
  const std::string large(config->getLsmBlockSize() + 64, 'v');
  std::vector<MvccRecord> expected;

  for (int i = 0; i < ratio; ++i) {
    const uint64_t version = i + 1;
    const std::string key = "a-" + std::to_string(i);
    const std::string shared_value = "version-" + std::to_string(i);
    const std::string tail_value = i + 1 == ratio ? "" : "tail-" + std::to_string(i);
    engine->put_batch({{key, large}, {"b-shared", shared_value},
                       {"z-tail", tail_value}}, version);
    ASSERT_NO_THROW(engine->flush());
    expected.emplace_back(key, large, version);
    expected.emplace_back("b-shared", shared_value, version);
    expected.emplace_back("z-tail", tail_value, version);
  }

  // 本次 flush 先将已有 L0 合并到 L1；触发记录随后才写入 L0。
  engine->put("zz-trigger", "v", ratio + 1);
  ASSERT_NO_THROW(engine->flush());
  ASSERT_GT(engine->level_sst_ids[1].size(), 1u);

  std::vector<MvccRecord> actual;
  std::set<size_t> shared_files;
  std::set<size_t> tail_files;
  for (size_t id : engine->level_sst_ids[1]) {
    auto it = engine->ssts.at(id)->begin(0, true);
    ASSERT_TRUE(it.is_valid());
    while (it.is_valid()) {
      // 限制遍历次数，迭代器若错误地重复记录，测试应失败而不是卡住。
      ASSERT_LT(actual.size(), expected.size());
      actual.emplace_back(it->first, it->second, it.get_cur_tranc_id());
      if (it->first == "b-shared") shared_files.insert(id);
      if (it->first == "z-tail") tail_files.insert(id);
      ++it;
    }
    EXPECT_TRUE(it.is_end());
  }
  std::sort(expected.begin(), expected.end());
  std::sort(actual.begin(), actual.end());
  EXPECT_EQ(actual, expected);
  EXPECT_EQ(shared_files.size(), 1u);
  EXPECT_EQ(tail_files.size(), 1u);

  // 从公开查询验证真实版本未被读取上限 0 覆盖，且尾部墓碑仍然有效。
  for (int i = 0; i < ratio; ++i) {
    const uint64_t version = i + 1;
    EXPECT_EQ(engine->get("b-shared", version),
              std::make_optional(std::make_pair("version-" + std::to_string(i),
                                               version)));
    const auto tail = engine->get("z-tail", version);
    if (i + 1 == ratio) {
      EXPECT_FALSE(tail);
    } else {
      EXPECT_EQ(tail, std::make_optional(std::make_pair(
                          "tail-" + std::to_string(i), version)));
    }
  }
}

int main(int argc, char **argv) {
  testing::InitGoogleTest(&argc, argv);
  init_spdlog_file();
  return RUN_ALL_TESTS();
}
