#pragma once
#include "utils/files.h"
#include "wal/wal.h"
#include <atomic>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace kopidb {

enum class IsolationLevel {
  READ_UNCOMMITTED = 0, // 读未提交
  READ_COMMITTED = 1,   // 读已提交
  REPEATABLE_READ = 2   // 可重复读
};

enum class TransactionState { OP_COMMITTED, ABORTED };

inline std::string isolation_level_to_string(const IsolationLevel &level);

class LSMEngine;
class TranManager;

// 一个 TranContext 对应一个事务，每次 begin_tran() 都创建独立上下文
// 本类不提供内部线程同步，自动绑定到某个线程
//
// 一个线程执行本事务的 put/get/remove/commit/abort
// 事务由创建线程操作，并由该线程显式提交或回滚
//
// shared_ptr 只管理对象生命周期，不保证上下文成员的并发访问安全
//
// 每笔事务由创建线程读写，并在该线程上显式提交或回滚
// 同一线程可以复制事务句柄，所有句柄共享暂存数据和结束状态
class TranContext {
  friend class TranManager;
  // 白盒测试需要构造指定 ID 的事务
  friend class LSMTest;

  // 允许测试辅助类访问事务内部实现，供 WAL 恢复测试使用。
  // 辅助类仅定义在 test 目录中，不随 SDK 一起发布。
  friend class TranContextTestAccess;

  // TranContext 构造函数不要成public，大家都通过 new_tranc() 唯一入口构建
  TranContext(uint64_t tranc_id, std::shared_ptr<LSMEngine> engine,
              std::shared_ptr<TranManager> tranManager,
              const enum IsolationLevel &isolation_level);

public:
  void put(const std::string &key, const std::string &value);
  void remove(const std::string &key);
  std::optional<std::string> get(const std::string &key);

  // 一个事务只有一份暂存数据和结束状态。需要另一个句柄时，复制 shared_ptr
  TranContext(const TranContext &) = delete;
  TranContext &operator=(const TranContext &) = delete;
  TranContext(TranContext &&) = delete;
  TranContext &operator=(TranContext &&) = delete;

  // 提交当前事务。
  // 提交成功返回 true。
  // 发生写冲突时，事务自动取消并返回 false。
  // 已经结束的事务再次提交也会返回 false。
  bool commit();
  bool abort();
  enum IsolationLevel get_isolation_level();

  // 获取当前事务创建时由事务管理器分配的唯一 ID。
  uint64_t get_tranc_id() const;

private:
  // 以下成员由事务上下文内部维护。
  // 外部直接修改事务 ID、暂存数据或结束状态，
  // 可能导致事务管理器、WAL 和存储引擎之间的状态不一致。
  //
  // 用户通过 get_tranc_id() 和 get_isolation_level()
  // 查询事务信息，通过 commit()/abort() 改变事务状态。
  std::shared_ptr<LSMEngine> engine_;
  std::weak_ptr<TranManager> tranManager_;
  uint64_t tranc_id_;
  std::vector<Record> operations;
  std::unordered_map<std::string, std::string> temp_map_;
  bool isCommited = false;
  bool isAborted = false;
  enum IsolationLevel isolation_level_;

private:
  // 构造事务时记录创建线程。句柄被复制给其他线程后，这个 ID 仍然不变
  const std::thread::id owner_thread_id_ = std::this_thread::get_id();

  void require_owner_thread(const char *ope) const;

  // 提交事务的内部实现。
  // test_fail 仅供 WAL 恢复测试使用。
  //
  // true 时，暂存型事务在确认 COMMIT 日志写出后，
  // 故意跳过数据应用和完成标记，模拟数据等待重启恢复的状态。
  //
  // 读未提交事务此前已经直接写入引擎，仍按正常流程结束。
  bool commit_impl(bool test_fail);

  // 将 operations 中尚未写入 WAL 的部分写出
  // 成功后更新已写条数；失败抛异常，不推进计数
  void persist_pending_wal_();

  // operations 前多少条记录已经确认写入 WAL。
  // 初始为 0，表示连 CREATE 也还没有写出。
  // 结束事务时若清空 operations，也需要同步将此计数归零。
  std::size_t wal_written_count_ = 0;
  std::unordered_map<std::string,
                     std::optional<std::pair<std::string, uint64_t>>>
      read_map_;
};

