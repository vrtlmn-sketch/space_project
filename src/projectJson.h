#pragma once
// The pieces of a project file as JSON, for the two places that work with them:
// projectSerializer.cpp and history.cpp. Kept out of projectSerializer.h so the
// JSON library is not compiled into everything that includes that.
#include "json.hpp"
#include "projectSerializer.h"

nlohmann::json    ObjectToJson(const PhysicsObject& obj);
PhysicsObjectData ObjectFromJson(const nlohmann::json& o);
nlohmann::json    SettingsToJson(const SceneSettings& settings);
void              SettingsFromJson(const nlohmann::json& s, SceneSettings& st);
