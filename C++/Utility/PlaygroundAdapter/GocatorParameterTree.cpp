#include "GocatorParameterTree.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>

namespace gocator
{
namespace
{

using GoPxLSdk::GoJson;

[[nodiscard]] GoJson member(const GoJson& object, const std::string& key)
{
    try {
        return object.At("/" + key);
    } catch (...) {
        return GoJson();
    }
}

[[nodiscard]] std::string stringMember(const GoJson& object, const std::string& key)
{
    try {
        const GoJson value = object.At("/" + key);
        return value.IsString() ? value.Get<std::string>() : std::string{};
    } catch (...) {
        return {};
    }
}

[[nodiscard]] bool boolMember(const GoJson& object, const std::string& key)
{
    try {
        const GoJson value = object.At("/" + key);
        return value.IsBoolean() && value.Get<bool>();
    } catch (...) {
        return false;
    }
}

/** JSON text of a number. The locale of the process must not turn its point into a comma. */
[[nodiscard]] std::string formatNumber(const double number)
{
    std::array<char, 64> buffer{};
    const auto written = std::to_chars(buffer.data(), buffer.data() + buffer.size(), number,
                                       std::chars_format::general, 17);
    return written.ec == std::errc{} ? std::string(buffer.data(), written.ptr) : std::string();
}

[[nodiscard]] std::optional<std::int64_t> integerNumber(const GoJson& value)
{
    if (!value.IsNumber()) return std::nullopt;
    if (value.IsInteger()) {
        try {
            const std::int64_t number = value.Get<std::int64_t>();
            // Get<int64_t> silently wraps unsigned values above INT64_MAX; the round-trip
            // through the canonical text form tells those apart from in-range values.
            if (value.ToString() == std::to_string(number)) return number;
        } catch (...) {
        }
    }
    const double number = value.Get<double>();
    constexpr double limit = 0x1p63;
    if (!(number >= -limit && number < limit)) return std::nullopt;
    return static_cast<std::int64_t>(std::trunc(number));
}

[[nodiscard]] std::optional<std::int64_t> integerBound(const GoJson& schema, const char* name,
                                                       std::string& observationError)
{
    const GoJson value = member(schema, name);
    const auto bound = integerNumber(value);
    // A present number that cannot be represented must not silently remove a write constraint.
    if (!bound && value.IsNumber() && observationError.empty())
        observationError = std::string("Integer schema constraint ") + name + " is outside the signed 64-bit range.";
    return bound;
}

[[nodiscard]] std::optional<double> numberBound(const GoJson& schema, const char* name)
{
    const GoJson value = member(schema, name);
    if (!value.IsNumber()) return std::nullopt;
    const double number = value.Get<double>();
    if (!std::isfinite(number)) return std::nullopt;
    return number;
}

[[nodiscard]] std::optional<std::int64_t> integerValue(const GoJson& value)
{
    if (value.IsNumber()) return integerNumber(value);
    if (!value.IsString()) return std::nullopt;
    try {
        const std::string text = value.Get<std::string>();
        std::size_t consumed = 0;
        const long long number = std::stoll(text, &consumed);
        if (consumed != text.size()) return std::nullopt;
        return static_cast<std::int64_t>(number);
    } catch (...) {
        return std::nullopt;
    }
}

[[nodiscard]] std::optional<double> floatValue(const GoJson& value)
{
    if (value.IsNumber()) {
        const double number = value.Get<double>();
        if (std::isfinite(number)) return number;
        return std::nullopt;
    }
    if (!value.IsString()) return std::nullopt;
    try {
        std::istringstream text(value.Get<std::string>());
        text.imbue(std::locale::classic());
        double number = 0.0;
        if (!(text >> number) || text.peek() != std::istringstream::traits_type::eof() || !std::isfinite(number))
            return std::nullopt;
        return number;
    } catch (...) {
        return std::nullopt;
    }
}

[[nodiscard]] std::string encodedValue(const GoJson& value)
{
    return value.ToString();
}

[[nodiscard]] std::string displayNameOf(const GoJson& schema, const std::string& key)
{
    std::string label = stringMember(schema, "label");
    if (!label.empty()) return label;
    label = stringMember(schema, "title");
    if (!label.empty()) return label;
    return key;
}

[[nodiscard]] playground::ParameterLevel levelOf(const GoJson& schema)
{
    std::string value = stringMember(schema, "visibility");
    if (value.empty()) value = stringMember(schema, "level");
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (value == "advanced") return playground::ParameterLevel::Advanced;
    if (value == "expert") return playground::ParameterLevel::Expert;
    if (value == "hidden") return playground::ParameterLevel::Hidden;
    return playground::ParameterLevel::Basic;
}

[[nodiscard]] std::string unitOf(const GoJson& schema)
{
    std::string unit = stringMember(schema, "unit");
    if (unit.empty()) unit = stringMember(schema, "units");
    return unit;
}

void appendCategory(std::vector<std::string>* path, const std::string& label)
{
    // Same bounds the host applies to category paths, so the tree never grows unbounded.
    if (!path || path->size() >= 8U) return;
    if (label.empty() || label.size() > 128U || label.find('\0') != std::string::npos) return;
    path->push_back(label);
}

[[nodiscard]] std::string escapedToken(const std::string& key)
{
    std::string escaped;
    escaped.reserve(key.size());
    for (const char c : key) {
        if (c == '~') escaped += "~0";
        else if (c == '/') escaped += "~1";
        else escaped += c;
    }
    return escaped;
}

std::optional<playground::ParameterValue> decodeValue(const playground::ParameterType type, const GoJson& raw,
                                              const ParameterLeaf* leafForChoice)
{
    switch (type) {
    case playground::ParameterType::Choice: {
        if (leafForChoice == nullptr || raw.IsNull()) return std::nullopt;
        const std::string encoded = encodedValue(raw);
        for (std::size_t index = 0; index < leafForChoice->choiceValues.size(); ++index)
            if (leafForChoice->choiceValues[index] == encoded) return leafForChoice->choices[index];
        return std::nullopt;
    }
    case playground::ParameterType::Boolean:
        if (raw.IsBoolean()) return raw.Get<bool>();
        return std::nullopt;
    case playground::ParameterType::Integer:
        return integerValue(raw);
    case playground::ParameterType::Real:
        return floatValue(raw);
    case playground::ParameterType::Text:
        if (raw.IsString()) return raw.Get<std::string>();
        if (raw.IsNumber()) return encodedValue(raw);
        return std::nullopt;
    }
    return std::nullopt;
}

void addLeaf(std::vector<ParameterLeaf>* leaves, const std::string& path, const std::string& key,
             const GoJson& schema, const GoJson& rawValue, const bool inheritedReadOnly,
             const std::vector<std::string>& group)
{
    if (!leaves) return;

    ParameterLeaf leaf;
    leaf.path = path;
    leaf.displayName = displayNameOf(schema, key);
    leaf.description = stringMember(schema, "description");
    leaf.unit = unitOf(schema);
    leaf.group = group;
    leaf.level = levelOf(schema);
    leaf.readOnly = inheritedReadOnly || boolMember(schema, "readOnly");

    const std::string type = stringMember(schema, "type");
    const GoJson enumValues = member(schema, "enum");
    const GoJson enumTexts = member(schema, "enumText");

    if (enumValues.IsArray() && enumValues.Size() != 0U) {
        leaf.type = playground::ParameterType::Choice;
        for (std::size_t index = 0; index < enumValues.Size(); ++index) {
            const GoJson raw = enumValues.At(static_cast<int>(index));
            if (!raw.IsString() && !raw.IsNumber() && !raw.IsBoolean()) continue;
            std::string entry;
            try {
                const GoJson text = index < enumTexts.Size() ? enumTexts.At(static_cast<int>(index)) : GoJson();
                if (text.IsString()) entry = text.Get<std::string>();
                else if (text.IsNumber()) entry = formatNumber(text.Get<double>());
            } catch (...) {
            }
            if (entry.empty()) {
                if (raw.IsString()) entry = raw.Get<std::string>();
                else if (raw.IsBoolean()) entry = raw.Get<bool>() ? "true" : "false";
                else if (raw.IsInteger()) {
                    try { entry = std::to_string(raw.Get<std::int64_t>()); }
                    catch (...) { entry = formatNumber(raw.Get<double>()); }
                } else entry = formatNumber(raw.Get<double>());
            }
            if (std::find(leaf.choices.begin(), leaf.choices.end(), entry) != leaf.choices.end()) continue;
            leaf.choices.push_back(entry);
            leaf.choiceValues.push_back(encodedValue(raw));
        }
        // An enum whose entries were all unusable becomes a plain text leaf can't be written
        // meaningfully; keep it a Choice with no entries, matching the old projection.
    } else if (type == "boolean") {
        leaf.type = playground::ParameterType::Boolean;
    } else if (type == "integer") {
        leaf.type = playground::ParameterType::Integer;
        if (const auto minimum = integerBound(schema, "minimum", leaf.observationError)) leaf.minimum = *minimum;
        if (const auto maximum = integerBound(schema, "maximum", leaf.observationError)) leaf.maximum = *maximum;
        if (const auto step = integerBound(schema, "multipleOf", leaf.observationError)) leaf.step = *step;
    } else if (type == "number" || type == "float") {
        leaf.type = playground::ParameterType::Real;
        if (const auto minimum = numberBound(schema, "minimum")) leaf.minimum = *minimum;
        if (const auto maximum = numberBound(schema, "maximum")) leaf.maximum = *maximum;
        if (const auto step = numberBound(schema, "multipleOf")) leaf.step = *step;
    } else {
        leaf.type = playground::ParameterType::Text;
    }
    (void)rawValue;
    leaves->push_back(std::move(leaf));
}

void flattenProperties(std::vector<ParameterLeaf>* leaves, const GoJson& properties,
                       const GoJson& values, const std::string& basePath, const bool inheritedReadOnly,
                       const std::vector<std::string>& group)
{
    if (!properties.IsObject()) return;
    GoJson propertyCopy = properties; // copy so Begin() yields a mutable iterator
    for (auto it = propertyCopy.Begin(); it != propertyCopy.End(); it++) {
        const std::string key = it.Key();
        const GoJson schema = it.Value();
        if (!schema.IsObject()) continue;
        const GoJson value = values.IsObject() ? member(values, key) : GoJson();
        const std::string path = basePath + "/" + escapedToken(key);
        const bool readOnly = inheritedReadOnly || boolMember(schema, "readOnly");
        const GoJson subProperties = member(schema, "properties");
        if (stringMember(schema, "type") == "object" && subProperties.IsObject() && subProperties.Size() != 0U) {
            std::vector<std::string> childGroup = group;
            appendCategory(&childGroup, displayNameOf(schema, key));
            flattenProperties(leaves, subProperties, value, path, readOnly, childGroup);
            continue;
        }
        if (stringMember(schema, "type") == "object") continue;
        addLeaf(leaves, path, key, schema, value, readOnly, group);
    }
}

[[nodiscard]] std::string jsonEscape(const std::string& text)
{
    std::string escaped = "\"";
    for (const unsigned char c : text) {
        switch (c) {
        case '"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (c < 0x20U) {
                char buffer[8]{};
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                escaped += buffer;
            } else {
                escaped += static_cast<char>(c);
            }
        }
    }
    escaped += '"';
    return escaped;
}

} // namespace

