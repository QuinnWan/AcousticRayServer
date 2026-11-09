#pragma once
#include "httplib.h"
#include <atomic>
#include <cpl_json.h>
#include <stdexcept>
#include <string>

namespace httpSupport {
struct RequestCapacityError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// 解析请求中的有限数字，拒绝尾随非法字符及 NaN/Inf。
double parseFiniteNumber(const std::string &value, const std::string &name);

// 统一写入 JSON 响应及 {code, message} 错误格式。
void sendJson(httplib::Response &response, int status,
              const CPLJSONObject &value);
void sendError(httplib::Response &response, int status,
               const std::string &message);

// 限制一个路由组的并发请求数，离开作用域时自动释放名额。
class RequestSlot {
public:
  RequestSlot(std::atomic<int> &active, int limit);
  ~RequestSlot();
  RequestSlot(const RequestSlot &) = delete;
  RequestSlot &operator=(const RequestSlot &) = delete;

private:
  std::atomic<int> &active_;
};
} // namespace httpSupport
