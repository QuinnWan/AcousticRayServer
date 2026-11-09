#pragma once
#include "httplib.h"
#include <memory>
class OceanEnvironment;
void registerOceanRoutes(httplib::Server &server);
void registerOceanRoutes(httplib::Server &server,
                         std::shared_ptr<OceanEnvironment> environment);
