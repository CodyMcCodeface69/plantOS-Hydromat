#include "camera_check.h"
#include <cstdlib>
#include <map>

namespace plantos_controller {

namespace {

// The keys and raw values of the outer object. Nested objects are skipped ("states" repeats the sensor names).
// Strings of the contract never contain escapes, so a backslash is an error.
bool parseFlatObject(const std::string &s, std::map<std::string, std::string> &out) {
    size_t i = 0;
    auto ws = [&]() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) i++;
    };
    auto str = [&](std::string &v) {
        if (i >= s.size() || s[i] != '"') return false;
        const size_t end = s.find('"', i + 1);
        if (end == std::string::npos) return false;
        v = s.substr(i, end - i + 1);  // with quotes: tells "null" from null
        i = end + 1;
        return v.find('\\') == std::string::npos;
    };
    ws();
    if (i >= s.size() || s[i++] != '{') return false;
    while (true) {
        ws();
        std::string key, value;
        if (!str(key)) return false;
        ws();
        if (i >= s.size() || s[i++] != ':') return false;
        ws();
        if (i >= s.size()) return false;
        if (s[i] == '"') {
            if (!str(value)) return false;
        } else if (s[i] == '{') {
            int depth = 0;
            do {
                if (s[i] == '{') depth++;
                if (s[i] == '}') depth--;
                i++;
            } while (depth > 0 && i < s.size());
            if (depth > 0) return false;
        } else {
            while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ' ') value += s[i++];
        }
        if (!out.emplace(key.substr(1, key.size() - 2), value).second) return false;  // twice: ambiguous
        ws();
        if (i >= s.size()) return false;
        const char c = s[i++];
        if (c == '}') return true;
        if (c != ',') return false;
    }
}

bool number(const std::map<std::string, std::string> &m, const char *key, bool nullable, double *out) {
    auto it = m.find(key);
    if (it == m.end() || it->second.empty()) return false;
    if (it->second == "null") return nullable;
    char *end = nullptr;
    const double v = strtod(it->second.c_str(), &end);
    if (*end != 0) return false;
    *out = v;
    return true;
}

bool text(const std::map<std::string, std::string> &m, const char *key, bool nullable, std::string *out) {
    auto it = m.find(key);
    if (it == m.end()) return false;
    if (it->second == "null") return nullable;
    if (it->second.size() < 3 || it->second[0] != '"') return false;
    *out = it->second.substr(1, it->second.size() - 2);
    return true;
}

bool tri(const std::map<std::string, std::string> &m, const char *key, Tri *out) {
    auto it = m.find(key);
    if (it == m.end()) return false;
    if (it->second == "true") *out = Tri::YES;
    else if (it->second == "false") *out = Tri::NO;
    else if (it->second == "null") *out = Tri::UNKNOWN;
    else return false;
    return true;
}

}  // namespace

CameraAnswer parseCameraAnswer(int http_status, const std::string &body) {
    CameraAnswer a;
    if (http_status != 200) return a;
    a.kind = CameraAnswer::Kind::BAD;
    std::map<std::string, std::string> m;
    if (!parseFlatObject(body, m)) return a;
    double proto = 0, scene = -1, luma = -1;
    if (!number(m, "proto", false, &proto)) return a;
    if (proto != CAMERA_PROTO) {
        a.kind = CameraAnswer::Kind::PROTO;  // nothing else can be trusted
        return a;
    }
    CameraAnswer v;
    if (!text(m, "error", true, &v.error) || !text(m, "profile", false, &v.profile) ||
        !text(m, "expect", false, &v.expect) || !text(m, "calib", false, &v.calib) || !tri(m, "high", &v.high) ||
        !tri(m, "low", &v.low) || !tri(m, "empty", &v.empty) || !tri(m, "light_on", &v.light) ||
        !number(m, "scene_match", true, &scene) || !number(m, "luma", true, &luma)) {
        return a;
    }
    // Contradictions: a statement needs a matching, confirmed profile
    if (v.error.empty() && (v.profile != v.expect || v.calib != "confirmed")) return a;
    if (!v.error.empty()) v.high = v.low = v.empty = v.light = Tri::UNKNOWN;
    v.scene = static_cast<float>(scene);
    v.luma = static_cast<int>(luma);
    v.kind = CameraAnswer::Kind::VALID;
    return v;
}