class TranManager : public std::enable_shared_from_this<TranManager> {
public:
  TranManager(std::string data_dir);
  ~TranManager();
  // 供 clear 等独占维护流程使用；调用期间不能并发执行数据库操作
  // 有活跃事务时拒绝停止，调用者应先提交或取消这些事务
  // 返回前，旧 WAL 的清理线程已经退出，日志文件句柄已经关闭
  void stop_wal();
  // 供 clear 的独占维护流程使用。
  // 调用前必须停止 WAL，并确认存储已经成功清空。
  // 重置管理器内存状态，保留下一个事务 ID；文件保存由调用方负责。
  void reset_after_clear();
  void init_new_wal();
  void set_engine(std::shared_ptr<LSMEngine> engine);
  std::shared_ptr<TranContext> new_tranc(const IsolationLevel &isolation_level);

  uint64_t getNextTransactionId();
  uint64_t get_max_flushed_tranc_id();
  uint64_t get_checkpoint_tranc_id();
  std::set<uint64_t> &get_flushed_tranc_ids();

  // 判断事务是否已经登记回滚
  // false 只表示不在回滚名单中，也可能是事务仍在进行
  // 不能把它当作“事务已经提交”的判断
  bool is_aborted(uint64_t tranc_id) const;

  // TranManager::should_skip_read()。它负责回答：
  // 这条候选记录，是否应该因为所属事务的状态而被跳过？
  //
  // 判断候选记录是否应该因事务状态而被跳过
  // tranc_id 是这条记录所属的写事务 ID，不是读快照的版本上限
  //
  // require_committed：
  //   false：允许未提交记录，但仍排除已回滚记录
  //   true ：还要排除仍在执行的事务记录
  //
  // 返回 true 表示跳过；false 仅表示通过事务状态检查
  // 记录是否超过读取版本上限，仍由存储层判断
  bool should_skip_read(uint64_t tranc_id, bool require_committed) const;

  void add_ready_to_flush_tranc_id(uint64_t tranc_id, TransactionState state);
  void add_flushed_tranc_id(uint64_t tranc_id);
  // void remove_active_tranc_id(uint64_t tranc_id);

  bool write_to_wal(const std::vector<Record> &records);

  std::map<uint64_t, std::vector<Record>> check_recover();

  // 启动时根据候选 WAL 记录恢复事务状态和 ID 进度。
  // records 来自 check_recover()；调用时尚未对外提供服务。
  void restore_recovery_state(
      const std::map<uint64_t, std::vector<Record>> &records);

  std::string get_tranc_id_file_path();
  void write_tranc_id_file();
  void read_tranc_id_file();
  // void flusher();

private:
  mutable std::mutex mutex_;
  std::shared_ptr<LSMEngine> engine_;
  std::shared_ptr<WAL> wal;
  std::string data_dir_;
  // std::atomic<bool> flush_thread_running_ = true;

  // 已回滚的事务 ID，默认构造为空集合
  // 一个 ID 对应整个事务：该事务写入的所有 key 都应被排除
  //
  // 这份名单独立于待刷盘状态表：
  // 刷盘登记结束后，SST 中仍可能保存着这个事务的记录，
  // 因此不能跟着待刷盘记录一起删除
  // 所有读写均由 mutex_ 保护
  std::unordered_set<uint64_t> aborted_tranc_ids_;
  // 下一个将分配的事务 ID，从 1 开始
  // ID 已分配不代表事务已提交，更不代表其数据已经刷盘
  std::atomic<uint64_t> nextTransactionId_ = 1;

  // 活跃事务表：保存通过 new_tranc 创建、尚未结束的事务上下文
  // 提交或回滚登记成功后移除；用户自己的 shared_ptr 仍可保留上下文
  std::map<uint64_t, std::shared_ptr<TranContext>> activeTrans_;

  // 待处理的结束登记：事务 ID -> 已提交 / 已回滚
  // 事务已经结束，但尚未完成刷盘流程中的结算
  // 它记录事务状态，不保存 key-value，也不负责实际刷盘
  std::map<uint64_t, TransactionState> readyToFlushTrancIds_;

  // 已结算事务的进度记录，初始化为 {0}。
  // “结算”包括：已提交事务收到刷盘通知，或已回滚事务完成结算
  //
  // 首项是连续完成的检查点；后续元素是越过缺口、先完成的 ID
  // 例如 {3, 5, 7} 表示：1～3 连续完成，5、7 也完成，4、6 尚未确认
  // 因此最大 ID 是 7，但检查点只能是 3
  //
  // 连续前缀会被压缩，例如 {0, 1, 2, 3, 5} -> {3, 5}
  // 被压缩的旧 ID 不再单独存放，contains(id) 为 false 不一定表示未完成
  std::set<uint64_t> flushedTrancIds_;

  // 事务状态文件的句柄，供 write/read_tranc_id_file 保存和恢复元信息
  // 它不是保存 key-value 的 SST 文件，也不是 WAL 日志文件
  FileObj tranc_id_file_;
};

} // namespace kopidb
