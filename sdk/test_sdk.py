import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import kopidb


class DatabaseTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "db"
        self.db = kopidb.LSM(path=str(self.path))
        # 先关闭引擎，再让 TemporaryDirectory 删除它正在使用的数据目录。
        self.addCleanup(delattr, self, "db")

    def reopen(self):
        del self.db
        self.db = kopidb.LSM(str(self.path))

    def test_flush_and_reopen(self):
        self.db.put("名字", "小林")
        self.db.flush()
        # 关闭数据库也会自动刷盘，因此先验证显式调用已经生成 SST。
        first_files = set(self.path.glob("sst_*"))
        self.assertTrue(first_files)
        self.db.remove("名字")
        self.db.put("头像", b"\xff\x00")
        self.db.flush_all()
        self.assertTrue(set(self.path.glob("sst_*")) - first_files)

        self.reopen()
        self.assertIsNone(self.db.get("名字"))
        self.assertEqual(self.db.get("头像", as_bytes=True), b"\xff\x00")
        self.assertEqual(list(self.db.begin(as_bytes=True)), [("头像".encode(), b"\xff\x00")])

    def test_clear_and_reuse(self):
        self.db.put("disk", "old")
        self.db.flush_all()
        self.db.put("memory", "old")
        self.assertEqual(list(self.db.begin()), list(self.db.begin(0)))
        self.db.clear()
        self.assertEqual(list(self.db.begin()), [])
        self.assertEqual(list(self.db.end()), [])
        self.db.put("fresh", "新值")
        self.reopen()
        self.assertEqual(list(self.db.begin()), [("fresh", "新值")])

    def test_clear_rejects_active_transaction(self):
        self.db.put("key", "old")
        tx = self.db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED)
        tx.put("key", "new")
        with self.assertRaises(RuntimeError):
            self.db.clear()
        self.assertEqual(self.db.get("key"), "old")
        self.assertTrue(tx.commit())
        self.assertEqual(self.db.get("key"), "new")
        self.db.clear()
        self.assertIsNone(self.db.get("key"))

    def test_binary_crud(self):
        # 相同前缀的两个 key 用来检测零字节处是否发生了截断。
        key = b"k\x00\xff"
        self.db.put(b"k", b"prefix")
        self.db.put(key, b"\xff\x00")
        self.assertEqual(self.db.get(key, as_bytes=True), b"\xff\x00")
        self.db.put(key, b"\x00new\xff")
        self.assertEqual(self.db.get(key, as_bytes=True), b"\x00new\xff")
        self.db.remove(key)
        self.assertIsNone(self.db.get(key, as_bytes=True))
        self.assertEqual(self.db.get(b"k", as_bytes=True), b"prefix")

    def test_text_and_bytes_share_keys_across_reads(self):
        key, value = "名字", "小林"
        raw_key, raw_value = key.encode(), value.encode()
        self.db.put(key, value)
        self.assertEqual(self.db.get(raw_key), value)
        self.assertEqual(self.db.get(key, as_bytes=True), raw_value)
        self.assertIsNone(self.db.get("missing"))
        self.assertEqual(self.db.get_batch([key, "missing", raw_key]),
                         [(key, value), ("missing", None), (key, value)])
        self.assertEqual(self.db.get_batch([key, "missing"], as_bytes=True),
                         [(raw_key, raw_value), (b"missing", None)])
        self.assertEqual(list(self.db.begin()), [(key, value)])
        self.assertEqual(list(self.db.begin(0, as_bytes=True)), [(raw_key, raw_value)])
        self.db.put_batch([(raw_key, "更新"), ("new", b"ok")])
        self.assertEqual(self.db.get_batch([key, "new"]), [(key, "更新"), ("new", "ok")])
        self.db.remove_batch([key, b"new"])
        self.assertEqual(list(self.db.begin()), [])

    def test_binary_read_mode_and_decode_errors(self):
        self.db.put_batch([("name", "小林"), ("头像", b"\xff\x00")])
        self.assertEqual(self.db.get("name"), "小林")
        self.assertEqual(self.db.get_batch(["name", "头像"], as_bytes=True),
                         [(b"name", "小林".encode()), ("头像".encode(), b"\xff\x00")])
        with self.assertRaises(UnicodeDecodeError):
            self.db.get("头像")
        with self.assertRaises(UnicodeDecodeError):
            self.db.get_batch(["头像"])
        with self.assertRaises(UnicodeDecodeError):
            list(self.db.begin())
        self.db.put(b"\xffkey", "ok")
        self.assertEqual(dict(self.db.begin(as_bytes=True)),
                         {b"name": "小林".encode(), "头像".encode(): b"\xff\x00", b"\xffkey": b"ok"})

    def test_transaction_uses_same_text_mode(self):
        tx = self.db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED)
        tx.put("名字", "小林")
        self.assertEqual(tx.get("名字"), "小林")
        self.assertEqual(tx.get("名字".encode(), as_bytes=True), "小林".encode())
        tx.put("头像", b"\xff")
        with self.assertRaises(UnicodeDecodeError):
            tx.get("头像")
        self.assertEqual(tx.get("头像", as_bytes=True), b"\xff")
        tx.remove("名字")
        self.assertIsNone(tx.get("名字"))
        self.assertTrue(tx.commit())
        self.assertEqual(self.db.get("头像", as_bytes=True), b"\xff")

    def test_scalar_is_not_a_batch(self):
        self.db.put("a", "original")
        for call in (self.db.remove_batch, self.db.get_batch, self.db.put_batch):
            with self.assertRaises(TypeError):
                call("ab")
        with self.assertRaises(TypeError):
            self.db.put_batch(["ab"])
        self.assertEqual(self.db.get("a"), "original")

    def test_point_input_errors(self):
        for bad in (123, None, bytearray(b"k")):
            with self.subTest(input=bad):
                with self.assertRaises(TypeError):
                    self.db.put(b"key", bad)
                with self.assertRaises(TypeError):
                    self.db.put(bad, b"value")
                with self.assertRaises(TypeError):
                    self.db.get(bad)
                with self.assertRaises(TypeError):
                    self.db.remove(bad)
        for key, value in [(b"", b"value"), (b"key", b"")]:
            with self.assertRaises(ValueError):
                self.db.put(key, value)
        with self.assertRaises(ValueError):
            self.db.remove(b"")

    def test_batch_results_preserve_keys_order_and_misses(self):
        key, value = b"\xff\x00k", b"\xff\x00"
        self.db.put_batch([(b"other", b"second"), (key, value)])
        self.assertEqual(
            self.db.get_batch([key, b"missing", key, b"other"], as_bytes=True),
            [(key, value), (b"missing", None), (key, value), (b"other", b"second")],
        )
        self.db.remove_batch([key, b"other"])
        self.assertEqual(self.db.get_batch([key, b"other"], as_bytes=True), [(key, None), (b"other", None)])
        self.db.put_batch([])
        self.db.remove_batch([])
        self.assertEqual(self.db.get_batch([]), [])

    def test_invalid_batch_never_applies_earlier_items(self):
        self.db.put(b"existing", b"old")
        for bad_entry, error in [
            ((b"bad", 123), TypeError),
            ((None, b"value"), TypeError),
            ((b"bad",), TypeError),
            ((b"bad", b""), ValueError),
            ((b"", b"value"), ValueError),
        ]:
            with self.subTest(entry=bad_entry):
                with self.assertRaises(error):
                    self.db.put_batch([(b"existing", b"new"), (b"fresh", b"new"), bad_entry])
                self.assertEqual(self.db.get(b"existing", as_bytes=True), b"old")
                self.assertIsNone(self.db.get(b"fresh", as_bytes=True))
        for bad_key, error in [(123, TypeError), (b"", ValueError)]:
            with self.assertRaises(error):
                self.db.remove_batch([b"existing", bad_key])
            self.assertEqual(self.db.get(b"existing", as_bytes=True), b"old")
        with self.assertRaises(TypeError):
            self.db.get_batch([b"existing", 123])

    def test_transaction_commit_reads_own_binary_changes(self):
        key = b"k\x00\xff"
        self.db.put(key, b"\xfeold")
        tx = self.db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED)
        self.assertEqual(tx.get(key, as_bytes=True), b"\xfeold")
        tx.remove(key)
        self.assertIsNone(tx.get(key, as_bytes=True))
        tx.put(key, b"\xff\x00new")
        self.assertEqual(tx.get(key, as_bytes=True), b"\xff\x00new")
        self.assertEqual(self.db.get(key, as_bytes=True), b"\xfeold")
        self.assertTrue(tx.commit())
        self.assertEqual(self.db.get(key, as_bytes=True), b"\xff\x00new")

    def test_transaction_abort_preserves_previous_value(self):
        levels = kopidb.IsolationLevel
        # RU 修改已经进入引擎，RC 的修改仍在事务里；两条路径都应恢复旧值。
        for level in (levels.READ_UNCOMMITTED, levels.READ_COMMITTED):
            with self.subTest(level=level):
                self.db.put(b"k", b"\xffold")
                tx = self.db.begin_tran(level)
                tx.remove(b"k")
                tx.put(b"fresh", b"\xfe")
                self.assertIsNone(tx.get(b"k", as_bytes=True))
                self.assertEqual(tx.get(b"fresh", as_bytes=True), b"\xfe")
                self.assertTrue(tx.abort())
                self.assertEqual(self.db.get(b"k", as_bytes=True), b"\xffold")
                self.assertIsNone(self.db.get(b"fresh", as_bytes=True))

    def test_transaction_write_conflict(self):
        level = kopidb.IsolationLevel.READ_COMMITTED
        older = self.db.begin_tran(level)
        newer = self.db.begin_tran(level)
        older.put(b"k", b"old")
        older.put(b"other", b"should not be written")
        newer.put(b"k", b"new")
        self.assertTrue(newer.commit())
        self.assertFalse(older.commit())
        self.assertEqual(self.db.get(b"k", as_bytes=True), b"new")
        self.assertIsNone(self.db.get(b"other", as_bytes=True))

    def test_with_commits_the_original_transaction_and_survives_reopen(self):
        # 进入 with 前暂存的修改和块内的修改应由同一笔事务一起提交。
        level = kopidb.IsolationLevel.READ_COMMITTED
        tx = self.db.begin_tran(level)
        tx.put("before", "pending")
        with tx as current:
            self.assertIs(current, tx)
            self.assertEqual(current.get("before"), "pending")
            current.put("inside", b"\xff\x00")
            self.assertIsNone(self.db.get("before"))
        self.assertEqual(self.db.get("before"), "pending")
        self.assertEqual(self.db.get("inside", as_bytes=True), b"\xff\x00")
        del tx, current
        self.reopen()
        self.assertEqual(self.db.get("before"), "pending")
        self.assertEqual(self.db.get("inside", as_bytes=True), b"\xff\x00")

    def test_with_aborts_on_body_error_and_preserves_the_exception(self):
        # 读未提交已直接写入，另两种级别仍在暂存。三者回滚后都应只读到旧值。
        levels = kopidb.IsolationLevel
        self.db.put("key", "original")
        for level in (levels.READ_UNCOMMITTED, levels.READ_COMMITTED, levels.REPEATABLE_READ):
            with self.subTest(level=level):
                problem = ValueError("invalid input")
                with self.assertRaises(ValueError) as raised:
                    with self.db.begin_tran(level) as tx:
                        tx.remove("key")
                        tx.put("fresh", "pending")
                        raise problem
                self.assertIs(raised.exception, problem)
                self.assertEqual(self.db.get("key"), "original")
                self.assertIsNone(self.db.get("fresh"))
                del tx
                self.reopen()
                self.assertEqual(self.db.get("key"), "original")
                self.assertIsNone(self.db.get("fresh"))

    def test_with_reports_write_conflict_without_partial_commit(self):
        # 新事务先提交同一个 key。外层自动提交必须明确报错，不能悄悄丢掉整笔写入。
        level = kopidb.IsolationLevel.READ_COMMITTED
        with self.assertRaisesRegex(RuntimeError, "write conflict"):
            with self.db.begin_tran(level) as older:
                older.put("key", "old")
                older.put("other", "pending")
                with self.db.begin_tran(level) as newer:
                    newer.put("key", "new")
        self.assertEqual(self.db.get("key"), "new")
        self.assertIsNone(self.db.get("other"))

    def test_with_rejects_manual_end_before_it_can_persist_changes(self):
        # 块内手动提交若先成功，退出时就可能报错却已写入数据。错误应发生在写入前。
        for method in ("commit", "abort"):
            with self.subTest(method=method):
                with self.assertRaisesRegex(RuntimeError, method):
                    with self.db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED) as tx:
                        tx.put("key", "pending")
                        getattr(tx, method)()
                self.assertIsNone(self.db.get("key"))
                self.db.clear()  # 自动回滚已经结束事务，没有残留活跃项。

    def test_with_rejects_reentering_the_same_handle(self):
        # 同一笔事务只有外层负责提交。内层未进入，不能提前结束外层。
        with self.db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED) as tx:
            tx.put("key", "pending")
            with self.assertRaisesRegex(RuntimeError, "already managed"):
                with tx:
                    self.fail("unexpected second entry")
            self.assertIsNone(self.db.get("key"))
        self.assertEqual(self.db.get("key"), "pending")

    def test_with_propagates_commit_error_without_aborting(self):
        # 模拟提交阶段抛错，检查 Python 封装不会随后再发出回滚请求。
        tx = self.db.begin_tran(kopidb.IsolationLevel.REPEATABLE_READ)
        failure = RuntimeError("WAL error")
        with (
            patch.object(tx, "commit", side_effect=failure) as commit,
            patch.object(tx, "abort") as abort,
        ):
            with self.assertRaises(RuntimeError) as raised:
                with tx:
                    tx.put("key", "value")
            self.assertIs(raised.exception, failure)
            commit.assert_called_once_with()
            abort.assert_not_called()
        # 模拟方法没有真正进入引擎，清理仍活跃的测试事务。
        self.assertTrue(tx.abort())

    def test_with_keeps_body_error_when_abort_fails(self):
        # 回滚失败也要看得到原业务异常，并能从附注区分两种失败方式。
        def fail_abort():
            raise RuntimeError("WAL error")

        for failure, detail in ((fail_abort, "WAL error"), (None, "False")):
            with self.subTest(detail=detail):
                tx = self.db.begin_tran(kopidb.IsolationLevel.READ_COMMITTED)
                problem = ValueError("invalid input")
                with patch.object(tx, "abort", side_effect=failure, return_value=False) as abort:
                    with self.assertRaises(ValueError) as raised:
                        with tx:
                            raise problem
                    abort.assert_called_once_with()
                self.assertIs(raised.exception, problem)
                self.assertIn(detail, " ".join(problem.__notes__))
                self.assertTrue(tx.abort())

    def test_transaction_input_errors_leave_transaction_usable(self):
        tx = self.db.begin_tran(kopidb.IsolationLevel.REPEATABLE_READ)
        tx.put(b"valid", b"\x00")
        with self.assertRaises(TypeError):
            tx.put(b"k", 123)
        with self.assertRaises(TypeError):
            tx.put(None, b"value")
        with self.assertRaises(TypeError):
            tx.get(None)
        with self.assertRaises(TypeError):
            tx.remove(None)
        with self.assertRaises(ValueError):
            tx.put(b"k", b"")
        with self.assertRaises(ValueError):
            tx.put(b"", b"value")
        with self.assertRaises(ValueError):
            tx.remove(b"")
        with self.assertRaises(TypeError):
            tx.commit(True)
        with self.assertRaises(TypeError):
            tx.commit(test_fail=True)
        self.assertTrue(tx.commit())
        self.assertEqual(self.db.get(b"valid", as_bytes=True), b"\x00")

    def test_transaction_isolation_levels(self):
        levels = kopidb.IsolationLevel
        # 只公开这三个名称，旧别名和已移除的实验级别都不能再出现在枚举里。
        expected_names = ("READ_UNCOMMITTED", "READ_COMMITTED", "REPEATABLE_READ")
        self.assertEqual(set(levels.__members__), set(expected_names))

        # 按原编号创建事务，确认引擎返回的实际隔离级别与 Python 名称一致。
        for number, name in enumerate(expected_names):
            with self.subTest(level=name):
                expected = getattr(levels, name)
                self.assertEqual(levels(number), expected)
                tx = self.db.begin_tran(isolation_level=expected)
                self.assertEqual(tx.get_isolation_level(), expected)
                self.assertTrue(tx.abort())

        # 旧配置中的编号 3 不能悄悄创建一笔可重复读事务。
        with self.assertRaises(ValueError):
            self.db.begin_tran(levels(3))

    def test_same_thread_transactions_and_direct_writes_survive_reopen(self):
        # 同线程两笔事务交错执行。回滚第一笔不能撤销第二笔或普通批量写入。
        level = kopidb.IsolationLevel.READ_COMMITTED
        self.db.put("name", "Alice")
        first = self.db.begin_tran(level)
        second = self.db.begin_tran(level)
        first.put("name", "Bob")
        second.put("city", "Singapore")
        self.db.put_batch([("theme", "dark"), ("temp", "discard")])
        self.db.remove("temp")
        self.assertTrue(first.abort())
        self.assertTrue(second.commit())

        # Python 事务句柄持有 DB 引用。先释放两个句柄，确保重新打开前旧实例已关闭。
        del first, second
        self.reopen()
        self.assertEqual(self.db.get_batch(["name", "city", "theme", "temp"]),
                         [("name", "Alice"), ("city", "Singapore"),
                          ("theme", "dark"), ("temp", None)])

    def test_transaction_rejects_other_thread_without_ending_transaction(self):
        # 其他线程误用句柄时，C++ 的线程检查应传递为 Python RuntimeError。
        # 创建线程仍能读取自己的暂存值并提交。
        from concurrent.futures import ThreadPoolExecutor

        tx = self.db.begin_tran(kopidb.IsolationLevel.REPEATABLE_READ)
        tx.put("key", "pending")

        def enter_on_other_thread():
            with tx:
                self.fail("foreign thread entered the transaction")

        with ThreadPoolExecutor(max_workers=1) as worker:
            for method, args in [
                (tx.get, ("key",)), (tx.put, ("key", "unexpected")),
                (tx.remove, ("key",)), (tx.get_isolation_level, ()),
                (tx.commit, ()), (tx.abort, ()), (enter_on_other_thread, ()),
            ]:
                with self.subTest(operation=method.__name__):
                    with self.assertRaises(RuntimeError):
                        worker.submit(method, *args).result()
        self.assertEqual(tx.get("key"), "pending")
        self.assertTrue(tx.commit())
        self.assertEqual(self.db.get("key"), "pending")


if __name__ == "__main__":
    unittest.main()
