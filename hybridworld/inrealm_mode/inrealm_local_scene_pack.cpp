#include "inrealm_local_scene_pack.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <unordered_map>
#include <utility>

namespace hybridworld::inrealm::local_pack {

namespace {

namespace fs = std::filesystem;

// ===========================================================================
// Minimal JSON parser (manifest + GLB JSON chunk). Strict enough for our own
// validation and bounded so a hostile file cannot recurse or allocate wildly.
// ===========================================================================

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;

    const JsonValue* find(const char* key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : object) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }
};

class JsonParser {
public:
    JsonParser(const char* data, size_t size) : data_(data), size_(size) {}

    bool parse(JsonValue& out) {
        skipWs();
        if (!parseValue(out, 0)) return false;
        skipWs();
        return pos_ == size_;
    }

    const std::string& error() const { return error_; }

private:
    const char* data_;
    size_t size_;
    size_t pos_ = 0;
    std::string error_;

    bool fail(const char* msg) {
        if (error_.empty()) {
            error_ = std::string(msg) + " at byte " + std::to_string(pos_);
        }
        return false;
    }

    void skipWs() {
        while (pos_ < size_) {
            const char c = data_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { ++pos_; continue; }
            break;
        }
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > 64) return fail("JSON nesting too deep");
        skipWs();
        if (pos_ >= size_) return fail("unexpected end of JSON");
        const char c = data_[pos_];
        if (c == '{') return parseObject(out, depth);
        if (c == '[') return parseArray(out, depth);
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return parseString(out.string);
        }
        if (c == 't' && matchLiteral("true")) { out.type = JsonValue::Type::Bool; out.boolean = true; return true; }
        if (c == 'f' && matchLiteral("false")) { out.type = JsonValue::Type::Bool; out.boolean = false; return true; }
        if (c == 'n' && matchLiteral("null")) { out.type = JsonValue::Type::Null; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return fail("unexpected character in JSON");
    }

    bool matchLiteral(const char* lit) {
        const size_t n = std::strlen(lit);
        if (size_ - pos_ < n || std::memcmp(data_ + pos_, lit, n) != 0) return false;
        pos_ += n;
        return true;
    }

    bool parseObject(JsonValue& out, int depth) {
        out.type = JsonValue::Type::Object;
        ++pos_; // {
        skipWs();
        if (pos_ < size_ && data_[pos_] == '}') { ++pos_; return true; }
        while (true) {
            skipWs();
            if (pos_ >= size_ || data_[pos_] != '"') return fail("expected object key");
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (pos_ >= size_ || data_[pos_] != ':') return fail("expected ':' after object key");
            ++pos_;
            JsonValue value;
            if (!parseValue(value, depth + 1)) return false;
            for (const auto& kv : out.object) {
                if (kv.first == key) return fail("duplicate JSON object key");
            }
            out.object.emplace_back(std::move(key), std::move(value));
            skipWs();
            if (pos_ >= size_) return fail("unterminated JSON object");
            const char c = data_[pos_];
            if (c == ',') { ++pos_; continue; }
            if (c == '}') { ++pos_; return true; }
            return fail("expected ',' or '}' in object");
        }
    }

    bool parseArray(JsonValue& out, int depth) {
        out.type = JsonValue::Type::Array;
        ++pos_; // [
        skipWs();
        if (pos_ < size_ && data_[pos_] == ']') { ++pos_; return true; }
        while (true) {
            JsonValue value;
            if (!parseValue(value, depth + 1)) return false;
            out.array.push_back(std::move(value));
            skipWs();
            if (pos_ >= size_) return fail("unterminated JSON array");
            const char c = data_[pos_];
            if (c == ',') { ++pos_; continue; }
            if (c == ']') { ++pos_; return true; }
            return fail("expected ',' or ']' in array");
        }
    }

    static void appendUtf8(std::string& out, unsigned int cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parseHex4(unsigned int& out) {
        if (size_ - pos_ < 4) return fail("truncated \\u escape");
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = data_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<unsigned int>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<unsigned int>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<unsigned int>(c - 'A' + 10);
            else return fail("invalid \\u escape");
        }
        return true;
    }

    bool parseString(std::string& out) {
        ++pos_; // opening quote
        out.clear();
        while (pos_ < size_) {
            const unsigned char c = static_cast<unsigned char>(data_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return fail("control character in JSON string");
            if (c != '\\') { out.push_back(static_cast<char>(c)); continue; }
            if (pos_ >= size_) return fail("truncated JSON escape");
            const char esc = data_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned int cp = 0;
                    if (!parseHex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (size_ - pos_ < 2 || data_[pos_] != '\\' || data_[pos_ + 1] != 'u') {
                            return fail("unpaired surrogate in JSON string");
                        }
                        pos_ += 2;
                        unsigned int low = 0;
                        if (!parseHex4(low)) return false;
                        if (low < 0xDC00 || low > 0xDFFF) return fail("invalid surrogate pair");
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return fail("unpaired surrogate in JSON string");
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return fail("invalid escape sequence in JSON string");
            }
        }
        return fail("unterminated JSON string");
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (pos_ < size_ && data_[pos_] == '-') ++pos_;
        if (pos_ >= size_) return fail("invalid JSON number");
        if (data_[pos_] == '0') {
            ++pos_;
        } else if (data_[pos_] >= '1' && data_[pos_] <= '9') {
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
        } else {
            return fail("invalid JSON number");
        }
        if (pos_ < size_ && data_[pos_] == '.') {
            ++pos_;
            if (pos_ >= size_ || data_[pos_] < '0' || data_[pos_] > '9') return fail("invalid JSON fraction");
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
        }
        if (pos_ < size_ && (data_[pos_] == 'e' || data_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < size_ && (data_[pos_] == '+' || data_[pos_] == '-')) ++pos_;
            if (pos_ >= size_ || data_[pos_] < '0' || data_[pos_] > '9') return fail("invalid JSON exponent");
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') ++pos_;
        }
        const std::string text(data_ + start, pos_ - start);
        errno = 0;
        char* end = nullptr;
        const double value = std::strtod(text.c_str(), &end);
        if (end != text.c_str() + text.size() || errno == ERANGE || !std::isfinite(value)) {
            return fail("JSON number out of range");
        }
        out.type = JsonValue::Type::Number;
        out.number = value;
        return true;
    }
};

bool parseJsonText(const char* data, size_t size, JsonValue& out, std::string& out_error) {
    if (size > 16ull * 1024 * 1024) {
        out_error = "JSON document exceeds 16 MiB parser limit";
        return false;
    }
    JsonParser parser(data, size);
    if (!parser.parse(out)) {
        out_error = parser.error();
        return false;
    }
    return true;
}

// ===========================================================================
// Small text / path helpers
// ===========================================================================

