# 只给 worker 用的最小启动文件：不跑 Rails initializer / eager_load / 路由
require "active_record"
require "active_job/railtie"
ActiveRecord::Base.establish_connection(adapter: "sqlite3", database: ":memory:")
ActiveRecord::Schema.verbose = false
ActiveRecord::Schema.define { create_table(:users) { |t| t.string :name } }
require_relative "app/models/user"
require_relative "app/models/order"
require_relative "app/jobs/hard_job"
