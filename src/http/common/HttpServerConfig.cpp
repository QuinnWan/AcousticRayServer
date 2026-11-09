#include "HttpServerConfig.h"
#include <cstdlib>

// 设置服务端统一的 CORS 和预检响应。
void configureHttpServer(httplib::Server &server) {
  // 默认只允许本机前端跨域读取；可显式配置其他可信来源。
  const char *configured = std::getenv("ACOUSTIC_ALLOWED_ORIGIN");
  const std::string allowedOrigin =
      configured && *configured ? configured : "http://localhost:8082";
  server.set_payload_max_length(64 * 1024);
  server.set_read_timeout(10, 0);
  server.set_write_timeout(30, 0);
  server.set_default_headers(
      {{"Access-Control-Allow-Origin", allowedOrigin},
       {"Access-Control-Allow-Methods", "GET, POST, OPTIONS"},
       {"Access-Control-Allow-Headers", "Content-Type, Authorization, uuid"},
       {"Access-Control-Expose-Headers",
        "X-Ocean-Source, X-Ocean-Period, X-Ocean-Field, X-Ocean-Missing, "
        "X-Ocean-Derived, X-Acoustic-Quantity, X-Acoustic-Scale, "
        "X-Acoustic-Unit, X-Acoustic-Period, X-Acoustic-Coverage-Terminations, "
        "X-Acoustic-Other-Terminations"}});
  server.Options(".*",
                 [](const httplib::Request &, httplib::Response &response) {
                   response.status = 204;
                 });
}
