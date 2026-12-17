# KopiDB C++ SDK

This package contains a prebuilt database library for **macOS arm64**. Compile your C++ application using the headers and shared library from the same package.

本包提供 **macOS arm64** 的预编译数据库。请使用同一个包中的头文件和共享库编译自己的 C++ 程序。

## 📦 Requirements and contents / 使用要求与文件

Use a C++20-capable compiler and either Xmake or CMake. Check [BUILD-INFO.txt](BUILD-INFO.txt) for this artifact's build environment and the library's minimum macOS version.

需要支持 C++20 的编译器，以及 Xmake 或 CMake，任选一种。具体构建环境和最低系统版本见 [BUILD-INFO.txt](BUILD-INFO.txt)。

```text
kopidb/
├── include/kopidb/       # Headers / 头文件
├── lib/libkopidb.so      # Prebuilt library / 已编译的库
├── xmake.lua            # Xmake integration / 接入配置
├── KopiDBConfig.cmake    # CMake integration / 接入配置
├── BUILD-INFO.txt
├── LICENSE
└── licenses/            # Dependency licenses / 依赖许可
```

## 💻 Your application / 你的程序

Rename the extracted folder to `kopidb` and place it at `third_party/kopidb` inside your project. Save the following as your own `main.cpp`:

将解压目录命名为 `kopidb`，放到自己项目的 `third_party/kopidb`。以下保存为自己的 `main.cpp`：

```cpp
#include <lsm/engine.h>
#include <iostream>

int main() {
  kopidb::LSM db("my-data");
  db.put("name", "Alice");
  if (auto value = db.get("name")) {
    std::cout << *value << '\n';
  }
}
```

## 🛠️ Xmake

Add this to **your project's** `xmake.lua`. Do not edit the SDK's copy.

在**自己项目的** `xmake.lua` 中配置；无需修改 SDK 内的文件。

```lua
includes("third_party/kopidb")

target("my_app")
    set_kind("binary")
    add_files("main.cpp")
    add_deps("kopidb")
```

```bash
xmake
xmake run my_app
```

This integration sets dependent targets to C++20. / 此接入配置将依赖 KopiDB 的目标设置为 C++20。

## 🔧 CMake

Alternatively, use this **project-level** `CMakeLists.txt`:

也可以在**自己的项目**中使用以下 `CMakeLists.txt`：

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_app LANGUAGES CXX)

find_package(KopiDB CONFIG REQUIRED
    PATHS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/kopidb"
    NO_DEFAULT_PATH)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE KopiDB::KopiDB)
```

```bash
cmake -S . -B build
cmake --build build
./build/my_app
```

## ⚙️ Runtime and configuration / 运行与配置

- Keep the SDK's shared library available at runtime. Reconfigure and rebuild your application after moving the SDK.
- The example stores data in `my-data/` under its working directory. No configuration file is required; default-configuration messages on the first run are expected. WiscKey is disabled by default.
- For custom settings, put [config.toml](https://github.com/QinWenYan1/KopiDB/blob/main/config.toml) in your application's working directory.

- 运行时仍需要 SDK 中的共享库。移动 SDK 后，请重新配置并构建程序。
- 示例数据位于运行目录的 `my-data/`。默认使用不需要配置文件，首次运行可能打印默认配置提示；WiscKey 默认关闭。
- 自定义参数时，将 [config.toml](https://github.com/QinWenYan1/KopiDB/blob/main/config.toml) 放到程序的工作目录。

## 🧵 Transactions / 事务

Choose `READ_UNCOMMITTED`, `READ_COMMITTED`, or `REPEATABLE_READ` from `kopidb::IsolationLevel`. One thread may open multiple transactions. Use and finish each transaction on its creating thread. Call `tx->commit()` or `tx->abort()`. Direct writes through `db` survive a transaction rollback.

从 `kopidb::IsolationLevel` 选择读未提交、读已提交或可重复读。同一线程可以开启多笔事务，每笔事务都要由创建线程操作，并调用 `tx->commit()` 或 `tx->abort()` 结束。直接通过 `db` 写入的数据不会随事务回滚。

**Upgrading to v0.2.0**　Recompile and relink your application. Use `tx->get_tranc_id()` and `tx->get_isolation_level()` to read transaction information. See the [English overview](https://github.com/QinWenYan1/KopiDB/blob/main/README.en.md#concurrency-and-transactions).

**升级到 v0.2.0**　请重新编译并链接应用。通过 `tx->get_tranc_id()` 和 `tx->get_isolation_level()` 查询事务信息。详见[升级对照表](https://github.com/QinWenYan1/KopiDB/blob/main/docs/usage.md#upgrade-v020)。
