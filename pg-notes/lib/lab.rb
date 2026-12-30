# frozen_string_literal: true

# pg-notes 的实验 harness：连接、按实验隔离 schema、断言 SQLSTATE、第二会话。
#
# 每个 check.rb 只写：
#
#   require_relative "../lib/lab"
#
#   Lab.experiment "1.1 约束即规格", schema: "lab_11" do |x|
#     x.reset!
#     x.exec "CREATE TABLE ..."
#     x.assert_sqlstate("23505") { x.exec "INSERT ..." }
#   end
#
# 约定：
# - schema 名由实验自己给，reset! 会 DROP SCHEMA ... CASCADE 再建，所以 check.rb 可反复跑；
# - 所有连接都先 SET statement_timeout（默认 10s，实验可用 x.timeout = "60s" 调）；
# - 失败抛 Lab::Failure，Lab.experiment 打印 FAIL 并以退出码 1 结束。

require "pg"

module Lab
  ROOT = File.expand_path("..", __dir__)

  SOCKET_DIR = ENV.fetch("PG_LAB_SOCKET_DIR", "/tmp/pg-lab-#{ENV.fetch("USER")}")
  PORT = Integer(ENV.fetch("PG_LAB_PORT", "55432"))
  DB = ENV.fetch("PG_LAB_DB", "pg_lab")
  USER = ENV.fetch("PGUSER", ENV.fetch("USER"))
  DEFAULT_TIMEOUT = ENV.fetch("PG_LAB_STATEMENT_TIMEOUT", "10s")

  class Failure < StandardError; end

  module_function

  # 开一个新连接并设 statement_timeout。并发实验的每个线程/会话都自己调一次。
  def connect(db: DB, timeout: DEFAULT_TIMEOUT)
    conn = PG.connect(host: SOCKET_DIR, port: PORT, dbname: db, user: USER)
    conn.exec("SET statement_timeout = '#{timeout}'")
    conn.exec("SET client_min_messages = warning")
    conn
  end

  # 实验入口。yield 一个 Experiment；失败时打印并 exit 1。
  def experiment(name, schema:, &block)
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    exp = Experiment.new(name, schema: schema)
    begin
      block.call(exp)
    rescue Failure => e
      warn "FAIL #{name}: #{e.message} (#{e.backtrace&.first})"
      exit 1
    ensure
      exp.close_all
    end
    secs = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
    puts format("PASS %-40s %2d assertions  %.2fs", name, exp.assertions, secs)
  end

  class Experiment
    attr_reader :name, :schema, :assertions
    attr_accessor :timeout

    def initialize(name, schema:)
      @name = name
      @schema = schema
      @timeout = Lab::DEFAULT_TIMEOUT
      @assertions = 0
      @db = Lab.connect(timeout: @timeout)
      @others = []
    end

    # 主连接（PG::Connection）
    attr_reader :db

    # 清空并重建实验 schema，然后把 search_path 切过去
    def reset!
      @db.exec(%(DROP SCHEMA IF EXISTS "#{@schema}" CASCADE))
      @db.exec(%(CREATE SCHEMA "#{@schema}"))
      use_schema!
      self
    end

    def use_schema!
      @db.exec(%(SET search_path TO "#{@schema}", public))
      self
    end

    # 另一个独立会话（独立的 MVCC 快照/事务/锁），search_path 与主连接相同。
    # 用完由 Lab.experiment 统一关闭；需要显式关的话 x.close(other)。
    def other(timeout: @timeout)
      conn = Lab.connect(timeout: timeout)
      conn.exec(%(SET search_path TO "#{@schema}", public))
      @others << conn
      conn
    end

    def close(conn)
      conn.close unless conn.finished?
      @others.delete(conn)
      conn
    end

    def exec(sql)
      @db.exec(sql)
    end

    def value(sql)
      @db.exec(sql).getvalue(0, 0)
    end

    def rows(sql)
      @db.exec(sql)
    end

    # 断言块里的语句必须以给定 SQLSTATE 失败（如 "23505" 唯一违反、"40P01" 死锁）。
    # 返回 PG::Error 以便进一步查 error_field。
    def assert_sqlstate(code)
      @assertions += 1
      yield
      raise Failure, "expected SQLSTATE #{code}, statement succeeded"
    rescue PG::Error => e
      actual = e.result&.error_field(PG::PG_DIAG_SQLSTATE)
      raise Failure, "expected SQLSTATE #{code}, got #{actual.inspect}: #{e.message}" unless actual == code

      e
    end

    # 断言某条 SQL 抛错，并（可选）检查约束名/错误消息片段。
    def assert_error(sqlstate: nil, constraint: nil, message: nil)
      @assertions += 1
      yield
      raise Failure, "expected error, statement succeeded"
    rescue PG::Error => e
      actual = e.result&.error_field(PG::PG_DIAG_SQLSTATE)
      if sqlstate && actual != sqlstate
        raise Failure, "expected SQLSTATE #{sqlstate}, got #{actual.inspect}: #{e.message}"
      end
      if constraint && e.result&.error_field(PG::PG_DIAG_CONSTRAINT_NAME) != constraint
        got = e.result&.error_field(PG::PG_DIAG_CONSTRAINT_NAME)
        raise Failure, "expected constraint #{constraint.inspect}, got #{got.inspect}"
      end
      if message && !e.message.include?(message)
        raise Failure, "expected message to include #{message.inspect}: #{e.message}"
      end

      e
    end

    def assert(cond, msg = "assertion failed")
      @assertions += 1
      raise Failure, msg unless cond

      true
    end

    def assert_equal(expected, actual, msg = nil)
      @assertions += 1
      a = actual
      if a.is_a?(String) && (expected.is_a?(Integer) || expected.is_a?(Float))
        a = a.match?(/\A-?\d+\z/) ? a.to_i : (a.match?(/\A-?\d+\.\d+\z/) ? a.to_f : a)
      end
      return true if expected == a

      raise Failure, "#{msg || 'values differ'}: expected #{expected.inspect}, got #{actual.inspect}"
    end

    def assert_in_delta(expected, actual, delta = 0.01, msg = nil)
      @assertions += 1
      return true if (expected.to_f - actual.to_f).abs <= delta

      raise Failure, "#{msg || 'values differ'}: expected #{expected} ± #{delta}, got #{actual}"
    end

    # 退出码式的检查：返回布尔值、不抛错时用（比如 rake 里打印对照表）
    def say(msg)
      puts "  #{msg}"
    end

    def close_all
      @others.each { |c| c.close unless c.finished? }
      @others.clear
      @db.close unless @db.finished?
    rescue PG::Error
      nil
    end
  end
end
