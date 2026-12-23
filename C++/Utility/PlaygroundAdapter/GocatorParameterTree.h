#pragma once

/**
 * @file GocatorParameterTree.h
 * @brief Flattens one GoPxL resource schema/data pair into typed parameter leaves.
 *
 * The conversion follows the former adapter exactly: nested objects become groups, read-only
 * is inherited, enum entries keep their raw GoPxL values for writes, and integer/float
 * decoding tolerates the numeric strings some firmware returns. This file uses only the
 * vendor JSON type, so it is testable without a sensor or the Playground SDK.
 */

#include <GoPxLSdk/GoJson.h>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace gocator
{

enum class ParameterLeafType { Integer, Real, Boolean, Text, Choice };
enum class ParameterLeafLevel { Basic, Advanced, Expert, Hidden };

using ParameterLeafValue = std::variant<std::int64_t, double, bool, std::string>;

struct ParameterLeaf {
    /** JSON pointer inside the resource, for example "/parameters/exposureSettings/singleExposure". */
    std::string path;
    std::string displayName;
    std::string description;
    std::string unit;
    /** Labels of the nested schema objects above this leaf, outermost first. */
    std::vector<std::string> group;
    ParameterLeafLevel level = ParameterLeafLevel::Basic;
    ParameterLeafType type = ParameterLeafType::Text;
    bool readOnly = false;
    std::optional<ParameterLeafValue> minimum;
    std::optional<ParameterLeafValue> maximum;
    std::optional<ParameterLeafValue> step;
    /** Display entries for a Choice leaf, parallel to @ref choiceValues. */
    std::vector<std::string> choices;
    /** JSON-encoded raw GoPxL value per choice entry, used to encode a write. */
    std::vector<std::string> choiceValues;
    /** Set when an integer schema bound cannot be represented; the bound is then absent. */
    std::string observationError;
};

/** Flattens @p schema (as returned for the Scanner or Sensor resource) against @p data. */
std::vector<ParameterLeaf> flattenResource(const GoPxLSdk::GoJson& schema, const GoPxLSdk::GoJson& data);

/** The current value of @p leaf in resource @p data, decoded per leaf type; nullopt when absent. */
std::optional<ParameterLeafValue> leafValue(const ParameterLeaf& leaf, const GoPxLSdk::GoJson& data);

/** Encodes @p value as the JSON GoPxL accepts at the leaf path; empty when it cannot be encoded. */
std::string encodeLeafWrite(const ParameterLeaf& leaf, const ParameterLeafValue& value);

} // namespace gocator