bool isAsciiAlphaNumUnderscoreDash(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool isValidSceneId(const std::string& value) {
    if (value.empty() || value.size() > 128) return false;
    for (char c : value) {
        if (!isAsciiAlphaNumUnderscoreDash(c)) return false;
    }
    return true;
}

std::string trimCopy(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

size_t utf8CodepointCount(const std::string& s) {
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

std::string lowerExt(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    std::string ext = path.substr(dot);
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return ext;
}

bool startsWith(const std::string& s, const char* prefix) {
    const size_t n = std::strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

bool endsWith(const std::string& s, const char* suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

uint64_t readLe32(const uint8_t* p) {
    return static_cast<uint64_t>(p[0]) | (static_cast<uint64_t>(p[1]) << 8) |
           (static_cast<uint64_t>(p[2]) << 16) | (static_cast<uint64_t>(p[3]) << 24);
}

uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t readBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

// ===========================================================================
// Manifest validation
// ===========================================================================

bool isNumber(const JsonValue* v) {
    return v && v->type == JsonValue::Type::Number && std::isfinite(v->number);
}

bool isIntegerValue(const JsonValue* v) {
    return isNumber(v) && std::floor(v->number) == v->number &&
           std::fabs(v->number) <= 9007199254740992.0;
}

bool onlyAllowedKeys(const JsonValue& obj, std::initializer_list<const char*> allowed, const char* what, std::string& err) {
    if (obj.type != JsonValue::Type::Object) {
        err = std::string(what) + " must be an object";
        return false;
    }
    for (const auto& kv : obj.object) {
        bool ok = false;
        for (const char* a : allowed) {
            if (kv.first == a) { ok = true; break; }
        }
        if (!ok) {
            err = std::string(what) + " contains unsupported field: " + kv.first;
            return false;
        }
    }
    return true;
}

bool checkNumberArray(const JsonValue* v, size_t len, const char* label, std::string& err) {
    if (!v) return true;
    if (v->type != JsonValue::Type::Array || v->array.size() != len) {
        err = std::string(label) + " must contain exactly " + std::to_string(len) + " numbers";
        return false;
    }
    for (const auto& item : v->array) {
        if (!isNumber(&item)) {
            err = std::string(label) + " must contain finite numbers";
            return false;
        }
    }
    return true;
}

bool isModelAssetPath(const std::string& path) {
    if (!startsWith(path, "assets/models/")) return false;
    const std::string ext = lowerExt(path);
    return ext == ".glb" || ext == ".gltf";
}

bool isEnvImagePath(const std::string& path) {
    if (!startsWith(path, "assets/environment/")) return false;
    const std::string ext = lowerExt(path);
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp";
}

bool validateModelsArray(const JsonValue* models, std::set<std::string>& refs, std::string& err) {
    if (!models) return true;
    if (models->type != JsonValue::Type::Array) {
        err = "content.models must be an array";
        return false;
    }
    if (models->array.size() > 10000) {
        err = "content.models exceeds 10000 entries";
        return false;
    }
    std::set<std::string> ids;
    for (const auto& model : models->array) {
        if (!onlyAllowedKeys(model, {"id", "name", "asset", "position", "rotation", "scale"}, "model entry", err)) {
            return false;
        }
        const JsonValue* id = model.find("id");
        if (!id || id->type != JsonValue::Type::String || !isValidSceneId(id->string)) {
            err = "each model id must use letters, digits, underscore, or hyphen (max 128)";
            return false;
        }
        if (!ids.insert(id->string).second) {
            err = "duplicate model id: " + id->string;
            return false;
        }
        const JsonValue* asset = model.find("asset");
        if (!asset || asset->type != JsonValue::Type::String || !isSafeAssetPath(asset->string) ||
            !isModelAssetPath(asset->string)) {
            err = "model asset must be a .gltf or .glb file under assets/models/";
            return false;
        }
        refs.insert(asset->string);
        if (const JsonValue* name = model.find("name")) {
            if (name->type != JsonValue::Type::String || utf8CodepointCount(name->string) > 160) {
                err = "model name must be a string up to 160 characters";
                return false;
            }
        }
        if (!checkNumberArray(model.find("position"), 3, "model.position", err)) return false;
        if (!checkNumberArray(model.find("rotation"), 4, "model.rotation", err)) return false;
        if (!checkNumberArray(model.find("scale"), 3, "model.scale", err)) return false;
    }
    return true;
}

bool validateEnvironmentObject(const JsonValue& env, bool allow_sky_env, std::set<std::string>& refs, std::string& err) {
    if (env.type != JsonValue::Type::Object) {
        err = "environment must be an object";
        return false;
    }
    if (const JsonValue* type = env.find("type")) {
        if (!onlyAllowedKeys(env, {"type", "image", "rotationDegrees", "exposure"}, "environment", err)) return false;
        if (type->type != JsonValue::Type::String || type->string != "equirectangular") {
            err = "environment.type must be equirectangular";
            return false;
        }
        const JsonValue* image = env.find("image");
        if (!image || image->type != JsonValue::Type::String || !isSafeAssetPath(image->string) ||
            !isEnvImagePath(image->string)) {
            err = "environment image must be JPEG, PNG, or WebP under assets/environment/";
            return false;
        }
        refs.insert(image->string);
        if (const JsonValue* rot = env.find("rotationDegrees")) {
            if (!isNumber(rot) || rot->number < -360000 || rot->number > 360000) {
                err = "environment.rotationDegrees is out of range";
                return false;
            }
        }
        if (const JsonValue* exp = env.find("exposure")) {
            if (!isNumber(exp) || !(exp->number > 0.0) || exp->number > 64.0) {
                err = "environment.exposure must be greater than 0 and at most 64";
                return false;
            }
        }
        return true;
    }
    if (!allow_sky_env) {
        err = "environment must use equirectangular image form in Scene Pack v1";
        return false;
    }
    if (!onlyAllowedKeys(env, {"useSlNativeSky", "useSlNativeLighting", "weather", "weatherIntensity"},
                         "environment", err)) {
        return false;
    }
    if (const JsonValue* v = env.find("useSlNativeSky"); v && v->type != JsonValue::Type::Bool) {
        err = "environment.useSlNativeSky must be a boolean";
        return false;
    }
    if (const JsonValue* v = env.find("useSlNativeLighting"); v && v->type != JsonValue::Type::Bool) {
        err = "environment.useSlNativeLighting must be a boolean";
        return false;
    }
    if (const JsonValue* v = env.find("weather")) {
        if (v->type != JsonValue::Type::String || v->string.size() > 32) {
            err = "environment.weather must be a short string";
            return false;
        }
    }
    if (const JsonValue* v = env.find("weatherIntensity")) {
        if (!isNumber(v) || v->number < 0.0 || v->number > 1.0) {
            err = "environment.weatherIntensity must be between 0 and 1";
            return false;
        }
    }
    return true;
}

bool validateContentObject(const JsonValue& content, std::set<std::string>& refs, std::string& err) {
    if (!onlyAllowedKeys(content, {"environment", "models", "thumbnail"}, "content", err)) return false;
    const JsonValue* env = content.find("environment");
    const JsonValue* models = content.find("models");
    if (env) {
        if (!validateEnvironmentObject(*env, false, refs, err)) return false;
    }
    if (models) {
        if (!validateModelsArray(models, refs, err)) return false;
    }
    if (const JsonValue* thumb = content.find("thumbnail")) {
        if (thumb->type != JsonValue::Type::String || !isSafeAssetPath(thumb->string) ||
            !startsWith(thumb->string, "thumbnails/")) {
            err = "content.thumbnail must be an asset path under thumbnails/";
            return false;
        }
        refs.insert(thumb->string);
    }
    return true;
}

bool validateTerrainObject(const JsonValue& terrain, std::set<std::string>& refs, std::string& err) {
    if (!onlyAllowedKeys(terrain, {"heightmap", "splatmap", "sizeMeters", "heightRangeMeters", "skirtDepthMeters",
                                    "materials", "enableLocalCollision"}, "terrain", err)) {
        return false;
    }
    const JsonValue* hm = terrain.find("heightmap");
    if (!hm || hm->type != JsonValue::Type::String || !isSafeAssetPath(hm->string) ||
        !startsWith(hm->string, "terrain/")) {
        err = "terrain.heightmap must be an asset path under terrain/";
        return false;
    }
    const std::string hm_ext = lowerExt(hm->string);
    if (hm_ext != ".png" && hm_ext != ".raw" && hm_ext != ".r16") {
        err = "terrain.heightmap must be .png, .raw, or .r16";
        return false;
    }
    refs.insert(hm->string);
    if (const JsonValue* sm = terrain.find("splatmap")) {
        if (sm->type != JsonValue::Type::String) {
            err = "terrain.splatmap must be a string";
            return false;
        }
        if (!sm->string.empty()) {
            if (!isSafeAssetPath(sm->string) || !startsWith(sm->string, "terrain/")) {
                err = "terrain.splatmap must be an asset path under terrain/";
                return false;
            }
            refs.insert(sm->string);
        }
    }
    if (!checkNumberArray(terrain.find("sizeMeters"), 2, "terrain.sizeMeters", err)) return false;
    if (!checkNumberArray(terrain.find("heightRangeMeters"), 2, "terrain.heightRangeMeters", err)) return false;
    if (const JsonValue* sd = terrain.find("skirtDepthMeters")) {
        if (!isNumber(sd)) {
            err = "terrain.skirtDepthMeters must be a number";
            return false;
        }
    }
    if (const JsonValue* elc = terrain.find("enableLocalCollision")) {
        if (elc->type != JsonValue::Type::Bool) {
            err = "terrain.enableLocalCollision must be a boolean";
            return false;
        }
    }
    if (const JsonValue* mats = terrain.find("materials")) {
        if (!onlyAllowedKeys(*mats, {"sand", "grass", "rock"}, "terrain.materials", err)) return false;
        for (const auto& kv : mats->object) {
            if (!onlyAllowedKeys(kv.second, {"roughness", "albedo", "normal", "orm"},
                                 "terrain.materials layer", err)) {
                return false;
            }
            if (const JsonValue* rough = kv.second.find("roughness")) {
                if (!isNumber(rough)) {
                    err = "terrain material roughness must be a number";
                    return false;
                }
            }
            for (const char* tex : {"albedo", "normal", "orm"}) {
                const JsonValue* tp = kv.second.find(tex);
                if (!tp) continue;
                if (tp->type != JsonValue::Type::String) {
                    err = "terrain material texture must be a string";
                    return false;
                }
                if (tp->string.empty()) continue;
                if (!isSafeAssetPath(tp->string) || !startsWith(tp->string, "terrain/materials/")) {
                    err = "terrain material texture must be under terrain/materials/";
                    return false;
                }
                refs.insert(tp->string);
            }
        }
    }
    return true;
}

bool validateOptionalLayerFields(const JsonValue& root, std::string& err) {
    if (const JsonValue* v = root.find("min_z"); v && !isNumber(v)) { err = "min_z must be a number"; return false; }
    if (const JsonValue* v = root.find("max_z"); v && !isNumber(v)) { err = "max_z must be a number"; return false; }
    if (const JsonValue* v = root.find("layer_radius_z")) {
        if (!isNumber(v) || v->number <= 0.0) { err = "layer_radius_z must be a positive number"; return false; }
    }
    if (const JsonValue* v = root.find("audio_stream_url")) {
        if (v->type != JsonValue::Type::String || v->string.size() > 2048) {
            err = "audio_stream_url must be a string up to 2048 characters";
            return false;
        }
        if (!v->string.empty() && !startsWith(v->string, "http://") && !startsWith(v->string, "https://")) {
            err = "audio_stream_url must start with http:// or https://";
            return false;
        }
    }
    if (const JsonValue* v = root.find("hide_outside_parcel"); v && v->type != JsonValue::Type::Bool) {
        err = "hide_outside_parcel must be a boolean";
        return false;
    }
    if (const JsonValue* v = root.find("ocean_enabled"); v && v->type != JsonValue::Type::Bool) {
        err = "ocean_enabled must be a boolean";
        return false;
    }
    if (const JsonValue* v = root.find("ground_type")) {
        if (v->type != JsonValue::Type::String || v->string.size() > 32) {
            err = "ground_type must be a short string";
            return false;
        }
    }
    if (const JsonValue* v = root.find("env_settings"); v && v->type != JsonValue::Type::Object) {
        err = "env_settings must be an object";
        return false;
    }
    if (const JsonValue* fp = root.find("footprint_xy")) {
        if (fp->type != JsonValue::Type::Array || fp->array.size() > 4096) {
            err = "footprint_xy must be an array of [x,y] points";
            return false;
        }
        for (const auto& pt : fp->array) {
            if (pt.type != JsonValue::Type::Array || pt.array.size() != 2 ||
                !isNumber(&pt.array[0]) || !isNumber(&pt.array[1])) {
                err = "footprint_xy must contain only [x,y] number pairs";
                return false;
            }
        }
    }
    return true;
}

bool validateManifestValue(const JsonValue& root, LocalScenePack& out, std::set<std::string>& refs, std::string& err) {
    if (root.type != JsonValue::Type::Object) {
        err = "manifest root must be an object";
        return false;
    }
    const JsonValue* format = root.find("format");
    if (!format || format->type != JsonValue::Type::String || format->string != kPackFormat) {
        err = "unsupported Scene Pack format";
        return false;
    }
    const JsonValue* version = root.find("formatVersion");
    if (!isIntegerValue(version) || (version->number != 1 && version->number != 2)) {
        err = "unsupported Scene Pack formatVersion";
        return false;
    }
    out.format = format->string;
    out.format_version = static_cast<int>(version->number);

    const JsonValue* scene = root.find("scene");
    if (!scene || !onlyAllowedKeys(*scene,
                                   {"id", "title", "description", "createdAt", "updatedAt", "sourceSceneId"},
                                   "scene", err)) {
        if (err.empty()) err = "scene must be an object";
        return false;
    }
    const JsonValue* scene_id = scene->find("id");
    if (!scene_id || scene_id->type != JsonValue::Type::String || !isValidSceneId(scene_id->string)) {
        err = "scene.id must be a non-empty string up to 128 characters using letters, digits, underscore, or hyphen";
        return false;
    }
    const JsonValue* title = scene->find("title");
    if (!title || title->type != JsonValue::Type::String || trimCopy(title->string).empty() ||
        utf8CodepointCount(title->string) > 160) {
        err = "scene.title must be a non-empty string up to 160 characters";
        return false;
    }
    if (const JsonValue* desc = scene->find("description")) {
        if (desc->type != JsonValue::Type::String || utf8CodepointCount(desc->string) > 4000) {
            err = "scene.description must be a string up to 4000 characters";
            return false;
        }
        out.description = desc->string;
    }
    for (const char* field : {"createdAt", "updatedAt", "sourceSceneId"}) {
        if (const JsonValue* v = scene->find(field)) {
            if (v->type != JsonValue::Type::String) {
                err = std::string("scene.") + field + " must be a string";
                return false;
            }
        }
    }
    out.scene_id = scene_id->string;
    out.title = title->string;

    const JsonValue* content = root.find("content");
    const JsonValue* env = root.find("environment");
    const JsonValue* terrain = root.find("terrain");
    const JsonValue* water = root.find("water");
    const JsonValue* objects = root.find("objects");

    if (out.format_version == 1) {
        if (!onlyAllowedKeys(root, {"format", "formatVersion", "scene", "content"}, "manifest", err)) return false;
        if (!content) {
            err = "manifest must contain content";
            return false;
        }
        if (!validateContentObject(*content, refs, err)) return false;
        if (!content->find("environment") && !content->find("models")) {
            err = "content must define an environment or models";
            return false;
        }
    } else {
        if (!onlyAllowedKeys(root,
                             {"format", "formatVersion", "scene", "content", "environment", "terrain", "water",
                              "objects", "env_settings", "ocean_enabled", "ground_type", "layer_radius_z",
                              "min_z", "max_z", "footprint_xy", "audio_stream_url", "hide_outside_parcel"},
                             "manifest", err)) {
            return false;
        }
        if (content && !validateContentObject(*content, refs, err)) return false;
        if (env) {
            // Top-level environment is either the v2 SL-native-sky form or a v1 equirectangular block.
            if (!validateEnvironmentObject(*env, true, refs, err)) return false;
        }
        if (terrain && !validateTerrainObject(*terrain, refs, err)) return false;
        bool has_water = false;
        if (water) {
            if (water->type != JsonValue::Type::String) {
                err = "water must be an asset path string";
                return false;
            }
            if (!water->string.empty()) {
                if (!isSafeAssetPath(water->string) || !startsWith(water->string, "water/") ||
                    !endsWith(water->string, ".json")) {
                    err = "water config must be a .json file under water/";
                    return false;
                }
                refs.insert(water->string);
                out.water_asset_path = water->string;
                has_water = true;
            }
        }
        bool has_optional_glb = false;
        if (objects) {
            if (!onlyAllowedKeys(*objects, {"optionalGlb"}, "objects", err)) return false;
            if (const JsonValue* glb = objects->find("optionalGlb")) {
                if (glb->type != JsonValue::Type::String) {
                    err = "objects.optionalGlb must be a string";
                    return false;
                }
                if (!glb->string.empty()) {
                    if (!isSafeAssetPath(glb->string) || !startsWith(glb->string, "objects/") ||
                        !endsWith(glb->string, ".glb")) {
                        err = "objects.optionalGlb must be a .glb under objects/";
                        return false;
                    }
                    refs.insert(glb->string);
                    has_optional_glb = true;
                }
            }
        }
        if (!validateOptionalLayerFields(root, err)) return false;

        const bool has_models = content && content->find("models");
        const bool has_env = content && content->find("environment");
        if (!terrain && !has_water && !has_models && !has_env && !has_optional_glb) {
            err = "manifest defines no scene content (terrain, water, models, or environment)";
            return false;
        }
    }

    out.assets.clear();
    out.total_asset_bytes = 0;
    for (const auto& ref : refs) {
        out.assets.push_back(LocalSceneAsset{ref, 0});
    }
    return true;
}

// ===========================================================================
// Asset content validation
// ===========================================================================

bool validateGltfDocument(const JsonValue& doc, std::string& err) {
    if (doc.type != JsonValue::Type::Object) {
        err = "glTF document must be an object";
        return false;
    }
    const JsonValue* asset = doc.find("asset");
    const JsonValue* version = asset ? asset->find("version") : nullptr;
    if (!asset || asset->type != JsonValue::Type::Object || !version ||
        version->type != JsonValue::Type::String || version->string != "2.0") {
        err = "glTF asset.version must be 2.0";
        return false;
    }
    for (const char* section : {"buffers", "images"}) {
        const JsonValue* arr = doc.find(section);
        if (!arr) continue;
        if (arr->type != JsonValue::Type::Array) {
            err = std::string("glTF ") + section + " must be an array";
            return false;
        }
        for (const auto& entry : arr->array) {
            if (entry.type != JsonValue::Type::Object) continue;
            const JsonValue* uri = entry.find("uri");
            if (!uri) continue;
            if (uri->type != JsonValue::Type::String || !startsWith(uri->string, "data:")) {
                err = std::string("glTF external URI is not allowed; embed resources as data URIs or use GLB (") +
                      section + ")";
                return false;
            }
        }
    }
    return true;
}

bool validatePngHeader(const std::vector<uint8_t>& data, bool is_env, std::string& err) {
    static const uint8_t kMagic[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (data.size() < 8 || std::memcmp(data.data(), kMagic, 8) != 0) {
        err = "invalid PNG signature";
        return false;
    }
    if (is_env) {
        if (data.size() < 24 || std::memcmp(data.data() + 12, "IHDR", 4) != 0) {
            err = "environment PNG is missing IHDR";
            return false;
        }
        const uint32_t width = readBe32(data.data() + 16);
        const uint32_t height = readBe32(data.data() + 20);
        if (height == 0 || width != height * 2) {
            err = "equirectangular environment image must have 2:1 dimensions";
            return false;
        }
    }
    return true;
}

bool validateJpegHeader(const std::vector<uint8_t>& data, bool is_env, std::string& err) {
    if (data.size() < 2 || data[0] != 0xFF || data[1] != 0xD8) {
        err = "invalid JPEG signature";
        return false;
    }
    if (!is_env) return true;
    size_t i = 2;
    while (i + 9 < data.size()) {
        if (data[i] != 0xFF) { ++i; continue; }
        const uint8_t marker = data[i + 1];
        i += 2;
        if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (i + 2 > data.size()) break;
        const size_t seg_len = (static_cast<size_t>(data[i]) << 8) | data[i + 1];
        if (seg_len < 2 || i + seg_len > data.size()) break;
        const bool is_sof = (marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
                            (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF);
        if (is_sof && i + 7 <= data.size()) {
            const uint32_t height = (static_cast<uint32_t>(data[i + 3]) << 8) | data[i + 4];
            const uint32_t width = (static_cast<uint32_t>(data[i + 5]) << 8) | data[i + 6];
            if (height == 0 || width != height * 2) {
                err = "equirectangular environment image must have 2:1 dimensions";
                return false;
            }
            return true;
        }
        i += seg_len;
    }
    return true; // dimensions not parsed: signature is still valid
}

bool validateWebpHeader(const std::vector<uint8_t>& data, std::string& err) {
    if (data.size() < 12 || std::memcmp(data.data(), "RIFF", 4) != 0 ||
        std::memcmp(data.data() + 8, "WEBP", 4) != 0) {
        err = "invalid WebP signature";
        return false;
    }
    return true;
}

bool validateGlbBytes(const std::vector<uint8_t>& data, std::string& err) {
    if (data.size() < 20 || std::memcmp(data.data(), "glTF", 4) != 0) {
        err = "invalid GLB header";
        return false;
    }
    const uint32_t version = static_cast<uint32_t>(readLe32(data.data() + 4));
    const uint64_t declared = readLe32(data.data() + 8);
    if (version != 2 || declared != data.size()) {
        err = "GLB must be version 2 with a correct declared length";
        return false;
    }
    constexpr uint32_t kJsonChunk = 0x4E4F534A; // "JSON" little-endian
    constexpr uint32_t kBinChunk = 0x004E4942;  // "BIN\0" little-endian
    size_t offset = 12;
    bool found_json = false;
    bool found_bin = false;
    int chunk_index = 0;
    while (offset < data.size()) {
        if (offset + 8 > data.size()) {
            err = "truncated GLB chunk header";
            return false;
        }
        const uint32_t chunk_len = static_cast<uint32_t>(readLe32(data.data() + offset));
        const uint32_t chunk_type = static_cast<uint32_t>(readLe32(data.data() + offset + 4));
        offset += 8;
        if (chunk_len % 4 != 0) {
            err = "GLB chunk length must be 4-byte aligned";
            return false;
        }
        if (chunk_len > data.size() - offset) {
            err = "truncated GLB chunk";
            return false;
        }
        if (chunk_index == 0 && chunk_type != kJsonChunk) {
            err = "GLB JSON chunk must be first";
            return false;
        }
        if (chunk_type == kJsonChunk) {
            if (found_json) {
                err = "GLB must contain exactly one JSON chunk";
                return false;
            }
            if (found_bin) {
                err = "GLB JSON chunk is out of order";
                return false;
            }
            size_t text_len = chunk_len;
            const char* text = reinterpret_cast<const char*>(data.data() + offset);
            while (text_len > 0) {
                const char c = text[text_len - 1];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0') --text_len;
                else break;
            }
            JsonValue doc;
            std::string json_err;
            if (!parseJsonText(text, text_len, doc, json_err)) {
                err = "invalid GLB JSON chunk: " + json_err;
                return false;
            }
            if (!validateGltfDocument(doc, err)) return false;
            found_json = true;
        } else if (chunk_type == kBinChunk) {
            if (!found_json || found_bin) {
                err = "GLB BIN chunk is duplicated or out of order";
                return false;
            }
            found_bin = true;
        }
        offset += chunk_len;
        ++chunk_index;
    }
    if (!found_json) {
        err = "GLB is missing its JSON chunk";
        return false;
    }
    return true;
}

// ===========================================================================
// Bounded file I/O + ZIP reader
// ===========================================================================

bool getFileSize(const std::string& path, uint64_t& out_size, std::string& err) {
    std::error_code ec;
    const auto size = fs::file_size(fs::path(path), ec);
    if (ec) {
        err = "cannot read file size: " + path + " (" + ec.message() + ")";
        return false;
    }
    out_size = static_cast<uint64_t>(size);
    return true;
}

bool readFileRange(const std::string& path, uint64_t offset, uint64_t length, std::vector<uint8_t>& out, std::string& err) {
    out.assign(static_cast<size_t>(length), 0);
    if (length == 0) return true;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot open archive: " + path;
        return false;
    }
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!in) {
        err = "archive seek failed";
        return false;
    }
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(length));
    if (static_cast<uint64_t>(in.gcount()) != length) {
        err = "archive is truncated";
        return false;
    }
    return true;
}

bool readBoundedFile(const std::string& path, uint64_t max_bytes, std::vector<uint8_t>& out, std::string& err) {
    uint64_t size = 0;
    if (!getFileSize(path, size, err)) return false;
    if (size > max_bytes) {
        err = "file exceeds size limit: " + path;
        return false;
    }
    return readFileRange(path, 0, size, out, err);
}

struct ZipEntry {
    std::string name;
    uint16_t flags{0};
    uint16_t method{0};
    uint32_t crc{0};
    uint64_t comp_size{0};
    uint64_t uncomp_size{0};
    uint64_t local_offset{0};
    bool is_dir{false};
};

// Parse the central directory of a .inrealm archive and enforce structural
// limits (file count, sizes, compression ratio, duplicate/unsafe names,
// symlinks, encryption, unsupported compression).
bool readZipDirectory(const std::string& pack_path, std::vector<ZipEntry>& entries, std::string& err) {
    uint64_t file_size = 0;
    if (!getFileSize(pack_path, file_size, err)) return false;
    if (file_size == 0) {
        err = "input is not a valid ZIP Scene Pack (empty file)";
        return false;
    }
    if (file_size > kMaxArchiveBytes) {
        err = "Scene Pack archive exceeds maximum allowed size";
        return false;
    }
    if (file_size < 22) {
        err = "input is not a valid ZIP Scene Pack";
        return false;
    }

    const uint64_t max_tail = 22 + 65535 + 20;
    const uint64_t tail_len = std::min<uint64_t>(file_size, max_tail);
    const uint64_t tail_off = file_size - tail_len;
    std::vector<uint8_t> tail;
    if (!readFileRange(pack_path, tail_off, tail_len, tail, err)) return false;

    size_t eocd = SIZE_MAX;
    for (size_t i = tail.size() - 22 + 1; i-- > 0;) {
        if (readLe32(tail.data() + i) == 0x06054b50u) {
            const uint16_t comment_len = readLe16(tail.data() + i + 20);
            if (i + 22 + comment_len <= tail.size()) {
                eocd = i;
                break;
            }
        }
    }
    if (eocd == SIZE_MAX) {
        err = "input is not a valid ZIP Scene Pack (missing end of central directory)";
        return false;
    }
    const uint8_t* e = tail.data() + eocd;
    const uint16_t disk_no = readLe16(e + 4);
    const uint16_t cd_disk = readLe16(e + 6);
    const uint16_t entries_disk = readLe16(e + 8);
    const uint16_t entries_total = readLe16(e + 10);
    const uint64_t cd_size = readLe32(e + 12);
    const uint64_t cd_offset = readLe32(e + 16);
    if (entries_total == 0xFFFFu || entries_disk == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_offset == 0xFFFFFFFFu) {
        err = "ZIP64 Scene Pack archives are not supported";
        return false;
    }
    if (disk_no != 0 || cd_disk != 0 || entries_disk != entries_total) {
        err = "multi-disk ZIP archives are not supported";
        return false;
    }
    if (entries_total == 0) {
        err = "archive file count is invalid or exceeds limit";
        return false;
    }
    if (entries_total > kMaxFiles) {
        err = "archive file count exceeds limit";
        return false;
    }
    if (cd_size == 0 || cd_offset + cd_size > file_size) {
        err = "archive central directory is invalid";
        return false;
    }
    if (cd_size > 16ull * 1024 * 1024) {
        err = "archive central directory is too large";
        return false;
    }
    std::vector<uint8_t> cd;
    if (!readFileRange(pack_path, cd_offset, cd_size, cd, err)) return false;

    entries.clear();
    entries.reserve(entries_total);
    std::set<std::string> names;
    std::set<std::string> dir_names;
    uint64_t total_uncompressed = 0;
    size_t pos = 0;
    for (uint16_t idx = 0; idx < entries_total; ++idx) {
        if (pos + 46 > cd.size() || readLe32(cd.data() + pos) != 0x02014b50u) {
            err = "archive central directory entry is corrupted";
            return false;
        }
        const uint8_t* c = cd.data() + pos;
        ZipEntry ze;
        ze.flags = readLe16(c + 8);
        ze.method = readLe16(c + 10);
        ze.crc = static_cast<uint32_t>(readLe32(c + 16));
        ze.comp_size = readLe32(c + 20);
        ze.uncomp_size = readLe32(c + 24);
        const uint16_t name_len = readLe16(c + 28);
        const uint16_t extra_len = readLe16(c + 30);
        const uint16_t comment_len = readLe16(c + 32);
        const uint16_t disk_start = readLe16(c + 34);
        const uint32_t external_attrs = static_cast<uint32_t>(readLe32(c + 38));
        ze.local_offset = readLe32(c + 42);
        if (pos + 46 + name_len + extra_len + comment_len > cd.size()) {
            err = "archive central directory entry is truncated";
            return false;
        }
        ze.name.assign(reinterpret_cast<const char*>(c + 46), name_len);
        pos += 46u + name_len + extra_len + comment_len;

        if (ze.name.empty() || ze.name.size() > 1024) {
            err = "archive entry name is invalid";
            return false;
        }
        if (ze.name.find('\0') != std::string::npos) {
            err = "archive entry name contains NUL";
            return false;
        }
        if (ze.flags & 0x0001u) {
            err = "encrypted archive entries are not supported: " + ze.name;
            return false;
        }
        if (ze.method != 0 && ze.method != 8) {
            err = "unsupported ZIP compression method for: " + ze.name;
            return false;
        }
        if (disk_start != 0) {
            err = "multi-disk ZIP archives are not supported";
            return false;
        }
        const uint32_t unix_mode = (external_attrs >> 16) & 0xFFFFu;
        if ((unix_mode & 0xF000u) == 0xA000u) {
            err = "symbolic links are not allowed: " + ze.name;
            return false;
        }
        ze.is_dir = ze.name.back() == '/';
        if (ze.is_dir) {
            const std::string dir = ze.name.substr(0, ze.name.size() - 1);
            if (!isSafeAssetPath(dir)) {
                err = "unsafe archive directory path: " + ze.name;
                return false;
            }
            if (!dir_names.insert(dir).second || names.count(dir)) {
                err = "duplicate archive entry: " + ze.name;
                return false;
            }
            entries.push_back(std::move(ze));
            continue;
        }
        if (!isSafeAssetPath(ze.name)) {
            err = "unsafe archive entry path: " + ze.name;
            return false;
        }
        if (!names.insert(ze.name).second || dir_names.count(ze.name)) {
            err = "duplicate archive entry: " + ze.name;
            return false;
        }
        if (ze.uncomp_size > kMaxFileBytes) {
            err = "archive member exceeds per-file limit: " + ze.name;
            return false;
        }
        total_uncompressed += ze.uncomp_size;
        if (total_uncompressed > kMaxTotalBytes) {
            err = "archive exceeds total uncompressed size limit";
            return false;
        }
        if (ze.comp_size == 0 && ze.uncomp_size > 0) {
            err = "invalid compressed size: " + ze.name;
            return false;
        }
        if (ze.comp_size > 0 && ze.uncomp_size / ze.comp_size > kMaxCompressionRatio) {
            err = "compression ratio exceeds limit: " + ze.name;
            return false;
        }
        if (ze.local_offset >= file_size) {
            err = "archive entry offset is invalid: " + ze.name;
            return false;
        }
        entries.push_back(std::move(ze));
    }

    // Directory entries must actually be used by an allowed file.
    for (const auto& dir : dir_names) {
        bool used = false;
        const std::string prefix = dir + "/";
        for (const auto& n : names) {
            if (n != kManifestName && startsWith(n, prefix.c_str())) { used = true; break; }
        }
        if (!used) {
            err = "archive contains an unused directory: " + dir;
            return false;
        }
    }
    return true;
}

const ZipEntry* findZipEntry(const std::vector<ZipEntry>& entries, const std::string& name) {
    for (const auto& e : entries) {
        if (!e.is_dir && e.name == name) return &e;
    }
    return nullptr;
}

// Decompress one entry with CRC-32 verification. Memory use is bounded by the
// entry's declared uncompressed size (<= kMaxFileBytes).
bool extractZipEntry(const std::string& pack_path, const ZipEntry& entry, std::vector<uint8_t>& out, std::string& err) {
    std::vector<uint8_t> header;
    if (!readFileRange(pack_path, entry.local_offset, 30, header, err)) return false;
    if (readLe32(header.data()) != 0x04034b50u) {
        err = "archive local header is corrupted: " + entry.name;
        return false;
    }
    const uint16_t local_flags = readLe16(header.data() + 6);
    const uint16_t local_method = readLe16(header.data() + 8);
    const uint16_t local_name_len = readLe16(header.data() + 26);
    const uint16_t local_extra_len = readLe16(header.data() + 28);
    if (local_flags & 0x0001u) {
        err = "encrypted archive entries are not supported: " + entry.name;
        return false;
    }
    if (local_method != entry.method) {
        err = "archive local header method mismatch: " + entry.name;
        return false;
    }
    if (local_name_len != entry.name.size()) {
        err = "archive local header name mismatch: " + entry.name;
        return false;
    }
    std::vector<uint8_t> local_name;
    if (!readFileRange(pack_path, entry.local_offset + 30, local_name_len, local_name, err)) return false;
    if (std::memcmp(local_name.data(), entry.name.data(), local_name_len) != 0) {
        err = "archive local header name mismatch: " + entry.name;
        return false;
    }
    if (entry.comp_size > kMaxFileBytes + 1024 * 1024) {
        err = "archive member compressed size exceeds limit: " + entry.name;
        return false;
    }
    const uint64_t data_offset = entry.local_offset + 30 + local_name_len + local_extra_len;
    std::vector<uint8_t> comp;
    if (!readFileRange(pack_path, data_offset, entry.comp_size, comp, err)) return false;

    out.clear();
    if (entry.method == 0) {
        if (entry.comp_size != entry.uncomp_size) {
            err = "stored archive member size mismatch: " + entry.name;
            return false;
        }
        out = std::move(comp);
    } else {
        out.resize(static_cast<size_t>(entry.uncomp_size));
        z_stream zs{};
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
            err = "zlib inflate initialization failed";
            return false;
        }
        zs.next_in = comp.data();
        zs.avail_in = static_cast<uInt>(comp.size());
        uint8_t dummy = 0;
        if (out.empty()) {
            // One spare output byte lets zlib reach Z_STREAM_END; any real output
            // byte would make total_out != 0 and fail the size check below.
            zs.next_out = &dummy;
            zs.avail_out = 1;
        } else {
            zs.next_out = out.data();
            zs.avail_out = static_cast<uInt>(out.size());
        }
        const int rc = inflate(&zs, Z_FINISH);
        const uint64_t total_out = static_cast<uint64_t>(zs.total_out);
        inflateEnd(&zs);
        if (rc != Z_STREAM_END || total_out != entry.uncomp_size) {
            err = "deflate stream is invalid or does not match declared size: " + entry.name;
            return false;
        }
    }

    const uLong crc = crc32(0L, Z_NULL, 0);
    const uLong actual = out.empty() ? crc : crc32(crc, out.data(), static_cast<uInt>(out.size()));
    if (static_cast<uint32_t>(actual) != entry.crc) {
        err = "CRC mismatch in archive member: " + entry.name;
        return false;
    }
    return true;
}

bool readInstalledManifestFile(const std::string& directory, std::string& out_json, uint64_t& out_size, std::string& err) {
    const fs::path manifest_path = fs::path(directory) / kManifestName;
    std::vector<uint8_t> bytes;
    if (!readBoundedFile(manifest_path.string(), kMaxManifestBytes, bytes, err)) return false;
    out_json.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    out_size = bytes.size();
    return true;
}

bool buildEntryFromInstalledDir(const std::string& directory, LocalSceneEntry& out) {
    std::string manifest;
    uint64_t manifest_size = 0;
    std::string err;
    if (!readInstalledManifestFile(directory, manifest, manifest_size, err)) return false;
    LocalScenePack pack;
    if (!parseManifestJson(manifest, pack, err)) return false;
    out = LocalSceneEntry{};
    out.scene_id = pack.scene_id;
    out.title = pack.title;
    out.description = pack.description;
    out.directory = directory;
    out.asset_count = static_cast<uint32_t>(pack.assets.size());
    out.assets = pack.assets;
    out.total_asset_bytes = 0;
    const fs::path root(directory);
    for (auto& asset : out.assets) {
        std::error_code ec;
        const auto size = fs::file_size(root / fs::path(asset.path), ec);
        asset.size = ec ? 0 : static_cast<uint64_t>(size);
        out.total_asset_bytes += asset.size;
    }
    std::error_code ec;
    const auto ftime = fs::last_write_time(root / kManifestName, ec);
    if (!ec) {
        const auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
        out.imported_unix_time = static_cast<int64_t>(std::chrono::system_clock::to_time_t(sctp));
    }
    return true;
}

bool writeBytesToFile(const fs::path& path, const std::vector<uint8_t>& bytes, std::string& err) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
        err = "cannot create asset directory: " + path.parent_path().string() + " (" + ec.message() + ")";
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        err = "cannot write extracted asset: " + path.string();
        return false;
    }
    if (!bytes.empty()) {
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    if (!out.good()) {
        err = "failed while writing extracted asset: " + path.string();
        return false;
    }
    return true;
}

} // namespace

// ===========================================================================
// Public API
// ===========================================================================


bool parseWaterJson(const std::string& water_json, WaterSystemSpec& out, std::string& out_error) {
    out_error.clear();
    if (water_json.empty() || water_json.size() > 4ull * 1024 * 1024) {
        out_error = "water JSON is empty or exceeds the 4 MiB limit";
        return false;
    }
    JsonValue root;
    std::string json_error;
    if (!parseJsonText(water_json.data(), water_json.size(), root, json_error)) {
        out_error = "water/water.json is invalid: " + json_error;
        return false;
    }
    if (!onlyAllowedKeys(root, {"enabled", "levelY", "shallowColor", "deepColor", "ocean", "lakes", "streams",
                                  "localWaterLevelMeters", "sizeMeters", "waveAmplitude"},
                         "water document", out_error)) return false;

    WaterSystemSpec parsed;
    auto read_color = [](const JsonValue* value, std::array<float, 4>& color, const char* label, std::string& err) {
        if (!value || value->type != JsonValue::Type::String || value->string.size() != 7 || value->string[0] != '#') {
            err = std::string(label) + " must be a #RRGGBB color";
            return false;
        }
        auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (int i = 0; i < 3; ++i) {
            const int hi = hex(value->string[1 + i * 2]);
            const int lo = hex(value->string[2 + i * 2]);
            if (hi < 0 || lo < 0) { err = std::string(label) + " contains invalid hex digits"; return false; }
            color[static_cast<size_t>(i)] = static_cast<float>(hi * 16 + lo) / 255.0f;
        }
        return true;
    };
    auto read_number = [&](const JsonValue* v, float& dst, const char* label) {
        if (!isNumber(v) || std::fabs(v->number) > 1000000.0) {
            out_error = std::string(label) + " must be a finite number within +/- 1,000,000";
            return false;
        }
        dst = static_cast<float>(v->number);
        return true;
    };
    if (!root.find("ocean") && root.find("localWaterLevelMeters")) {
        const JsonValue* legacy_level = root.find("localWaterLevelMeters");
        const JsonValue* legacy_wave = root.find("waveAmplitude");
        const JsonValue* legacy_size = root.find("sizeMeters");
        if (!isNumber(legacy_level) || !isNumber(legacy_wave) ||
            !legacy_size || legacy_size->type != JsonValue::Type::Array || legacy_size->array.size() != 2 ||
            !isNumber(&legacy_size->array[0]) || !isNumber(&legacy_size->array[1]) ||
            legacy_size->array[0].number <= 0.0 || legacy_size->array[1].number <= 0.0) {
            out_error = "legacy water document requires finite localWaterLevelMeters, waveAmplitude, and positive sizeMeters";
            return false;
        }
        parsed.ocean_level_meters = static_cast<float>(legacy_level->number);
        parsed.ocean_material.wave_amplitude = static_cast<float>(legacy_wave->number);
        if (const JsonValue* legacy_enabled = root.find("enabled")) {
            if (legacy_enabled->type != JsonValue::Type::Bool) { out_error = "legacy water enabled must be boolean"; return false; }
            parsed.ocean_enabled = legacy_enabled->boolean;
        }
        if (const JsonValue* color = root.find("shallowColor")) {
            if (!read_color(color, parsed.ocean_material.shallow_color, "shallowColor", out_error)) return false;
        }
        if (const JsonValue* color = root.find("deepColor")) {
            if (!read_color(color, parsed.ocean_material.deep_color, "deepColor", out_error)) return false;
        }
        out = std::move(parsed);
        return true;
    }
    const JsonValue* ocean = root.find("ocean");
    const JsonValue* lakes = root.find("lakes");
    const JsonValue* streams = root.find("streams");
    if (!ocean || !lakes || !streams ||
        !onlyAllowedKeys(*ocean, {"enabled", "levelMeters", "shallowColor", "deepColor",
                                  "waveAmplitude", "waveFrequency", "horizonFog"}, "water.ocean", out_error)) {
        if (out_error.empty()) out_error = "water document requires ocean, lakes, and streams";
        return false;
    }
    const JsonValue* enabled = ocean->find("enabled");
    if (!enabled || enabled->type != JsonValue::Type::Bool ||
        !read_number(ocean->find("levelMeters"), parsed.ocean_level_meters, "ocean.levelMeters") ||
        !read_color(ocean->find("shallowColor"), parsed.ocean_material.shallow_color, "ocean.shallowColor", out_error) ||
        !read_color(ocean->find("deepColor"), parsed.ocean_material.deep_color, "ocean.deepColor", out_error) ||
        !read_number(ocean->find("waveAmplitude"), parsed.ocean_material.wave_amplitude, "ocean.waveAmplitude") ||
        !read_number(ocean->find("waveFrequency"), parsed.ocean_material.wave_frequency, "ocean.waveFrequency")) {
        if (out_error.empty()) out_error = "water.ocean.enabled must be boolean";
        return false;
    }
    parsed.ocean_enabled = enabled->boolean;
    const JsonValue* horizon_fog = ocean->find("horizonFog");
    if (!horizon_fog || horizon_fog->type != JsonValue::Type::Bool) {
        out_error = "ocean.horizonFog must be boolean";
        return false;
    }
    parsed.ocean_horizon_fog = horizon_fog->boolean;
    if (parsed.ocean_material.wave_amplitude < 0.0f || parsed.ocean_material.wave_amplitude > 20.0f ||
        parsed.ocean_material.wave_frequency < 0.0f || parsed.ocean_material.wave_frequency > 100.0f) {
        out_error = "ocean wave parameters are outside supported limits";
        return false;
    }
    if (lakes->type != JsonValue::Type::Array || lakes->array.size() > 512 ||
        streams->type != JsonValue::Type::Array || streams->array.size() > 512) {
        out_error = "water lakes/streams must be arrays with at most 512 entries";
        return false;
    }
    auto read_point2 = [&](const JsonValue& value, WaterPoint2D& point, const char* label) {
        if (!onlyAllowedKeys(value, {"x", "z"}, label, out_error)) return false;
        return read_number(value.find("x"), point.x, label) && read_number(value.find("z"), point.z, label);
    };
    for (size_t i = 0; i < lakes->array.size(); ++i) {
        const JsonValue& item = lakes->array[i];
        const std::string label = "water.lakes[" + std::to_string(i) + "]";
        if (!onlyAllowedKeys(item, {"id", "center", "radiusMeters", "elevationMeters", "rippleStrength", "boundaryPoints"},
                             label.c_str(), out_error)) return false;
        const JsonValue* id = item.find("id");
        const JsonValue* center = item.find("center");
        LakeWaterBodySpec lake;
        if (!id || id->type != JsonValue::Type::String || id->string.empty() || id->string.size() > 128 ||
            !center || !read_point2(*center, lake.center, (label + ".center").c_str()) ||
            !read_number(item.find("radiusMeters"), lake.radius_meters, (label + ".radiusMeters").c_str()) ||
            !read_number(item.find("elevationMeters"), lake.elevation_meters, (label + ".elevationMeters").c_str()) ||
            !read_number(item.find("rippleStrength"), lake.ripple_strength, (label + ".rippleStrength").c_str())) return false;
        if (lake.radius_meters <= 0.0f || lake.radius_meters > 100000.0f ||
            lake.ripple_strength < 0.0f || lake.ripple_strength > 1.0f) {
            out_error = label + " radius/rippleStrength is outside supported limits";
            return false;
        }
        lake.id = id->string;
        lake.name = lake.id;
        if (const JsonValue* boundary = item.find("boundaryPoints")) {
            if (boundary->type != JsonValue::Type::Array || boundary->array.size() < 3 || boundary->array.size() > 256) {
                out_error = label + ".boundaryPoints must contain 3..256 points";
                return false;
            }
            for (const auto& point_value : boundary->array) {
                WaterPoint2D point;
                if (!read_point2(point_value, point, (label + ".boundaryPoints[]").c_str())) return false;
                lake.boundary_points.push_back(point);
            }
        }
        parsed.lakes.push_back(std::move(lake));
    }
    for (size_t i = 0; i < streams->array.size(); ++i) {
        const JsonValue& item = streams->array[i];
        const std::string label = "water.streams[" + std::to_string(i) + "]";
        if (!onlyAllowedKeys(item, {"id", "points", "widthMeters", "flowSpeed", "foamIntensity"},
                             label.c_str(), out_error)) return false;
        const JsonValue* id = item.find("id");
        const JsonValue* points = item.find("points");
        RiverWaterBodySpec river;
        if (!id || id->type != JsonValue::Type::String || id->string.empty() || id->string.size() > 128 ||
            !points || points->type != JsonValue::Type::Array || points->array.size() < 3 || points->array.size() > 256 ||
            !read_number(item.find("widthMeters"), river.width_meters, (label + ".widthMeters").c_str()) ||
            !read_number(item.find("flowSpeed"), river.flow_speed, (label + ".flowSpeed").c_str()) ||
            !read_number(item.find("foamIntensity"), river.foam_intensity, (label + ".foamIntensity").c_str())) return false;
        if (river.width_meters <= 0.0f || river.width_meters > 10000.0f ||
            river.flow_speed < 0.0f || river.flow_speed > 100.0f ||
            river.foam_intensity < 0.0f || river.foam_intensity > 1.0f) {
            out_error = label + " width/flow/foam values are outside supported limits";
            return false;
        }
        river.id = id->string;
        river.name = river.id;
        for (const auto& point_value : points->array) {
            WaterPoint2D point;
            if (!read_point2(point_value, point, (label + ".points[]").c_str())) return false;
            river.points.push_back(point);
        }
        parsed.rivers.push_back(std::move(river));
    }
    out = std::move(parsed);
    return true;
}

bool readInstalledWaterSystem(const LocalSceneEntry& entry, WaterSystemSpec& out, std::string& out_error) {
    std::string manifest;
    if (!readInstalledManifest(entry, manifest, out_error)) return false;
    LocalScenePack pack;
    if (!parseManifestJson(manifest, pack, out_error)) return false;
    if (pack.water_asset_path.empty()) {
        out = WaterSystemSpec{};
        out.ocean_enabled = false;
        return true;
    }
    const fs::path root(entry.directory);
    const fs::path asset = root / fs::path(pack.water_asset_path);
    std::vector<uint8_t> bytes;
    if (!readBoundedFile(asset.string(), 4ull * 1024 * 1024, bytes, out_error)) return false;
    const std::string json(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return parseWaterJson(json, out, out_error);
}

// ===========================================================================
// Local pack writer (Creator "Export Local InRealm Scene" / .inrealm export)
// ===========================================================================

bool writePackFile(const std::string& out_path,
                   const std::string& manifest_json,
                   const std::vector<LocalPackFile>& files,
                   std::string& out_error) {
    out_error.clear();
    if (out_path.empty()) {
        out_error = "output path is empty";
        return false;
    }
    if (manifest_json.empty()) {
        out_error = "manifest JSON is empty";
        return false;
    }
    if (manifest_json.size() > kMaxManifestBytes) {
        out_error = "manifest.json exceeds the 1 MiB limit";
        return false;
    }
    LocalScenePack pack;
    if (!parseManifestJson(manifest_json, pack, out_error)) return false;

    std::unordered_map<std::string, const std::vector<uint8_t>*> by_path;
    for (const auto& f : files) {
        if (!isSafeAssetPath(f.path)) {
            out_error = "unsafe asset path in export: " + f.path;
            return false;
        }
        if (f.path == kManifestName) {
            out_error = "asset list must not contain manifest.json";
            return false;
        }
        if (by_path.find(f.path) != by_path.end()) {
            out_error = "duplicate asset in export: " + f.path;
            return false;
        }
        if (static_cast<uint64_t>(f.data.size()) > kMaxFileBytes) {
            out_error = "asset exceeds the 64 MiB limit: " + f.path;
            return false;
        }
        by_path[f.path] = &f.data;
    }
    if (pack.assets.size() + 1 > kMaxFiles) {
        out_error = "pack contains too many files";
        return false;
    }

    std::vector<std::pair<std::string, const std::vector<uint8_t>*>> ordered;
    ordered.reserve(pack.assets.size());
    uint64_t total_bytes = manifest_json.size();
    for (const auto& a : pack.assets) {
        auto it = by_path.find(a.path);
        if (it == by_path.end()) {
            out_error = "manifest references missing asset: " + a.path;
            return false;
        }
        if (!validateAssetBytes(a.path, *it->second, out_error)) return false;
        total_bytes += it->second->size();
        if (total_bytes > kMaxTotalBytes) {
            out_error = "pack exceeds the 256 MiB total limit";
            return false;
        }
        ordered.emplace_back(a.path, it->second);
    }
    if (by_path.size() != ordered.size()) {
        out_error = "export contains asset files the manifest does not reference";
        return false;
    }

    // DOS timestamp for ZIP headers (local time, cross-platform).
    const std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
#if defined(_WIN32)
    localtime_s(&tm_buf, &now);
#else
    localtime_r(&now, &tm_buf);
#endif
    const uint16_t dos_time = static_cast<uint16_t>(
        ((tm_buf.tm_hour & 0x1F) << 11) | ((tm_buf.tm_min & 0x3F) << 5) | ((tm_buf.tm_sec / 2) & 0x1F));
    const int year = std::max(tm_buf.tm_year + 1900, 1980);
    const uint16_t dos_date = static_cast<uint16_t>(
        (((year - 1980) & 0x7F) << 9) | (((tm_buf.tm_mon + 1) & 0x0F) << 5) | (tm_buf.tm_mday & 0x1F));

    struct OutEntry {
        std::string name;
        const uint8_t* data;
        size_t size;
        uint32_t crc;
        uint32_t local_offset;
    };
    std::vector<OutEntry> entries;
    entries.reserve(ordered.size() + 1);
    std::vector<uint8_t> archive;
    archive.reserve(static_cast<size_t>(total_bytes) + 512 + ordered.size() * 128);

    auto appendBytes = [&archive](const void* p, size_t n) {
        if (n == 0) return;
        const uint8_t* b = static_cast<const uint8_t*>(p);
        archive.insert(archive.end(), b, b + n);
    };
    auto appendLe16 = [&archive](uint16_t v) {
        archive.push_back(static_cast<uint8_t>(v & 0xFF));
        archive.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    };
    auto appendLe32 = [&archive](uint32_t v) {
        archive.push_back(static_cast<uint8_t>(v & 0xFF));
        archive.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        archive.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        archive.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    };

    auto addStoredEntry = [&](const std::string& name, const uint8_t* data, size_t size) -> bool {
        if (name.size() > kMaxStoredNameBytes) {
            out_error = "file name is too long for the pack: " + name;
            return false;
        }
        if (archive.size() > 0xFFFFFFFFull || size > 0xFFFFFFFFull) {
            out_error = "pack is too large for a non-ZIP64 archive";
            return false;
        }
        const uint32_t crc = static_cast<uint32_t>(
            crc32(0L, size > 0 ? reinterpret_cast<const Bytef*>(data) : reinterpret_cast<const Bytef*>(""), static_cast<uInt>(size)));
        OutEntry e;
        e.name = name;
        e.data = data;
        e.size = size;
        e.crc = crc;
        e.local_offset = static_cast<uint32_t>(archive.size());
        entries.push_back(e);

        appendLe32(0x04034b50u);              // local file header signature
        appendLe16(20);                       // version needed to extract (2.0)
        appendLe16(0);                        // general purpose bit flag
        appendLe16(0);                        // compression method: stored
        appendLe16(dos_time);
        appendLe16(dos_date);
        appendLe32(crc);
        appendLe32(static_cast<uint32_t>(size));  // compressed size
        appendLe32(static_cast<uint32_t>(size));  // uncompressed size
        appendLe16(static_cast<uint16_t>(name.size()));
        appendLe16(0);                        // extra field length
        appendBytes(name.data(), name.size());
        appendBytes(data, size);
        return true;
    };

    if (!addStoredEntry(kManifestName, reinterpret_cast<const uint8_t*>(manifest_json.data()), manifest_json.size())) {
        return false;
    }
    for (const auto& kv : ordered) {
        const std::vector<uint8_t>& bytes = *kv.second;
        const uint8_t* ptr = bytes.empty() ? reinterpret_cast<const uint8_t*>("") : bytes.data();
        if (!addStoredEntry(kv.first, ptr, bytes.size())) return false;
    }

    const uint32_t cd_offset = static_cast<uint32_t>(archive.size());
    for (const auto& e : entries) {
        appendLe32(0x02014b50u);              // central directory header signature
        appendLe16(20);                       // version made by
        appendLe16(20);                       // version needed to extract
        appendLe16(0);                        // general purpose bit flag
        appendLe16(0);                        // compression method: stored
        appendLe16(dos_time);
        appendLe16(dos_date);
        appendLe32(e.crc);
        appendLe32(static_cast<uint32_t>(e.size));
        appendLe32(static_cast<uint32_t>(e.size));
        appendLe16(static_cast<uint16_t>(e.name.size()));
        appendLe16(0);                        // extra field length
        appendLe16(0);                        // file comment length
        appendLe16(0);                        // disk number start
        appendLe16(0);                        // internal file attributes
        appendLe32(0);                        // external file attributes
        appendLe32(e.local_offset);
        appendBytes(e.name.data(), e.name.size());
    }
    const uint32_t cd_size = static_cast<uint32_t>(archive.size()) - cd_offset;
    appendLe32(0x06054b50u);                  // end of central directory signature
    appendLe16(0);                            // number of this disk
    appendLe16(0);                            // disk with central directory
    appendLe16(static_cast<uint16_t>(entries.size()));
    appendLe16(static_cast<uint16_t>(entries.size()));
    appendLe32(cd_size);
    appendLe32(cd_offset);
    appendLe16(0);                            // comment length

    const fs::path out(out_path);
    std::error_code ec;
    if (out.has_parent_path()) {
        fs::create_directories(out.parent_path(), ec);
        if (ec) {
            out_error = "cannot create output directory: " + ec.message();
            return false;
        }
    }
    fs::path tmp = out;
    tmp += ".writing";
    fs::remove(tmp, ec);
    ec.clear();
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            out_error = "cannot open output file for writing: " + out_path;
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(archive.data()), static_cast<std::streamsize>(archive.size()));
        ofs.flush();
        if (!ofs.good()) {
            out_error = "failed while writing archive: " + out_path;
            ofs.close();
            fs::remove(tmp, ec);
            return false;
        }
    }
    // Self-check: the produced archive must pass the same validation used at import.
    LocalScenePack check;
    std::string check_err;
    if (!validatePackFile(tmp.string(), check, check_err)) {
        out_error = "written archive failed self-validation: " + check_err;
        fs::remove(tmp, ec);
        return false;
    }
    ec.clear();
    fs::rename(tmp, out, ec);
    if (ec) {
        // Windows rename does not replace an existing destination.
        std::error_code ec2;
        fs::remove(out, ec2);
        ec.clear();
        fs::rename(tmp, out, ec);
        if (ec) {
            out_error = "cannot move archive into place: " + ec.message();
            fs::remove(tmp, ec2);
            return false;
        }
    }
    return true;
}

