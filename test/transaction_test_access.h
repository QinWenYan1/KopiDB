#pragma once

#include "lsm/transaction.h"

namespace kopidb {

// 只给白盒测试使用。事务 ID 和隔离级别直接通过 TranContext 的公开接口查询。
class TranContextTestAccess {
public:
  // 让暂存型事务写出 COMMIT 后跳过数据应用和完成标记，供重启测试验证 WAL 重放。
  // 线程检查、冲突检查和日志写入仍走真实提交流程。读未提交事务仍正常结束。
  static bool commit_for_recovery_test(TranContext &tx) {
    return tx.commit_impl(true);
  }

  // 检查事务绑定的组件及其生命周期，保留管理器的弱引用语义。
  static std::shared_ptr<LSMEngine> engine(const TranContext &tx) {
    return tx.engine_;
  }

  static std::weak_ptr<TranManager> manager(const TranContext &tx) {
    return tx.tranManager_;
  }

  // 返回只读引用，便于核对日志顺序与暂存结果。需要比较操作前后的差异时，
  // 用例用 const auto 保存修改前的副本，避免两次检查都读到修改后的数据。
  static const auto &operations(const TranContext &tx) {
    return tx.operations;
  }

  static const auto &pending(const TranContext &tx) {
    return tx.temp_map_;
  }

  static bool is_committed(const TranContext &tx) { return tx.isCommited; }
  static bool is_aborted(const TranContext &tx) { return tx.isAborted; }

  // 仅在单独测试 put/get 的结束检查时设置标记，保留原有暂存内容和日志。
  // 验证真实事务的结束流程时仍调用 commit() 或 abort()。
  static void mark_finished(TranContext &tx, TransactionState state) {
    tx.isCommited = state == TransactionState::OP_COMMITTED;
    tx.isAborted = state == TransactionState::ABORTED;
  }
};

} // namespace kopidb
