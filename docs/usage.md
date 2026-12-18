# KopiDB 使用指南

[← 返回项目主页](../README.md#tools-and-docs)

本页示例使用 [KopiDB v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.2.0) 的 Python 和 C++ 接口。可下载预编译包或[从源码构建](#advanced-testing)。已有项目请先看[升级对照表](#upgrade-v020)。

## 🧭 目录

- [🐍 Python 使用方法](#python-sdk)
  - [📥 PyPI 安装](#python-install) · [GitHub 直链](#python-github) · [离线安装](#python-offline)
  - [🔑 文本、字节与批量操作](#python-data)
  - [🧾 自动和手动管理事务](#python-transactions)
- [📦 C++ 下载与接入](#download-and-use)
- [🛠️ 使用 Xmake](#xmake)
- [🔧 使用 CMake](#cmake)
- [⚙️ 运行配置](#configuration)
- [💻 C++ 使用示例](#cpp-example)
- [🧵 并发与事务](#concurrency-and-transactions)
  - [📦 升级到 v0.2.0](#upgrade-v020)
- [🧭 如何选择读写方式](#choosing-read-write-mode)
- [🧪 源码构建与模块测试](#advanced-testing)

<a id="python-sdk"></a>

## 🐍 Python 使用方法

[KopiDB 0.2.0](https://pypi.org/project/kopidb/0.2.0/) 包含数据库引擎，面向 Apple Silicon Mac 和标准 arm64 CPython 3.13。最低部署目标为 macOS 15.0，实际测试环境为 macOS 27.2。以下三种方式任选一种。

> [v0.1.0 的 wheel](https://github.com/QinWenYan1/KopiDB/releases/tag/v0.1.0) 与发布的校验值不一致，请勿安装该附件。

<a id="python-install"></a>

### 📥 从 PyPI 安装

**虚拟环境可选。** 如果当前 Python 或 Conda 环境符合上述要求且允许安装包，可跳过下面两行。想隔离项目依赖，或安装时遇到 `externally-managed-environment` 提示，可在项目目录创建并激活虚拟环境。

```bash
python3.13 -m venv .venv
source .venv/bin/activate
```

在选定的环境中安装 KopiDB。

```bash
pip install kopidb
```

将[首页示例](../README.md#python-sdk)保存为 `demo.py`，用安装 KopiDB 的 Python 运行，确认输出 `Alice`。如果电脑上有多个 Python 版本，可用同一个解释器完成安装和运行。

| 使用场景 | 安装 | 运行 |
| --- | --- | --- |
| 当前环境（包括已激活的 Conda 环境） | `python -m pip install kopidb` | `python demo.py` |
| 使用项目的 `.venv`，无需激活 | `.venv/bin/python -m pip install kopidb` | `.venv/bin/python demo.py` |

要复现本文档中的版本，可改用 `pip install kopidb==0.2.0`。如果 pip 报告找不到匹配的发行包，请先运行 `python -c "import platform; print(platform.python_implementation(), platform.python_version(), platform.machine())"` 核对当前解释器、版本和架构。

<a id="python-github"></a>

### 🔗 从 GitHub 安装

也可在[选定的 Python 环境](#python-install)中直接安装 GitHub 上与 PyPI 相同的 v0.2.0 wheel。请保留链接末尾的 `#sha256=…`，让 pip 在安装前核对下载内容。

```bash
python -m pip install "https://github.com/QinWenYan1/KopiDB/releases/download/v0.2.0/kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl#sha256=4c5f05606d41cacfc3a35e8c34b7ccc42b62b7b0b4f9b7813c8b832668ed1f96"
```

<a id="python-offline"></a>

### 📦 离线安装

将 [v0.2.0 wheel](https://github.com/QinWenYan1/KopiDB/releases/download/v0.2.0/kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl) 和 [SHA-256 文件](https://github.com/QinWenYan1/KopiDB/releases/download/v0.2.0/kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl.sha256) 拷贝到目标机器的同一目录。在该目录中执行以下命令，校验通过后会创建虚拟环境并从本地安装。

```bash
shasum -a 256 -c kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl.sha256 &&
  python3.13 -m venv .venv &&
  .venv/bin/python -m pip install --no-index --no-deps ./kopidb-0.2.0-cp313-cp313-macosx_15_0_arm64.whl
```

用 `.venv/bin/python demo.py` 运行[首页示例](../README.md#python-sdk)。

<a id="python-data"></a>

### 🔑 文本、字节与批量操作

`put`、`get`、`remove` 和对应的批量方法都接受文本或字节。文本按 UTF-8 存储，因此 `"name"` 和 `b"name"` 是同一个 key。读取默认返回文本，读图片等任意字节时加 `as_bytes=True`。这也适用于事务和遍历。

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

for key, value in db.begin(as_bytes=True):
    print(key, value)
```

- **读取**　查不到返回 `None`。批量读取和遍历用同一模式返回 key 和 value。默认读取遇到无效 UTF-8 时抛出 `UnicodeDecodeError`。
- **写入**　不支持的参数类型抛出 `TypeError`，空 key 或空 value 抛出 `ValueError`。批量参数有错时整批都不会写入。
- **维护**　`flush()` 刷一张内存表，`flush_all()` 刷完所有待刷表。使用 `clear()` 前请阅读[清库条件](#concurrency-and-transactions)。

<a id="python-transactions"></a>

### 🧾 自动和手动管理事务

一段代码成功时提交、出错时回滚，适合用 `with`。需要自己决定何时结束事务时，可以手动调用 `commit()` 或 `abort()`。传入 `IsolationLevel` 的枚举成员，三种级别的区别见[读写方式对照表](#choosing-read-write-mode)。

```python
from kopidb import IsolationLevel, LSM

db = LSM("python-transactions")

# 自动管理。正常退出时一起提交两次修改。
with db.begin_tran(IsolationLevel.READ_COMMITTED) as tx:
    tx.put("name", "小陈")
    tx.put("city", "上海")
assert db.get("name") == "小陈"

# 手动管理。撤销这次修改，上一笔提交的值仍然可见。
tx = db.begin_tran(IsolationLevel.REPEATABLE_READ)
tx.put("name", "临时值")
tx.abort()
assert db.get("name") == "小陈"
```

| 场景 | 使用 `with` | 手动管理 |
| --- | --- | --- |
| 正常结束 | 退出时自动提交 | 调用 `tx.commit()`，成功返回 `True` |
| 业务代码抛出异常 | 异常离开代码块时尝试回滚，继续抛出原异常。回滚失败的信息附在原异常上 | 由调用方决定是否调用 `tx.abort()` |
| 写冲突 | 退出时抛出 `RuntimeError`，整笔事务已取消 | `tx.commit()` 返回 `False`，无需再回滚 |

**同一笔事务只选择一种结束方式。** 在 `with` 内对同一个句柄调用 `commit()`、`abort()` 或再次进入 `with` 会抛出 `RuntimeError`。不同事务可以嵌套，内层提交后，外层回滚不会撤销内层的写入。如果在块内捕获了异常并正常退出，仍会自动提交。

如果提交过程本身抛出异常，提交日志可能已经写出。`with` 会直接传递该异常。请先核实结果，避免对同一笔事务再次提交或回滚。

<a id="download-and-use"></a>

## 📦 C++ 下载与接入

预编译 SDK 面向 **Apple Silicon Mac（macOS 18.0 及以上）**，需要支持 C++20 的编译器。包内的 `BUILD-INFO.txt` 记录了构建环境和最低系统版本。

将 [C++ SDK v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/download/v0.2.0/kopidb-0.2.0-macos-arm64.tar.gz) 和 [SHA-256 文件](https://github.com/QinWenYan1/KopiDB/releases/download/v0.2.0/kopidb-0.2.0-macos-arm64.tar.gz.sha256) 下载到同一目录，执行以下命令校验并解压。

```bash
shasum -a 256 -c kopidb-0.2.0-macos-arm64.tar.gz.sha256 &&
  tar -xzf kopidb-0.2.0-macos-arm64.tar.gz
```

将解压出的目录改名为 `kopidb`，然后按使用场景选择位置。

- **试跑示例**　将 `kopidb/` 和 `main.cpp` 放在同一目录，运行[首页的 Apple Clang 命令](../README.md#download-and-use)。运行时保留 `demo` 旁边的 `kopidb/` 目录，程序从其中加载动态库。
- **接入项目**　将 `kopidb/` 放在项目的 `third_party/` 下，选择下方的 Xmake 或 CMake 配置。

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

下面使用 v0.2.0 在同一个数据库实例中演示五类用法。示例省略提交结果处理，实际使用时请检查返回值。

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
  auto tx = db.begin_tran(IsolationLevel::READ_COMMITTED);
  std::cout << "事务 ID = " << tx->get_tranc_id() << '\n';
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

同一进程内，多个线程可以共享一个数据库实例。**同一线程可以在同一个或不同的数据库中同时开启多笔事务。** 每笔事务只能由创建它的线程使用。其他线程尝试读写、结束事务或查询事务信息时，C++ 会抛出 `std::logic_error`，Python 会抛出 `RuntimeError`。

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

C++ 和 Python 手动模式都要显式结束事务，包括只读事务。仅释放句柄不会自动提交或回滚。手动提交遇到写冲突时，`commit()` 返回 `false`（Python 为 `False`），整笔事务已经取消。Python 也可以用 [`with` 自动结束事务](#python-transactions)。

同一个迭代器应串行使用。调用 `clear()` 前，先结束本库所有事务、销毁迭代器并暂停其他线程对本库的访问。只要还有一笔活跃事务，清库就会被拒绝。清空成功后可以继续读写。若在删除文件时失败，部分数据可能已经被删除，请处理错误后重试或销毁实例。

<a id="upgrade-v020"></a>

### 📦 升级到 v0.2.0

**C++** 从 v0.0.1 升级时，请一起替换头文件和共享库，重新配置、编译并链接应用。**Python** 从 v0.1.0 升级时，请在运行程序的虚拟环境中安装新版 wheel，重启已加载旧扩展的解释器。

| 旧用法 | v0.2.0 的写法 |
| --- | --- |
| `READ_UNOP_COMMITTED`、`READ_OP_COMMITTED` | 分别改用 `READ_UNCOMMITTED`、`READ_COMMITTED`。旧拼写已移除，编号仍为 0、1 |
| `REPEATABLE_READ` | 名称和编号 2 保持不变 |
| 实验性的 `SERIALIZABLE` | 已移除。旧编号 3 会被拒绝。三种现有级别都不提供可串行化保证 |
| C++ 直接构造或按值复制事务对象 | 调用 `db.begin_tran(level)` 创建，复制返回的 `shared_ptr` 可共享句柄 |
| C++ 直接读取 `tx->tranc_id_`、`tx->isolation_level_` | 改为 `tx->get_tranc_id()`、`tx->get_isolation_level()`。内部状态已私有化 |
| C++ 带参数提交 | 业务代码统一调用 `tx->commit()`，提交接口不再接受参数 |
| Python 手动管理事务 | 原用法保留，可改用 `with db.begin_tran(level) as tx:` |

两端都能查询隔离级别。事务 ID 的只读接口仅在 C++ SDK 提供，返回值为创建这笔事务时分配的编号。

<a id="choosing-read-write-mode"></a>

## 🧭 如何选择读写方式

需要把多次修改一起提交或回滚时，使用 `begin_tran()` 并选择隔离级别。两端枚举名一致。例如读已提交在 C++ 中写作 `IsolationLevel::READ_COMMITTED`，在 Python 中写作 `IsolationLevel.READ_COMMITTED`。

| 方式 | 读取表现 | 写入与结束方式 | 事务版本号如何分配 | 查询版本上限 | 允许读取其他事务未提交的修改吗 | 已回滚记录 |
| --- | --- | --- | --- | --- | --- | --- |
| **直接操作** | 每次独立查询 | 每次写入独立提交 | 单次写入或删除分配一个新 ID，非空批次共用一个新 ID，查询不分配 ID | 普通点查和批查不限版本 | 允许 | 排除 |
| **读未提交** `READ_UNCOMMITTED` | 每次重新查询，读到的修改可能被回滚 | 立即写入，回滚后隐藏本事务的版本 | 同一事务共用一个 ID | 不限版本 | 允许 | 排除 |
| **读已提交** `READ_COMMITTED` | 优先读自己的修改，每次重查其他已提交的值 | 先暂存，提交时检查写冲突，也可回滚 | 同一事务共用一个 ID | 不限版本 | 不允许 | 排除 |
| **可重复读** `REPEATABLE_READ` | 优先读自己的修改，同一 key 保留首次结果，包括“不存在” | 先暂存，提交时检查写冲突，也可回滚 | 同一事务共用一个 ID | 首次查询以本事务 ID 为上限，之后复用缓存 | 不允许 | 排除 |

- **版本选择**　显式事务在创建时获得 ID，提交顺序可以不同。不限版本（上限为 `0`）时，依然选择同一 key 可见记录中 ID 最大的版本。若只有版本 5 和 6 可见，即使事务 5 更晚写入，普通查询仍选版本 6。
- **写冲突**　读已提交和可重复读只检查准备写入或删除的 key。若事务 5 暂存了 `k`，随后 `db.remove("k")` 写入版本 6，事务 5 提交时就会失败。仅查询过的 key 发生变化不会单独导致提交失败。
- **读取范围**　可重复读保证单个 key 的重复查询结果，不提供跨所有 key 的一致快照。`get_batch()` 保留输入顺序、重复 key 和缺失项，也不保证整批读取同一快照。
- **回滚过滤**　所有读取都排除已回滚版本。引擎内部用 `is_aborted(id)` 检查回滚状态。读已提交和可重复读还会通过 `should_skip_read()` 排除其他活跃事务的版本。


<a id="advanced-testing"></a>

## 🧪 源码构建与模块测试

### 🧰 从源码构建 SDK（可选）

在 Apple Silicon Mac 上准备 C++20 编译器和 [Xmake](https://xmake.io)。在仓库根目录按需选择一条命令，Python 还需要标准 arm64 CPython 3.13。

```bash
./scripts/package_cpp.sh   # 生成 C++ SDK 压缩包
./sdk/build_python_sdk.sh  # 生成包含引擎的 Python wheel
```

两个脚本分别在临时目录构建，输出到 `dist/`，不改变原工作区的构建模式。安装自己构建的 Python 包时，在仓库根目录执行以下命令，确保 `dist/` 中只有一个匹配的 wheel。

```bash
python3.13 -m venv .venv
.venv/bin/python -m pip install --no-index --no-deps ./dist/kopidb-0.2.0-cp313-cp313-macosx_*_arm64.whl
```

若只需要安装 C++ 共享库和接入配置，也可以执行以下命令。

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
