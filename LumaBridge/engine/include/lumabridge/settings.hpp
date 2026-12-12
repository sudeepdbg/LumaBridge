// SPDX-License-Identifier: MIT
// LumaBridge — one options layer shared by the CLI, the REST API and profiles.
//
// Out-of-range values are REJECTED, never silently clamped: in a delivery
// pipeline "nits=5000 quietly became 4000" is a defect, not a convenience.
#pragma once

#include "pipeline.hpp"
#include "video.hpp"

#include <string>
#include <utility>
#include <vector>

namespace lumabridge {

// Applies one setting by canonical key (see settingKeys()). Pipeline keys are
// tried first, then video keys. Returns false and fills `err` on unknown key
// or invalid value.
bool applyOption(PipelineSettings& s, video::VideoOptions& v, const std::string& key,
                 const std::string& value, std::string& err);

// Convenience for still-image callers.
bool applyOption(PipelineSettings& s, const std::string& key, const std::string& value,
                 std::string& err);

// Cross-field validation (e.g. reference white must not exceed the peak).
bool validateSettings(const PipelineSettings& s, std::string& err);

std::string settingKeysHelp();

struct Profile {
    std::string name;
    std::string description;
    std::vector<std::pair<std::string, std::string>> options;
};

const std::vector<Profile>& builtinProfiles();

// Loads a built-in profile by name, or a JSON file path:
//   { "name": "...", "description": "...", "settings": { "nits": 1000, ... } }
bool loadProfile(const std::string& nameOrPath, PipelineSettings& s, video::VideoOptions& v,
                 std::string& profileName, std::string& err);

// Serializes the effective settings (for manifests / job records).
std::string settingsToJsonString(const PipelineSettings& s, const video::VideoOptions& v);

}  // namespace lumabridge
