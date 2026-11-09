#pragma once
#include "httplib.h"

// 在服务启动时统一配置跨域响应头和 OPTIONS 预检路由。
void configureHttpServer(httplib::Server &server);