std::vector<ParameterLeaf> flattenResource(const GoJson& schema, const GoJson& data)
{
    std::vector<ParameterLeaf> leaves;
    const GoJson properties = member(schema, "properties");
    const bool resourceReadOnly = boolMember(schema, "readOnly");
    const GoJson parameterSchema = member(properties, "parameters");
    if (parameterSchema.IsObject() && parameterSchema.Size() != 0U) {
        const bool inheritedReadOnly = resourceReadOnly || boolMember(parameterSchema, "readOnly");
        flattenProperties(&leaves, member(parameterSchema, "properties"), member(data, "parameters"),
                          "/parameters", inheritedReadOnly, {});
        try {
            GoJson propertyCopy = properties;
            for (auto it = propertyCopy.Begin(); it != propertyCopy.End(); it++) {
                const std::string key = it.Key();
                if (key == "parameters") continue;
                GoJson single;
                single.Set("/" + escapedToken(key), it.Value());
                flattenProperties(&leaves, single, data, "", resourceReadOnly, {});
            }
        } catch (...) {
        }
        return leaves;
    }

    // Firmware variants without a parameters envelope expose writable values at the root.
    flattenProperties(&leaves, properties, data, "", resourceReadOnly, {});
    return leaves;
}

std::optional<playground::ParameterValue> leafValue(const ParameterLeaf& leaf, const GoJson& data)
{
    GoJson raw;
    try {
        raw = data.At(leaf.path);
    } catch (...) {
        return std::nullopt;
    }
    return decodeValue(leaf.type, raw, &leaf);
}

std::string encodeLeafWrite(const ParameterLeaf& leaf, const playground::ParameterValue& value)
{
    switch (leaf.type) {
    case playground::ParameterType::Choice: {
        const auto* entry = std::get_if<std::string>(&value);
        if (!entry) return {};
        for (std::size_t index = 0; index < leaf.choices.size(); ++index) {
            if (leaf.choices[index] != *entry) continue;
            if (index >= leaf.choiceValues.size()) return {};
            return leaf.choiceValues[index];
        }
        return {};
    }
    case playground::ParameterType::Integer: {
        const auto* number = std::get_if<std::int64_t>(&value);
        return number ? std::to_string(*number) : std::string{};
    }
    case playground::ParameterType::Real: {
        const auto* number = std::get_if<double>(&value);
        if (!number || !std::isfinite(*number)) return {};
        return formatNumber(*number);
    }
    case playground::ParameterType::Boolean: {
        const auto* flag = std::get_if<bool>(&value);
        return flag ? (*flag ? "true" : "false") : std::string{};
    }
    case playground::ParameterType::Text: {
        const auto* text = std::get_if<std::string>(&value);
        return text ? jsonEscape(*text) : std::string{};
    }
    }
    return {};
}

} // namespace gocator
