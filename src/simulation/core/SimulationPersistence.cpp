#include "SimulationPersistence.h"
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

namespace simulation {
namespace {
constexpr uint64_t maxItems = 1000000;
constexpr uint64_t maxPayload = 256 * 1024 * 1024;
constexpr char magic[] = {'S', 'I', 'M', 'C', 'H', 'K', 'P', 'T'};

class Writer {
public:
  // 以小端序写入无符号 64 位整数。
  void integer(uint64_t value) {
    for (int i = 0; i < 8; ++i)
      bytes_.push_back(char(value >> (i * 8)));
  }
  // 保留二进制位型写入有符号整数。
  void signedInteger(int64_t value) { integer(uint64_t(value)); }
  // 校验并写入有限的双精度浮点数。
  void real(double value) {
    if (!std::isfinite(value))
      throw std::invalid_argument("Non-finite checkpoint value");
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    integer(bits);
  }
  // 先写长度再写字符串内容并限制大小。
  void string(const std::string &value) {
    if (value.size() > maxItems)
      throw std::invalid_argument("Checkpoint string too large");
    integer(value.size());
    bytes_ += value;
  }
  // 借用当前编码缓冲区。
  const std::string &bytes() const { return bytes_; }

private:
  std::string bytes_;
};
class Reader {
public:
  // 借用待解码字节并初始化读取游标。
  explicit Reader(const std::string &bytes) : bytes_(bytes) {}
  // 从当前位置读取小端整数并检测截断。
  uint64_t integer() {
    if (bytes_.size() - position_ < 8)
      throw std::invalid_argument("Truncated checkpoint");
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i)
      value |= uint64_t(uint8_t(bytes_[position_++])) << (i * 8);
    return value;
  }
  // 恢复有符号整数的位型。
  int64_t signedInteger() { return int64_t(integer()); }
  // 解码并校验有限浮点数。
  double real() {
    auto bits = integer();
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    if (!std::isfinite(value))
      throw std::invalid_argument("Non-finite checkpoint value");
    return value;
  }
  // 读取长度受限的字符串并推进游标。
  std::string string() {
    auto size = count();
    if (size > bytes_.size() - position_)
      throw std::invalid_argument("Truncated checkpoint string");
    auto value = bytes_.substr(position_, size);
    position_ += size;
    return value;
  }
  // 读取受上限保护的集合元素个数。
  size_t count() {
    auto value = integer();
    if (value > maxItems)
      throw std::invalid_argument("Checkpoint collection too large");
    return size_t(value);
  }
  // 判断是否完整消费输入字节。
  bool complete() const { return position_ == bytes_.size(); }

private:
  const std::string &bytes_;
  size_t position_ = 0;
};
// 计算检查点载荷的 FNV 校验值。
uint64_t checksum(const std::string &bytes) {
  uint64_t hash = 14695981039346656037ULL;
  for (unsigned char byte : bytes) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  return hash;
}
// 序列化数值映射及其元素数。
void writeNumbers(Writer &out, const std::map<std::string, double> &values) {
  out.integer(values.size());
  for (const auto &entry : values) {
    out.string(entry.first);
    out.real(entry.second);
  }
}
// 解码数值映射并拒绝重复键。
std::map<std::string, double> readNumbers(Reader &in) {
  std::map<std::string, double> values;
  auto count = in.count();
  for (size_t i = 0; i < count; ++i) {
    auto key = in.string();
    if (!values.emplace(key, in.real()).second)
      throw std::invalid_argument("Duplicate checkpoint key");
  }
  return values;
}
// 按稳定字段顺序序列化事件。
void writeEvent(Writer &out, const Event &event) {
  out.signedInteger(event.at);
  out.signedInteger(event.priority);
  out.integer(event.sequence);
  out.integer(event.periodicId);
  out.string(event.type);
  out.string(event.entity);
  writeNumbers(out, event.numbers);
  out.string(event.text);
}
// 解码事件并校验优先级范围。
Event readEvent(Reader &in) {
  Event event;
  event.at = in.signedInteger();
  auto priority = in.signedInteger();
  if (priority < std::numeric_limits<int>::min() ||
      priority > std::numeric_limits<int>::max())
    throw std::invalid_argument("Invalid checkpoint priority");
  event.priority = int(priority);
  event.sequence = in.integer();
  event.periodicId = in.integer();
  event.type = in.string();
  event.entity = in.string();
  event.numbers = readNumbers(in);
  event.text = in.string();
  return event;
}
// 序列化实体状态、组件和观测。
void writeEntity(Writer &out, const Entity &entity) {
  out.string(entity.id);
  out.real(entity.position.longitude);
  out.real(entity.position.latitude);
  out.real(entity.position.depth);
  out.real(entity.eastMetersPerSecond);
  out.real(entity.northMetersPerSecond);
  out.real(entity.verticalMetersPerSecond);
  out.string(entity.mode);
  out.integer(entity.components.size());
  for (const auto &component : entity.components) {
    out.string(component.first);
    writeNumbers(out, component.second);
  }
  writeNumbers(out, entity.blackboard);
  out.integer(entity.treeCursor.size());
  for (const auto &cursor : entity.treeCursor) {
    out.string(cursor.first);
    out.integer(cursor.second);
  }
  writeNumbers(out, entity.observations);
}
// 解码实体并拒绝重复组件或游标。
Entity readEntity(Reader &in) {
  Entity entity;
  entity.id = in.string();
  entity.position = {in.real(), in.real(), in.real()};
  entity.eastMetersPerSecond = in.real();
  entity.northMetersPerSecond = in.real();
  entity.verticalMetersPerSecond = in.real();
  entity.mode = in.string();
  auto componentCount = in.count();
  for (size_t i = 0; i < componentCount; ++i) {
    auto name = in.string();
    if (!entity.components.emplace(name, readNumbers(in)).second)
      throw std::invalid_argument("Duplicate checkpoint component");
  }
  entity.blackboard = readNumbers(in);
  auto cursorCount = in.count();
  for (size_t i = 0; i < cursorCount; ++i) {
    auto name = in.string();
    auto value = in.count();
    if (!entity.treeCursor.emplace(name, value).second)
      throw std::invalid_argument("Duplicate checkpoint cursor");
  }
  entity.observations = readNumbers(in);
  return entity;
}
// 按固定字段顺序写入检查点，避免依赖进程内对象布局。
std::string encode(const Checkpoint &state, const std::string &identity) {
  Writer out;
  out.string(identity);
  out.signedInteger(state.now);
  out.integer(state.nextSequence);
  out.integer(state.journalSize);
  out.integer(state.nextPeriodic);
  std::ostringstream random;
  random << state.random;
  out.string(random.str());
  out.integer(state.world.size());
  for (const auto &entry : state.world)
    writeEntity(out, entry.second);
  auto pending = state.pending;
  out.integer(pending.size());
  while (!pending.empty()) {
    writeEvent(out, pending.top());
    pending.pop();
  }
  out.integer(state.periodic.size());
  for (const auto &entry : state.periodic) {
    out.integer(entry.first);
    out.string(entry.second.type);
    out.string(entry.second.entity);
    out.signedInteger(entry.second.interval);
    out.signedInteger(entry.second.priority);
  }
  return out.bytes();
}
// 校验文件内容并重建可直接交给 Engine::restore 的状态。
Checkpoint decode(const std::string &payload, const std::string &identity) {
  Reader in(payload);
  if (in.string() != identity)
    throw std::invalid_argument("Checkpoint scenario or data identity mismatch");
  Checkpoint state;
  state.now = in.signedInteger();
  state.nextSequence = in.integer();
  auto journalSize = in.integer();
  if (journalSize > std::numeric_limits<size_t>::max())
    throw std::invalid_argument("Checkpoint event count overflow");
  state.journalSize = size_t(journalSize);
  state.nextPeriodic = in.integer();
  std::istringstream random(in.string());
  if (!(random >> state.random))
    throw std::invalid_argument("Invalid checkpoint random state");
  auto entityCount = in.count();
  for (size_t i = 0; i < entityCount; ++i) {
    auto entity = readEntity(in);
    auto id = entity.id;
    if (id.empty() || !state.world.emplace(id, std::move(entity)).second)
      throw std::invalid_argument("Duplicate or empty checkpoint entity");
  }
  auto eventCount = in.count();
  for (size_t i = 0; i < eventCount; ++i) {
    auto event = readEvent(in);
    if (event.at < state.now || event.type.empty() ||
        !state.world.count(event.entity) ||
        event.sequence >= state.nextSequence)
      throw std::invalid_argument("Invalid checkpoint event");
    state.pending.push(std::move(event));
  }
  auto periodicCount = in.count();
  for (size_t i = 0; i < periodicCount; ++i) {
    auto id = in.integer();
    Periodic periodic{in.string(), in.string(), in.signedInteger(), 0};
    auto priority = in.signedInteger();
    if (priority < std::numeric_limits<int>::min() ||
        priority > std::numeric_limits<int>::max() || id == 0 ||
        id >= state.nextPeriodic || periodic.interval <= 0 ||
        periodic.type.empty() || !state.world.count(periodic.entity))
      throw std::invalid_argument("Invalid checkpoint periodic event");
    periodic.priority = int(priority);
    if (!state.periodic.emplace(id, std::move(periodic)).second)
      throw std::invalid_argument("Duplicate checkpoint periodic event");
  }
  if (!in.complete() || state.now < 0)
    throw std::invalid_argument("Invalid checkpoint payload");
  return state;
}
} // namespace