void CameraWatch::restart(uint32_t now) {
    const Lamp lamp = lamp_;
    const uint32_t since = lamp_since_;
    const bool warm = lamp_warm_;
    *this = CameraWatch();
    lamp_ = lamp;
    lamp_since_ = since;
    lamp_warm_ = warm;
    base_ms_ = now;
}

bool CameraWatch::due(uint32_t now, Lamp lamp) {
    if (lamp != lamp_) {
        lamp_ = lamp;
        lamp_since_ = now;
        lamp_warm_ = false;
        dark_ = 0;
    }
    if (lamp_ == Lamp::ON && !lamp_warm_ && now - lamp_since_ >= LAMP_WARMUP_MS) lamp_warm_ = true;
    if (force_) return true;
    // No pictures in the dark
    if (lamp_ == Lamp::OFF || (lamp_ == Lamp::ON && !lamp_warm_)) return false;
    return !scheduled_ || now - base_ms_ >= wait_ms_;
}

void CameraWatch::requested(uint32_t now) {
    force_ = false;
    scheduled_ = true;
    base_ms_ = now;
    wait_ms_ = INTERVAL_PROBLEM_MS;  // until the answer sets the real one
}

CameraWatch::Decision CameraWatch::onAnswer(const CameraAnswer &a, bool watch_sensors, uint32_t now) {
    Decision d;
    last_ = a;
    has_answer_ = true;
    scheduled_ = true;
    base_ms_ = now;
    wait_ms_ = INTERVAL_PROBLEM_MS;

    if (a.kind == CameraAnswer::Kind::NONE || a.kind == CameraAnswer::Kind::BAD) {
        if (no_answer_ < OFFLINE_AFTER) no_answer_++;
        if (no_answer_ >= OFFLINE_AFTER) d.offline = Act::RAISE;
        else wait_ms_ = INTERVAL_CONFIRM_MS;
        return d;  // no statement: everything else stays as it is, the findings must follow each other directly
    }
    no_answer_ = 0;
    d.offline = Act::RESOLVE;
    if (a.kind == CameraAnswer::Kind::PROTO) {
        d.protocol = Act::RAISE;
        return d;
    }
    d.protocol = Act::RESOLVE;

    if (a.error == "profile_mismatch") {
        d.profile = Act::RAISE;
    } else if (a.error != "profile_switching") {
        d.profile = Act::RESOLVE;
    }

    if (a.error == "scene_mismatch") {
        if (moved_ < CONFIRM) moved_++;
        if (moved_ >= CONFIRM) d.moved = Act::RAISE;
        else wait_ms_ = INTERVAL_CONFIRM_MS;
    } else {
        moved_ = 0;
        if (a.error.empty()) d.moved = Act::RESOLVE;
    }

    // Lamp: only with a warm lamp that the Shelly reports as ON
    const bool dark = a.light == Tri::NO || (a.error == "img_bad" && a.luma >= 0 && a.luma < LUMA_DARK);
    if (lamp_ == Lamp::ON && lamp_warm_ && dark) {
        if (dark_ < CONFIRM) dark_++;
        if (dark_ >= CONFIRM) d.light = Act::RAISE;
        else wait_ms_ = INTERVAL_CONFIRM_MS;
    } else {
        dark_ = 0;
        if (a.light == Tri::YES) d.light = Act::RESOLVE;
    }

    if (!a.error.empty()) {
        missing_ = 0;
        return d;
    }
    std::string missing;
    if (watch_sensors) {
        if (a.high == Tri::NO) missing += "HIGH ";
        if (a.low == Tri::NO) missing += "LOW ";
        if (a.empty == Tri::NO) missing += "EMPTY ";
    }
    if (missing.empty()) {
        missing_ = 0;
        if (d.light == Act::KEEP && dark_ > 0) return d;
        if (d.light != Act::RAISE) wait_ms_ = INTERVAL_OK_MS;
        return d;
    }
    if (missing_ < CONFIRM) missing_++;
    if (missing_ >= CONFIRM) {
        missing.pop_back();
        d.missing = missing;
        wait_ms_ = INTERVAL_PROBLEM_MS;
    } else {
        wait_ms_ = INTERVAL_CONFIRM_MS;
    }
    return d;
}

}  // namespace plantos_controller
