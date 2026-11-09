#include "HttpRequestSupport.h"
#include <cctype>
#include <cmath>

namespace httpSupport {
// 解析有限浮点请求参数并报告字段名。
double parseFiniteNumber(const std::string &value, const std::string &name) {
  try {
    size_t end = 0;
    double result = std::stod(value, &end);
    while (end < value.size() &&
           std::isspace(static_cast<unsigned char>(value[end])))
      ++end;
    if (end != value.size() || !std::isfinite(result))
      throw std::invalid_argument("number");
    return result;
  } catch (const std::exception &) {
    throw std::invalid_argument(name + " must be a finite number");
  }
}

// 以统一内容类型和状态码发送 JSON 响应。
void sendJson(httplib::Response &response, int status,
              const CPLJSONObject &value) {
  response.status = status;
  response.set_content(value.Format(CPLJSONObject::PrettyFormat::Plain),
                       "application/json; charset=utf-8");
}

// 将错误状态与消息封装为统一 JSON 响应。
void sendError(httplib::Response &response, int status,
               const std::string &message) {
  CPLJSONObject body;
  body.Add("code", status);
  body.Add("message", message);
  sendJson(response, status, body);
}

// 原子申请并发请求名额；满额时抛出容量错误。
RequestSlot::RequestSlot(std::atomic<int> &active, int limit)
    : active_(active) {
  if (limit <= 0)
    throw std::invalid_argument("Request limit must be positive");
  int count = active_.load();
  do {
    if (count >= limit)
      throw RequestCapacityError("Request capacity reached");
  } while (!active_.compare_exchange_weak(count, count + 1));
}

// 释放当前请求占用的并发名额。
RequestSlot::~RequestSlot() { --active_; }
} // namespace httpSupport