std::string joinLibraryPath(const std::string& library_root, const std::string& child) {
    if (library_root.empty()) return child;
    return (fs::path(library_root) / fs::path(child)).string();
}

bool isSafeAssetPath(const std::string& path) {
    if (path.empty() || path.size() > kMaxStoredNameBytes) return false;
    if (path[0] == '/') return false;
    for (unsigned char c : path) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-' || c == '/';
        if (!ok) return false;
    }
    if (path.back() == '/') return false;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        const std::string part = slash == std::string::npos
            ? path.substr(start) : path.substr(start, slash - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool parseManifestJson(const std::string& manifest_json, LocalScenePack& out, std::string& out_error) {
    if (manifest_json.empty()) {
        out_error = "manifest is empty";
        return false;
    }
    if (manifest_json.size() > kMaxManifestBytes) {
        out_error = "manifest exceeds size limit";
        return false;
    }
    JsonValue root;
    std::string json_err;
    if (!parseJsonText(manifest_json.data(), manifest_json.size(), root, json_err)) {
        out_error = "manifest.json is not valid JSON: " + json_err;
        return false;
    }
    LocalScenePack parsed;
    std::set<std::string> refs;
    if (!validateManifestValue(root, parsed, refs, out_error)) {
        return false;
    }
    parsed.manifest_json = manifest_json;
    out = std::move(parsed);
    return true;
}

bool validateAssetBytes(const std::string& path, const std::vector<uint8_t>& data, std::string& out_error) {
    const std::string ext = lowerExt(path);
    const bool is_env = startsWith(path, "assets/environment/");
    std::string err;
    if (ext == ".png") {
        if (!validatePngHeader(data, is_env, err)) { out_error = path + ": " + err; return false; }
    } else if (ext == ".jpg" || ext == ".jpeg") {
        if (!validateJpegHeader(data, is_env, err)) { out_error = path + ": " + err; return false; }
    } else if (ext == ".webp") {
        if (!validateWebpHeader(data, err)) { out_error = path + ": " + err; return false; }
    } else if (ext == ".glb") {
        if (!validateGlbBytes(data, err)) { out_error = path + ": " + err; return false; }
    } else if (ext == ".gltf") {
        JsonValue doc;
        std::string json_err;
        if (!parseJsonText(reinterpret_cast<const char*>(data.data()), data.size(), doc, json_err)) {
            out_error = path + ": invalid glTF JSON: " + json_err;
            return false;
        }
        if (!validateGltfDocument(doc, err)) { out_error = path + ": " + err; return false; }
    }
    return true;
}

bool validatePackFile(const std::string& pack_path, LocalScenePack& out, std::string& out_error) {
    std::vector<ZipEntry> entries;
    if (!readZipDirectory(pack_path, entries, out_error)) return false;

    const ZipEntry* manifest_entry = findZipEntry(entries, kManifestName);
    if (!manifest_entry) {
        out_error = "archive is missing manifest.json";
        return false;
    }
    if (manifest_entry->uncomp_size > kMaxManifestBytes) {
        out_error = "manifest exceeds size limit";
        return false;
    }
    std::vector<uint8_t> manifest_bytes;
    if (!extractZipEntry(pack_path, *manifest_entry, manifest_bytes, out_error)) return false;
    LocalScenePack pack;
    if (!parseManifestJson(std::string(reinterpret_cast<const char*>(manifest_bytes.data()), manifest_bytes.size()),
                           pack, out_error)) {
        return false;
    }

    // Exact file set: archive == manifest.json + referenced assets, nothing else.
    std::set<std::string> archive_names;
    for (const auto& e : entries) {
        if (!e.is_dir) archive_names.insert(e.name);
    }
    archive_names.erase(kManifestName);
    std::set<std::string> refs;
    for (const auto& a : pack.assets) refs.insert(a.path);
    for (const auto& ref : refs) {
        if (!archive_names.count(ref)) {
            out_error = "manifest references missing assets: " + ref;
            return false;
        }
    }
    for (const auto& name : archive_names) {
        if (!refs.count(name)) {
            out_error = "archive contains unreferenced files: " + name;
            return false;
        }
    }

    for (auto& asset : pack.assets) {
        const ZipEntry* e = findZipEntry(entries, asset.path);
        if (!e) {
            out_error = "manifest references missing assets: " + asset.path;
            return false;
        }
        std::vector<uint8_t> bytes;
        if (!extractZipEntry(pack_path, *e, bytes, out_error)) return false;
        if (!validateAssetBytes(asset.path, bytes, out_error)) return false;
        if (startsWith(asset.path, "water/") && endsWith(asset.path, ".json")) {
            WaterSystemSpec water_system;
            const std::string water_json(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            if (!parseWaterJson(water_json, water_system, out_error)) {
                out_error = asset.path + ": " + out_error;
                return false;
            }
        }
        asset.size = bytes.size();
        pack.total_asset_bytes += asset.size;
    }
    out = std::move(pack);
    return true;
}

bool installPack(const std::string& pack_path,
                 const std::string& library_root,
                 LocalSceneEntry& out_entry,
                 bool* out_replaced,
                 std::string& out_error) {
    if (out_replaced) *out_replaced = false;
    if (library_root.empty()) {
        out_error = "local scene library directory is not configured";
        return false;
    }
    std::error_code ec;
    fs::create_directories(fs::path(library_root), ec);
    if (ec) {
        out_error = "cannot create local scene library: " + library_root + " (" + ec.message() + ")";
        return false;
    }

    std::vector<ZipEntry> entries;
    if (!readZipDirectory(pack_path, entries, out_error)) return false;
    const ZipEntry* manifest_entry = findZipEntry(entries, kManifestName);
    if (!manifest_entry) {
        out_error = "archive is missing manifest.json";
        return false;
    }
    if (manifest_entry->uncomp_size > kMaxManifestBytes) {
        out_error = "manifest exceeds size limit";
        return false;
    }
    std::vector<uint8_t> manifest_bytes;
    if (!extractZipEntry(pack_path, *manifest_entry, manifest_bytes, out_error)) return false;
    const std::string manifest_json(reinterpret_cast<const char*>(manifest_bytes.data()), manifest_bytes.size());
    LocalScenePack pack;
    if (!parseManifestJson(manifest_json, pack, out_error)) return false;

    std::set<std::string> refs;
    for (const auto& a : pack.assets) refs.insert(a.path);
    std::set<std::string> archive_names;
    for (const auto& e : entries) {
        if (!e.is_dir) archive_names.insert(e.name);
    }
    archive_names.erase(kManifestName);
    for (const auto& ref : refs) {
        if (!archive_names.count(ref)) {
            out_error = "manifest references missing assets: " + ref;
            return false;
        }
    }
    for (const auto& name : archive_names) {
        if (!refs.count(name)) {
            out_error = "archive contains unreferenced files: " + name;
            return false;
        }
    }

    const fs::path root(library_root);
    const fs::path final_dir = root / pack.scene_id;
    const std::string staging_name = ".staging-" + pack.scene_id + "-" +
        std::to_string(static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path staging_dir = root / staging_name;
    fs::create_directories(staging_dir, ec);
    if (ec) {
        out_error = "cannot create staging directory for local scene: " + ec.message();
        return false;
    }
    auto cleanup_staging = [&staging_dir]() {
        std::error_code rm_ec;
        fs::remove_all(staging_dir, rm_ec);
    };

    // Validate every asset before writing any of it.
    auto fail = [&](const std::string& message) {
        cleanup_staging();
        out_error = message;
        return false;
    };

    if (!writeBytesToFile(staging_dir / kManifestName, manifest_bytes, out_error)) {
        cleanup_staging();
        return false;
    }
    uint64_t total_bytes = 0;
    std::vector<LocalSceneAsset> assets;
    for (auto& asset : pack.assets) {
        const ZipEntry* e = findZipEntry(entries, asset.path);
        if (!e) return fail("manifest references missing assets: " + asset.path);
        std::vector<uint8_t> bytes;
        if (!extractZipEntry(pack_path, *e, bytes, out_error)) return fail(out_error);
        if (!validateAssetBytes(asset.path, bytes, out_error)) return fail(out_error);
        if (!writeBytesToFile(staging_dir / fs::path(asset.path), bytes, out_error)) return fail(out_error);
        asset.size = bytes.size();
        total_bytes += asset.size;
        assets.push_back(asset);
    }

    // Swap staging into place; keep the previous install intact on failure.
    bool replaced = false;
    fs::path backup_dir;
    if (fs::exists(final_dir, ec)) {
        replaced = true;
        const std::string backup_name = ".old-" + pack.scene_id + "-" +
            std::to_string(static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
        backup_dir = root / backup_name;
        fs::rename(final_dir, backup_dir, ec);
        if (ec) {
            return fail("cannot replace previous local scene: " + ec.message());
        }
    }
    fs::rename(staging_dir, final_dir, ec);
    if (ec) {
        if (replaced) {
            std::error_code rb_ec;
            fs::rename(backup_dir, final_dir, rb_ec);
        }
        return fail("cannot install local scene: " + ec.message());
    }
    if (replaced) {
        std::error_code rm_ec;
        fs::remove_all(backup_dir, rm_ec);
    }

    out_entry = LocalSceneEntry{};
    out_entry.scene_id = pack.scene_id;
    out_entry.title = pack.title;
    out_entry.description = pack.description;
    out_entry.directory = final_dir.string();
    out_entry.imported_unix_time = static_cast<int64_t>(std::time(nullptr));
    out_entry.total_asset_bytes = total_bytes;
    out_entry.asset_count = static_cast<uint32_t>(assets.size());
    out_entry.assets = std::move(assets);
    if (out_replaced) *out_replaced = replaced;
    return true;
}

bool listInstalledScenes(const std::string& library_root, std::vector<LocalSceneEntry>& out_entries) {
    out_entries.clear();
    if (library_root.empty()) return true;
    std::error_code ec;
    fs::directory_iterator it(fs::path(library_root), ec);
    if (ec) return true; // missing library = empty list
    for (const auto& de : it) {
        std::error_code entry_ec;
        if (!de.is_directory(entry_ec) || entry_ec) continue;
        const std::string name = de.path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        LocalSceneEntry entry;
        if (!buildEntryFromInstalledDir(de.path().string(), entry)) continue;
        if (entry.scene_id != name) continue; // directory must be named after the scene
        out_entries.push_back(std::move(entry));
    }
    std::sort(out_entries.begin(), out_entries.end(),
              [](const LocalSceneEntry& a, const LocalSceneEntry& b) { return a.scene_id < b.scene_id; });
    return true;
}

bool findInstalledScene(const std::string& library_root, const std::string& scene_id, LocalSceneEntry& out_entry) {
    if (library_root.empty() || !isValidSceneId(scene_id)) return false;
    const fs::path dir = fs::path(library_root) / scene_id;
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || ec) return false;
    if (!buildEntryFromInstalledDir(dir.string(), out_entry)) return false;
    return out_entry.scene_id == scene_id;
}

bool removeInstalledScene(const std::string& library_root, const std::string& scene_id, std::string& out_error) {
    if (library_root.empty() || !isValidSceneId(scene_id)) {
        out_error = "invalid scene id";
        return false;
    }
    const fs::path dir = fs::path(library_root) / scene_id;
    std::error_code ec;
    if (!fs::exists(dir, ec) || ec) {
        out_error = "local scene is not installed: " + scene_id;
        return false;
    }
    fs::remove_all(dir, ec);
    if (ec) {
        out_error = "cannot remove local scene: " + ec.message();
        return false;
    }
    return true;
}

bool readInstalledManifest(const LocalSceneEntry& entry, std::string& out_manifest_json, std::string& out_error) {
    uint64_t size = 0;
    if (!readInstalledManifestFile(entry.directory, out_manifest_json, size, out_error)) return false;
    return true;
}

} // namespace hybridworld::inrealm::local_pack