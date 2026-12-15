# KopiDB 使用指南

[← 返回项目主页](../README.md#tools-and-docs)

本页说明Python 和 C++ SDK 的接入方式、公开 API 和当前实现的使用边界。KopiDB 是用于学习数据库实现的嵌入式 KV 引擎，应用通过库接口直接使用，无需启动独立服务。

## 🧭 目录

- [🐍 Python 使用方法](#python-sdk)
- [📦 C++ 下载与接入](#download-and-use)
- [🛠️ 使用 Xmake](#xmake)
- [🔧 使用 CMake](#cmake)
- [⚙️ 运行配置](#configuration)
- [💻 C++ 使用示例](#cpp-example)
- [🧵 并发与事务](#concurrency-and-transactions)
- [🧭 如何选择读写方式](#choosing-read-write-mode)
- [🧪 进阶：源码构建与恢复测试](#advanced-testing)

<a id="python-sdk"></a>

## 🐍 Python 使用方法

按[首页的安装步骤](../README.md#python-sdk)下载 wheel。如果同时下载了同名的 `.sha256`，可在安装前运行 `shasum -a 256 -c kopidb-0.1.0-cp313-cp313-macosx_18_0_arm64.whl.sha256`，应显示 `OK`。

`put`、`get`、`remove` 和对应的批量方法都接受文本或字节。文本按 UTF-8 存储，因此 `"name"` 和 `b"name"` 是同一个 key。读取默认返回文本；读图片等任意字节时加 `as_bytes=True`。这也适用于事务和遍历。

```python
import kopidb

db = kopidb.LSM("python-demo")
db.put_batch([("name", "小林"), ("avatar", b"\xff\x00")])
assert db.get("name") == "小林"
assert db.get("avatar", as_bytes=True) == b"\xff\x00"

# 批量结果保留输入顺序、重复 key 和缺失项。
assert db.get_batch(["name", "missing", "name"]) == [
    ("name", "小林"), ("missing", None), ("name", "小林"),
]

tx = db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED)
tx.put("name", "小陈")
if tx.commit():
    print(db.get("name"))

for key, value in db.begin(as_bytes=True):
    print(key, value)
```

- **返回值**：查不到返回 `None`。批量读取和遍历用同一模式返回 key 和 value。如果数据不是有效 UTF-8，默认读取会抛 `UnicodeDecodeError`。
- **写入**：不支持的参数类型抛 `TypeError`；写入空 key 或空 value 抛 `ValueError`。批量参数有错时整批都不会写入。
- **事务**　`tx.get_isolation_level()` 返回创建时选择的级别。创建事务的线程负责读写和结束事务。写冲突会让 `commit()` 返回 `False`，主动取消用 `abort()`。详见[隔离级别对照](#choosing-read-write-mode)。
- **维护**：`flush()` 刷一张内存表，`flush_all()` 刷完所有待刷表。`clear()` 清空整库；调用前结束事务、释放迭代器，并暂停其他线程对该库的访问。

<a id="download-and-use"></a>

## 📦 C++ 下载与接入

预编译 SDK 面向 **macOS arm64**。使用时需要支持 C++20 的编译器，以及 **Xmake 或 CMake，任选一种**。具体构建环境与库的最低系统版本见包内 `BUILD-INFO.txt`。

在 [GitHub Releases](https://github.com/QinWenYan1/KopiDB/releases) 中选择 `kopidb-<版本>-macos-arm64.tar.gz` 附件。若尚无对应附件，可按下方[从源码构建](#advanced-testing)的步骤生成同样的 SDK。

解压后，将文件夹命名为 `kopidb`，放入你自己项目的 `third_party/`：

```text
你的项目/
├── main.cpp
├── xmake.lua 或 CMakeLists.txt
└── third_party/kopidb/
    ├── include/kopidb/
    ├── lib/libkopidb.so
    ├── xmake.lua
    └── KopiDBConfig.cmake
```

将[下方的 C++ 使用示例](#cpp-example)保存为自己的 `main.cpp`。下面以 `my_app` 为程序目标；已有项目只需添加对应的包引用和目标依赖，**不需要修改 SDK 内的配置文件**。

<a id="xmake"></a>

## 🛠️ 使用 Xmake

在你自己项目的 `xmake.lua` 中：

```lua
includes("third_party/kopidb")

target("my_app")
    set_kind("binary")
    add_files("main.cpp")
    add_deps("kopidb")
```

在自己的项目目录执行：

```bash
xmake
xmake run my_app
```

此接入配置会将依赖 KopiDB 的目标设置为 C++20；不影响没有该依赖的目标。

<a id="cmake"></a>

## 🔧 使用 CMake

在你自己项目的 `CMakeLists.txt` 中：

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_app LANGUAGES CXX)

find_package(KopiDB CONFIG REQUIRED
    PATHS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/kopidb"
    NO_DEFAULT_PATH)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE KopiDB::KopiDB)
```

在自己的项目目录执行：

```bash
cmake -S . -B build
cmake --build build
./build/my_app
```

两种方式都只编译你的程序，链接 SDK 中已经编译好的数据库。源码只需 `#include <lsm/engine.h>`。运行时仍需要 SDK 中的共享库；移动 SDK 后请重新配置并构建程序。下方示例的数据保存在运行目录的 `api-demo/` 中。

<a id="configuration"></a>

## ⚙️ 运行配置

无需准备配置文件即可使用默认设置，首次运行可能打印默认配置提示；WiscKey 默认关闭。如需自定义参数，将 [config.toml](../config.toml) 放到程序运行时的工作目录，再修改对应配置。

<a id="cpp-example"></a>

## 💻 C++ 使用示例

下面在同一个数据库实例中演示五类用法，用注释区分；为突出调用流程，省略提交结果处理。

```cpp
#include <lsm/engine.h>
#include <iostream>

using namespace kopidb;

int main() {
  LSM db("api-demo");

  // ---------- 1. 普通 CRUD：无需显式开启事务 ----------
  db.put("name", "Alice");  // 新增
  if (auto value = db.get("name")) {
    std::cout << *value << '\n';  // 查询：Alice
  }
  db.put("name", "Bob");  // 更新同一个 key
  db.remove("name");      // 删除
  if (!db.get("name")) {
    std::cout << "name 不存在\n";
  }

  // ---------- 2. 显式事务：开启、读写、提交 ----------
  auto tx = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  tx->put("user:1", "Alice");
  tx->put("user:2", "Bob");
  if (auto value = tx->get("user:1")) {
    std::cout << *value << '\n';  // 能读到本事务尚未提交的修改
  }
  tx->commit();  // 结束后不再用 tx 读写

  // ---------- 3. 事务回滚：放弃本事务的修改 ----------
  auto cancelled = db.begin_tran(IsolationLevel::REPEATABLE_READ);
  cancelled->put("user:1", "Temporary");
  cancelled->abort();  // 放弃修改；结束后不再用 cancelled 读写
  if (auto value = db.get("user:1")) {
    std::cout << *value << '\n';  // 前一笔事务提交成功时，仍为 Alice
  }

  // ---------- 4. 批量操作：一次传入多个 key ----------
  db.put_batch({{"batch:a", "A"}, {"batch:b", "B"}, {"batch:c", "C"}});
  for (const auto &[key, value] :
       db.get_batch({"batch:a", "batch:b", "missing"})) {
    // 每个结果保留对应 key；不存在的 key 返回 std::nullopt。
    std::cout << key << " = " << value.value_or("<不存在>") << '\n';
  }
  db.remove_batch({"batch:a", "batch:b"});

  // ---------- 5. 有序遍历：按 key 升序读取 ----------
  // begin(0) 的 0 表示不限制读取版本号。
  for (auto it = db.begin(0); it != db.end(); ++it) {
    std::cout << it->first << " = " << it->second << '\n';
  }

  return 0;
}
```

公开写入接口拒绝空 key，`put`／`put_batch` 也拒绝空 value，空参数会抛出 `std::invalid_argument`；删除请使用 `remove`／`remove_batch`。批量参数有一项不合法时，整批在写入前被拒绝。项目目前用于学习，已实现基于 WAL 的日志重放与恢复；断电及持久化中途失败时的完整恢复保障尚未完善。

<a id="concurrency-and-transactions"></a>

## 🧵 并发与事务

同一进程内，多个线程可以共享一个数据库实例。**同一线程可以在同一个或不同的数据库中同时开启多笔事务。** 每笔事务只能由创建它的线程使用。其他线程尝试读写、提交、回滚或查询该事务的隔离级别时，C++ 会抛出 `std::logic_error`，Python 会抛出 `RuntimeError`。

### 🧾 哪些写入会一起回滚

每次调用 `begin_tran()` 都会创建一笔独立事务。通过哪个事务句柄写入，就由那笔事务提交或回滚。直接调用 `db.put()`、`db.remove()`、`db.put_batch()` 或 `db.remove_batch()` 会独立生效。

```python
import kopidb

db = kopidb.LSM("transaction-demo")
db.put("name", "Alice")
first = db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED)
second = db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED)

first.put("name", "Bob")
second.put("city", "Singapore")
db.put("theme", "dark")
first.abort()  # 只撤销 first 对 name 的修改
if second.commit():
    print(db.get("name"), db.get("city"), db.get("theme"))  # Alice Singapore dark
```

在 C++ 中，`begin_tran()` 返回 `std::shared_ptr<TranContext>`。`auto alias = tx;` 只复制句柄，两个句柄共享同一笔事务。通过其中一个提交或回滚后，另一个也不能再读写。编译器会拒绝直接复制或移动 `TranContext` 对象。

每笔事务都要显式调用 `commit()` 或 `abort()`，包括只读事务。句柄离开作用域不会自动结束事务。发生写冲突时，`commit()` 返回 `false`（Python 为 `False`），整笔事务已经取消，无需再调用 `abort()`。

同一个迭代器应串行使用。调用 `clear()` 前，先结束本库所有事务、销毁迭代器并暂停其他线程对本库的访问。只要还有一笔活跃事务，清库就会被拒绝。清空成功后可以继续读写。若在删除文件时失败，部分数据可能已经被删除，请处理错误后重试或销毁实例。

### 📦 从旧版 SDK 升级

以上规则对应当前仓库源码。首页提供的 C++ v0.0.1 和 Python v0.1.0 是独立发布的预编译包，接口和线程检查可能有差异。更新仓库不会替换已安装的 SDK。

当前源码已移除实验性 `IsolationLevel::SERIALIZABLE`（Python 为 `IsolationLevel.SERIALIZABLE`）。升级前请根据下表重新选择隔离级别。旧编号 `3` 会被拒绝，系统不会自动降级为可重复读。若业务要求可串行化，当前三个级别都无法提供这一保证。


<a id="choosing-read-write-mode"></a>

## 🧭 如何选择读写方式

需要把多次修改一起提交或回滚时，使用 `begin_tran()` 并选择隔离级别。下表使用 C++ 枚举名。Python 推荐使用 `READ_UNCOMMITTED`、`READ_COMMITTED` 和 `REPEATABLE_READ`，也兼容下表中的 C++ 拼写。

| 方式 | 读取表现 | 写入与结束方式 | 事务版本号如何分配 | 查询版本上限 | 允许读取其他事务未提交的修改吗 | 已回滚记录 |
| --- | --- | --- | --- | --- | --- | --- |
| **直接操作** | 每次独立查询 | 每次写入独立提交 | 单次写入或删除分配一个新 ID，非空批次共用一个新 ID，查询不分配 ID | 普通点查和批查不限版本 | 允许 | 排除 |
| **读未提交** `READ_UNOP_COMMITTED` | 每次重新查询，读到的修改可能被回滚 | 立即写入，显式提交或回滚 | 同一事务共用一个 ID | 不限版本 | 允许 | 排除 |
| **读已提交** `READ_OP_COMMITTED` | 优先读自己的修改，每次重查其他已提交的值 | 先暂存，提交时检查写冲突，也可回滚 | 同一事务共用一个 ID | 不限版本 | 不允许 | 排除 |
| **可重复读** `REPEATABLE_READ` | 优先读自己的修改，同一 key 保留首次结果，包括“不存在” | 先暂存，提交时检查写冲突，也可回滚 | 同一事务共用一个 ID | 首次查询以本事务 ID 为上限，之后复用缓存 | 不允许 | 排除 |

- **版本选择**　显式事务在创建时获得 ID，提交顺序可以不同。不限版本（上限为 `0`）时，依然选择同一 key 可见记录中 ID 最大的版本。若只有版本 5 和 6 可见，即使事务 5 更晚写入，普通查询仍选版本 6。
- **写冲突**　读已提交和可重复读只检查准备写入或删除的 key。若事务 5 暂存了 `k`，随后 `db.remove("k")` 写入版本 6，事务 5 提交时就会失败。仅查询过的 key 发生变化不会单独导致提交失败。
- **读取范围**　可重复读保证单个 key 的重复查询结果，不提供跨所有 key 的一致快照。`get_batch()` 保留输入顺序、重复 key 和缺失项，也不保证整批读取同一快照。
- **回滚过滤**　所有读取都排除已回滚版本。引擎内部用 `is_aborted(id)` 检查回滚状态。读已提交和可重复读还会通过 `should_skip_read()` 排除其他活跃事务的版本。


<a id="advanced-testing"></a>

## 🧪 进阶：源码构建与恢复测试

### 🧰 从源码构建 SDK（可选）

在 KopiDB 源码仓库根目录执行，需要 C++20 编译器和 [Xmake](https://xmake.io)：

```bash
./scripts/package_cpp.sh
```

脚本在临时源码副本中构建，压缩包输出到 `dist/`，不改变原工作区的构建模式。也可只构建、安装共享库及接入配置：

```bash
KOPIDB_PREFIX="$HOME/.local/kopidb"

xmake f -m release
xmake build kopidb_shared
xmake install -o "$KOPIDB_PREFIX" kopidb_shared
```

环境安装步骤见教程的 [Lab 0](https://vanilla-beauty.github.io/tiny-lsm/book/lab0-env.html)。构建与打包的职责、设计取舍和发布附件准备见[打包说明](packaging.md)。

### 🧪 运行模块测试

在 KopiDB 源码仓库根目录执行：

```bash
xmake build test_skiplist
xmake run test_skiplist
```

手动选择测试与查看源码覆盖率的方法见[测试覆盖率说明](coverage.md)。

### 🔁 恢复测试开关

**`commit()` 的测试参数**：正常业务使用 `tx->commit()`，`test_fail` 默认为 `false`。`commit(true)` 仅供恢复测试：暂存型事务确认提交日志写出后，故意跳过修改的应用，仍登记提交并返回 `true`，由测试关闭重启来验证日志重放。这个 `true` 不表示当前实例的数据已经更新；开关不会主动终止进程，读未提交事务会忽略它并正常提交。
