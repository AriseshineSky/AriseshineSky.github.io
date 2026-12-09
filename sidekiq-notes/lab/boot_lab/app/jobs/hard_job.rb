class HardJob
  def self.perform_async(*); end
  def perform(user_id)
    User.find_by(id: user_id)&.id
  end
end
