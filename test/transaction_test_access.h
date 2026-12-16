#pragma once

#include "lsm/transaction.h"

namespace kopidb {

// 只在测试中使用。LSM 和 WAL 用例共用同一个入口，避免给公开的 commit() 添加测试参数。
class TranContextTestAccess {
public:
  // 让暂存型事务写出 COMMIT 后跳过数据应用和完成标记，供重启测试验证 WAL 重放。
  // 线程检查、冲突检查和日志写入仍走真实提交流程。读未提交事务仍正常结束。
  static bool commit_for_recovery_test(TranContext &tx) {
    return tx.commit_impl(true);
  }
};

} // namespace kopidb
