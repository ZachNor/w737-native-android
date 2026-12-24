// SPDX-License-Identifier: Apache-2.0
// Reads one <path> from mixer_paths_w737.xml.
//
// Supports only what that file uses: comments, <path name="...">, and <ctl name="..." value="..."/>.
// Anything else inside the requested path is an error, so a typo cannot silently drop a control.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace w737 {

struct MixerSetting {
    std::string control;
    std::string value;
};

namespace detail {

inline bool read_attribute(std::string_view tag, std::string_view key, std::string* out) {
    const std::string needle = " " + std::string(key) + "=\"";
    const size_t start = tag.find(needle);
    if (start == std::string_view::npos) return false;
    const size_t from = start + needle.size();
    const size_t to = tag.find('"', from);
    if (to == std::string_view::npos || to == from) return false;
    *out = std::string(tag.substr(from, to - from));
    return out->find('&') == std::string::npos;  // entities are not supported
}

inline std::string strip_comments(std::string_view xml) {
    std::string out;
    size_t pos = 0;
    while (pos < xml.size()) {
        const size_t open = xml.find("<!--", pos);
        out.append(xml.substr(pos, open == std::string_view::npos ? open : open - pos));
        if (open == std::string_view::npos) break;
        const size_t close = xml.find("-->", open + 4);
        if (close == std::string_view::npos) break;
        pos = close + 3;
    }
    return out;
}

}  // namespace detail

// Returns false and sets *error if the path is missing, empty or malformed.
inline bool parse_mixer_path(std::string_view xml_text, std::string_view path_name,
                             std::vector<MixerSetting>* out, std::string* error) {
    out->clear();
    const std::string xml = detail::strip_comments(xml_text);
    bool inside = false;
    size_t pos = 0;
    while ((pos = xml.find('<', pos)) != std::string::npos) {
        const size_t end = xml.find('>', pos);
        if (end == std::string::npos) break;
        const std::string_view tag = std::string_view(xml).substr(pos + 1, end - pos - 1);
        pos = end + 1;
        if (!inside) {
            std::string name;
            inside = tag.rfind("path ", 0) == 0 && detail::read_attribute(tag, "name", &name) &&
                     name == path_name;
            continue;
        }
        if (tag == "/path") {
            if (!out->empty()) return true;
            *error = "path is empty";
            return false;
        }
        MixerSetting setting;
        if (tag.rfind("ctl ", 0) != 0 || tag.back() != '/' ||
            !detail::read_attribute(tag, "name", &setting.control) ||
            !detail::read_attribute(tag, "value", &setting.value)) {
            *error = "unsupported element <" + std::string(tag) + ">";
            out->clear();
            return false;
        }
        out->push_back(std::move(setting));
    }
    out->clear();
    *error = inside ? "path is not closed" : "path not found";
    return false;
}

}  // namespace w737