// 临时文件完整写入后再替换目标检查点。
void saveCheckpoint(const std::filesystem::path &path, const Checkpoint &state,
                    const std::string &scenarioIdentity) {
  auto payload = encode(state, scenarioIdentity);
  if (payload.size() > maxPayload)
    throw std::invalid_argument("Checkpoint exceeds size limit");
  Writer header;
  header.integer(1);
  header.integer(payload.size());
  header.integer(checksum(payload));
  auto temporary = path;
  temporary += ".tmp-" + std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  try {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output)
      throw std::runtime_error("Cannot create checkpoint file");
    output.write(magic, sizeof(magic));
    output.write(header.bytes().data(), header.bytes().size());
    output.write(payload.data(), payload.size());
    output.close();
    if (!output)
      throw std::runtime_error("Cannot write checkpoint file");
    std::filesystem::rename(temporary, path);
  } catch (...) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    throw;
  }
}
// 在解码前验证格式版本、长度与内容校验值。
Checkpoint loadCheckpoint(const std::filesystem::path &path,
                          const std::string &scenarioIdentity) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw std::runtime_error("Cannot open checkpoint file");
  char prefix[sizeof(magic)];
  input.read(prefix, sizeof(prefix));
  if (!input || std::memcmp(prefix, magic, sizeof(magic)) != 0)
    throw std::invalid_argument("Invalid checkpoint format");
  std::string headerBytes(24, '\0');
  input.read(headerBytes.data(), headerBytes.size());
  if (!input)
    throw std::invalid_argument("Truncated checkpoint header");
  Reader header(headerBytes);
  if (header.integer() != 1)
    throw std::invalid_argument("Unsupported checkpoint version");
  auto size = header.integer();
  auto expectedChecksum = header.integer();
  if (size > maxPayload)
    throw std::invalid_argument("Checkpoint exceeds size limit");
  std::string payload(size, '\0');
  input.read(payload.data(), payload.size());
  if (!input || input.peek() != std::char_traits<char>::eof() ||
      checksum(payload) != expectedChecksum)
    throw std::invalid_argument("Checkpoint integrity check failed");
  return decode(payload, scenarioIdentity);
}
} // namespace simulation
