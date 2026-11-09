#pragma once
#include "httplib.h"
#include <memory>
class OceanEnvironment;
class TerrainReader;
void registerAcousticRoutes(httplib::Server &,
                            std::shared_ptr<OceanEnvironment>,
                            std::shared_ptr<TerrainReader>);
