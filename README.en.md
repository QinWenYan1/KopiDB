# KopiDB

<p align="center">
  <img src="assets/kopidb-logo.png" alt="KopiDB pixel-art coffee logo" width="720">
</p>

[简体中文](README.md) | **English**

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://isocpp.org/wiki/faq/cpp20) [![PyPI version](https://img.shields.io/pypi/v/kopidb.svg)](https://pypi.org/project/kopidb/) [![SDK](https://img.shields.io/badge/SDK-macOS_arm64-lightgrey.svg)](https://github.com/QinWenYan1/KopiDB/releases) [![Build](https://img.shields.io/badge/build-Xmake-green.svg)](https://xmake.io)

KopiDB is an **embedded LSM-tree key-value database in C++20**, built for learning and experimentation on the [tiny-lsm](https://github.com/Vanilla-Beauty/tiny-lsm) code framework and labs. Applications access data through its library interface, without running a separate server.

- **Data access**: CRUD, batch operations, ordered iteration, and range queries.
- **Transactions and storage**: MVCC reads, transaction commit and rollback, SST files, and WAL replay and recovery.
- **Read and compaction optimizations**: Bloom filters, a block cache, WiscKey value separation, and reuse of existing VLog references during compaction.

## 🧭 Contents

- [🐍 Python Quick Start](#python-sdk)
- [📦 C++ Quick Start](#download-and-use)
- [🧵 Transactions and Threads](#concurrency-and-transactions)
- [📚 Documentation](#tools-and-docs)
- [⚡ Optimization Notes](#optimizations)
- [📖 LSM and Learning Resources](#learning-docs)
- [🙏 Origins and Acknowledgements](#acknowledgements)

<a id="python-sdk"></a>

## 🐍 Python Quick Start

Use **Apple Silicon (macOS 15.0+) and standard arm64 CPython 3.13**. The package includes the database engine.

**A virtual environment is optional.** If your current Python or Conda environment allows package installation, install directly from [PyPI](https://pypi.org/project/kopidb/).

```bash
pip install kopidb
```

Save this as `demo.py` and run `python demo.py` in the same environment where you installed KopiDB. It prints `Alice`.

> If you installed KopiDB in [`.venv`](docs/usage.md#python-install), run `.venv/bin/python demo.py` directly without activating the environment.

```python
import kopidb

db = kopidb.LSM("my-data")
db.put("name", "Alice")
print(db.get("name"))  # Alice
db.put("name", "Bob")
db.remove("name")
```

[Other installation options](docs/usage.md#python-github) · [Text, bytes, and batches](docs/usage.md#python-data) · [Automatic commit and rollback](docs/usage.md#python-transactions) (Chinese)

<a id="build-and-test"></a>
<a id="download-and-use"></a>
<a id="cpp-example"></a>

## 📦 C++ Quick Start

On **Apple Silicon (macOS 18.0+)**, download the [C++ SDK v0.2.0](https://github.com/QinWenYan1/KopiDB/releases/download/v0.2.0/kopidb-0.2.0-macos-arm64.tar.gz) and [verify and extract it](docs/usage.md#download-and-use). Rename the extracted directory to `kopidb` and create `main.cpp` next to it.

```cpp
#include <lsm/engine.h>
#include <iostream>

int main() {
  kopidb::LSM db("my-data");
  db.put("name", "Alice");
  if (auto value = db.get("name")) {
    std::cout << *value << '\n';  // Alice
  }
  db.put("name", "Bob");
  db.remove("name");
}
```

Run this in the directory containing `main.cpp` with Apple Clang. The SDK includes the prebuilt database library.

```bash
clang++ -std=c++20 main.cpp -Ikopidb/include/kopidb \
  kopidb/lib/libkopidb.so -Wl,-rpath,@loader_path/kopidb/lib -o demo && ./demo
```

For an existing project, see [Xmake](docs/usage.md#xmake) or [CMake](docs/usage.md#cmake). Both examples store data in `my-data/` under the current directory. See [configuration](docs/usage.md#configuration) for custom settings.

<a id="concurrency-and-transactions"></a>
<a id="choosing-read-write-mode"></a>

## 🧵 Transactions and threads

<details>
<summary>Example · Write two keys in one transaction</summary>

**Python** — Append this to `demo.py`. A normal exit commits. An exception leaving the block triggers a rollback attempt.

```python
with db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED) as tx:
    tx.put("user:1", "Alice")
    tx.put("user:2", "Bob")
```

**C++** — Insert this before the closing brace of `main()`. Check the return value of `commit()` in application code.

```cpp
auto tx = db.begin_tran(kopidb::IsolationLevel::REPEATABLE_READ);
tx->put("user:1", "Alice");
tx->put("user:2", "Bob");
tx->commit();
```

</details>

Multiple threads can share a DB instance. One thread can have several active transactions. Use and finish each transaction on its creating thread. C++ callers must call `commit()` or `abort()`. Python callers can also use `with`.

- **Transaction scope** — Use `tx->put()` to write within a transaction. A direct `db.put()` commits independently and survives `tx->abort()`.
- **Reads and deletes** — Ordinary reads may see pending changes from read-uncommitted transactions. Writes require nonempty keys and values. Use `remove()` for deletion. Use each iterator serially.

v0.2.0 uses `READ_UNCOMMITTED`, `READ_COMMITTED`, and `REPEATABLE_READ` in both SDKs. The experimental `SERIALIZABLE` option has been removed. Rebuild C++ applications with matching headers and libraries. See the [migration guide](docs/usage.md#upgrade-v020) and the [complete example](docs/usage.md#cpp-example).

<a id="tools-and-docs"></a>

## 📚 Documentation

Detailed guides and study notes are currently in Chinese.

| What you want to learn | Guide |
| --- | --- |
| Integration, configuration, complete API examples, and transactions | [Usage manual](docs/usage.md) |
| LSM principles, trade-offs, use cases, and papers | [LSM overview](docs/lsm-overview.md) |
| Implemented optimizations and how their gains were measured | [Optimization case studies](docs/optimizations.md) |
| How to interpret throughput, average latency, and P99 | [Benchmark study notes](docs/benchmarks.md) |
| Which source lines the tests execute | [Coverage tool](docs/coverage.md) |
| Records, versions, and blocks inside an ordinary SST | [SST visualization](docs/Sst_visualize_tool.md) |
| SDK builds, package layout, and releases | [Build and packaging](docs/packaging.md) |
| Reading RocksDB source code | [Study notes index](docs/rocksdb/README.md) |

<a id="optimizations"></a>

## ⚡ Optimization Notes

- **Flush completion notification order**: Use the existing order of IDs within one batch to reduce repeated scans in the transaction manager.
- **Reuse VLog references during compaction**: Copy existing references directly, avoiding value reconstruction and repeated VLog appends.
- **Aborted versions**: Flush and compaction skip versions from rolled-back transactions. [Flush, compaction, and lookup measurements](docs/optimizations.md#aborted-versions) (Chinese).

The [case studies](docs/optimizations.md) explain the scenarios, architectural changes, code locations, test conditions, and before/after measurements. Results apply to the workloads described there.

<a id="what-is-lsm"></a>
<a id="why-lsm"></a>
<a id="use-cases"></a>
<a id="learning-docs"></a>

## 📖 LSM and Learning Resources

An LSM-tree first organizes writes in memory, then produces sorted SST files in batches and manages its levels through compaction. This supports write-throughput-oriented designs while introducing read amplification, write amplification, and background compaction costs.

The [LSM overview](docs/lsm-overview.md) covers the principles, trade-offs, use cases, and related papers. The [RocksDB study notes](docs/rocksdb/README.md) provide a chapter index and recommended reading order.

<a id="acknowledgements"></a>

## 🙏 Origins and Acknowledgements

KopiDB is based on the code framework and [labs](https://vanilla-beauty.github.io/tiny-lsm/book/) provided by [Vanilla-Beauty/tiny-lsm](https://github.com/Vanilla-Beauty/tiny-lsm). The project builds on that foundation with lab implementations, fixes, optimizations, and SDK packaging. Thank you to the original author for sharing the code and teaching materials.

Thanks also to RocksDB and the LSM-tree and WiscKey research and open-source resources that support this learning work. See [LICENSE](LICENSE) for the project license.
