# frozen_string_literal: true

# M0 冒烟实验：确认临时集群、harness、SQLSTATE 断言、第二会话都能用。
#
#   cd pg-notes && rake 'lab:chapter[00]'

require_relative "../lib/lab"

Lab.experiment "0.1 harness", schema: "lab_00" do |x|
  x.reset!

  # 版本：本专栏以 PG 18 为准（180000 = 18.0）。
  version_num = x.value("SHOW server_version_num").to_i
  x.assert version_num >= 180_000, "expected PostgreSQL 18+, got #{version_num}"
  x.say "server_version = #{x.value("SHOW server_version")}"

  # 每个连接都必须带着 statement_timeout。
  x.assert_equal "10s", x.value("SHOW statement_timeout")

  # 约束 + SQLSTATE：用一条 CHECK 和一条 UNIQUE 验证 assert_sqlstate 能拿到错误码和约束名。
  x.exec <<~SQL
    CREATE TABLE constraints_demo (
      id   integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
      sku  text NOT NULL UNIQUE,
      qty  integer NOT NULL CHECK (qty > 0)
    );
  SQL
  x.exec "INSERT INTO constraints_demo (sku, qty) VALUES ('a-1', 1)"

  x.assert_error sqlstate: "23505", constraint: "constraints_demo_sku_key" do
    x.exec "INSERT INTO constraints_demo (sku, qty) VALUES ('a-1', 2)"
  end
  x.assert_error sqlstate: "23514", constraint: "constraints_demo_qty_check" do
    x.exec "INSERT INTO constraints_demo (sku, qty) VALUES ('b-2', 0)"
  end
  x.assert_equal 1, x.value("SELECT count(*) FROM constraints_demo")

  # 第二会话 + MVCC：未提交的插入别的会话看不见；提交后（read committed）立刻可见。
  writer = x.other
  reader = x.other
  writer.exec "BEGIN"
  writer.exec "INSERT INTO constraints_demo (sku, qty) VALUES ('c-3', 3)"
  x.assert_equal 1, reader.exec("SELECT count(*) FROM constraints_demo").getvalue(0, 0),
               "uncommitted row must be invisible to other session"
  writer.exec "COMMIT"
  x.assert_equal 2, reader.exec("SELECT count(*) FROM constraints_demo").getvalue(0, 0),
               "committed row must be visible to read committed session"

  # 序列化失败有专属 SQLSTATE 40001：writer 先取快照，reader 更新同一行并提交，
  # writer 再去改这一行就会撞上 concurrent update。
  writer.exec "BEGIN ISOLATION LEVEL SERIALIZABLE"
  writer.exec "SELECT qty FROM constraints_demo WHERE sku = 'a-1'" # 固定 writer 的快照
  reader.exec "BEGIN ISOLATION LEVEL SERIALIZABLE"
  reader.exec "UPDATE constraints_demo SET qty = qty + 10 WHERE sku = 'a-1'"
  reader.exec "COMMIT"
  x.assert_sqlstate("40001") {
    writer.exec "UPDATE constraints_demo SET qty = qty + 10 WHERE sku = 'a-1'"
  }
  writer.exec "ROLLBACK"
  x.say "serialization failure surfaced as 40001 on UPDATE against a stale snapshot"
  x.close(writer)
  x.close(reader)

  x.say "harness OK: version / timeout / SQLSTATE / second session / MVCC"
end
