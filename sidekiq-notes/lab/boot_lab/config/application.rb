require "rails"
require "active_record/railtie"
require "action_controller/railtie"   # 模拟一个真实应用：web 栈也在 Gemfile 里
require "action_mailer/railtie"
require "active_job/railtie"

module Sbl
  class Application < Rails::Application
    config.load_defaults 8.0
    config.eager_load = true
    config.secret_key_base = "x" * 64
    config.logger = Logger.new(IO::NULL)
    config.active_support.deprecation = :silence
    config.hosts.clear
  end
end
