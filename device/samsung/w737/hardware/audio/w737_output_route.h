// SPDX-License-Identifier: Apache-2.0
// Switches the playback PCM between the speakers and the 3.5 mm jack, independent of AIDL and TinyALSA
// so it can be tested on the build host.
#pragma once

#include "w737_mixer_paths.h"

#include <map>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace w737 {

enum class OutputRoute { kNone, kSpeaker, kHeadphones };

// Both names are also paths in mixer_paths_w737.xml, each with an "-off" path next to it.
inline const char* route_name(OutputRoute route) {
    switch (route) {
        case OutputRoute::kSpeaker: return "speaker";
        case OutputRoute::kHeadphones: return "headphones";
        case OutputRoute::kNone: break;
    }
    return "none";
}

// The output for a patch with these sinks. For some sounds, e.g. alarms, Android asks for the speaker
// and the headphones at once, at the volume of the speaker. That is too loud for the headphones, and
// the two must never play together, so only the speaker gets them.
inline std::optional<OutputRoute> choose_output(bool speaker, bool wired) {
    if (speaker) return OutputRoute::kSpeaker;
    if (wired) return OutputRoute::kHeadphones;
    return std::nullopt;
}

class MixerAccess {
public:
    virtual ~MixerAccess() = default;
    virtual bool exists(const std::string& control) = 0;
    virtual bool resolve(const MixerSetting& setting, int* value) = 0;  // checks the value, too
    virtual bool set(const std::string& control, int value) = 0;
    virtual bool get(const std::string& control, int* value) = 0;
};

// Writes a path only if every control in it exists and accepts its value.
inline bool apply_mixer_path(MixerAccess& mixer, std::string_view xml, const std::string& path,
                             std::string* error) {
    std::vector<MixerSetting> settings;
    if (!parse_mixer_path(xml, path, &settings, error)) {
        *error = path + ": " + *error;
        return false;
    }
    std::vector<int> values(settings.size());
    for (size_t i = 0; i < settings.size(); ++i) {
        if (!mixer.resolve(settings[i], &values[i])) {
            *error = "mixer control '" + settings[i].control + "' missing or rejects '" +
                     settings[i].value + "'";
            return false;
        }
    }
    for (size_t i = 0; i < settings.size(); ++i) {
        if (!mixer.set(settings[i].control, values[i])) {
            *error = "writing mixer control '" + settings[i].control + "' failed";
            return false;
        }
    }
    return true;
}

// Remembers which output is on. Call select() only while the PCM is closed.
class RouteSwitcher {
public:
    // Turns the other output off, checks that it is off, and only then turns this one on. On failure
    // the PCM must stay closed.
    bool select(OutputRoute target, MixerAccess& mixer, std::string_view xml, std::string* error) {
        if (target == OutputRoute::kNone) {
            *error = "no output selected";
            return false;
        }
        if (active_ == target) return true;
        const OutputRoute other = target == OutputRoute::kSpeaker ? OutputRoute::kHeadphones
                                                                  : OutputRoute::kSpeaker;
        // Also the first time: the mixer keeps its state when this service restarts.
        active_ = OutputRoute::kNone;
        if (!turn_off(other, mixer, xml, error)) return false;
        if (!apply_mixer_path(mixer, xml, route_name(target), error)) {
            std::string ignored;
            turn_off(target, mixer, xml, &ignored);
            return false;
        }
        active_ = target;
        return true;
    }

    OutputRoute active() const { return active_; }

private:
    static bool turn_off(OutputRoute route, MixerAccess& mixer, std::string_view xml,
                         std::string* error) {
        const std::string path = std::string(route_name(route)) + "-off";
        std::vector<MixerSetting> settings;
        if (!parse_mixer_path(xml, path, &settings, error)) {
            *error = path + ": " + *error;
            return false;
        }
        // Go on after a failure: the more of the output is off, the better.
        bool ok = true;
        for (const MixerSetting& setting : settings) {
            if (!mixer.exists(setting.control)) continue;  // cannot be on
            int wanted = 0;
            int actual = 0;
            if (!mixer.resolve(setting, &wanted)) {
                ok = false;
            } else if (mixer.get(setting.control, &actual) && actual == wanted) {
                continue;
            } else if (mixer.set(setting.control, wanted) && mixer.get(setting.control, &actual) &&
                       actual == wanted) {
                continue;
            } else {
                ok = false;
            }
            *error = path + ": '" + setting.control + "' did not turn off";
        }
        return ok;
    }

    OutputRoute active_ = OutputRoute::kNone;
};

// Which device ports stand for something plugged in. Each template port takes one device at a time.
class ConnectedPorts {
public:
    void add_template(int port_id) { templates_[port_id] = 0; }
    // For devices that differ only in their address: any number of them at the same time
    void add_shared_template(int port_id) { shared_templates_.insert(port_id); }

    bool can_connect(int template_id) const {
        if (shared_templates_.count(template_id) != 0) return true;
        const auto it = templates_.find(template_id);
        return it != templates_.end() && it->second == 0;
    }
    bool connect(int template_id, int connected_id) {
        if (!can_connect(template_id)) return false;
        if (shared_templates_.count(template_id) != 0) {
            shared_.insert(connected_id);
        } else {
            templates_[template_id] = connected_id;
        }
        return true;
    }
    bool is_connected(int connected_id) const {
        if (shared_.count(connected_id) != 0) return true;
        for (const auto& [id, connected] : templates_) {
            if (connected == connected_id && connected != 0) return true;
        }
        return false;
    }
    bool disconnect(int connected_id) {
        if (shared_.erase(connected_id) != 0) return true;
        for (auto& [id, connected] : templates_) {
            if (connected == connected_id && connected != 0) {
                connected = 0;
                return true;
            }
        }
        return false;
    }

private:
    std::map<int, int> templates_;  // template port ID -> connected port ID, 0 = nothing plugged in
    std::set<int> shared_templates_;
    std::set<int> shared_;  // connected port IDs of the shared templates
};

}  // namespace w737
