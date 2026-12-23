#pragma once

/**
 * @file GocatorParameterTree.h
 * @brief Flattens one GoPxL resource schema/data pair into typed parameter leaves.
 *
 * The conversion follows the former adapter exactly: nested objects become groups, read-only
 * is inherited, enum entries keep their raw GoPxL values for writes, and integer/float
 * decoding tolerates the numeric strings some firmware returns. Leaf types are the Plugin
 * SDK's own parameter types; only the flattened leaf shape is local to this module.
 */

#include <Playground/DevicePlugin.h>

#include <GoPxLSdk/GoJson.h>

#include <optional>
#include <string>
#include <vector>

namespace gocator
{

struct ParameterLeaf {
    /** JSON pointer inside the resource, for example "/parameters/exposureSettings/singleExposure". */
    std::string path;
    std::string displayName;
    std::string description;
    std::string unit;
    /** Labels of the nested schema objects above this leaf, outermost first. */
    std::vector<std::string> group;
    playground::ParameterLevel level = playground::ParameterLevel::Basic;
    playground::ParameterType type = playground::ParameterType::Text;
    bool readOnly = false;
    std::optional<playground::ParameterValue> minimum;
    std::optional<playground::ParameterValue> maximum;
    std::optional<playground::ParameterValue> step;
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
std::optional<playground::ParameterValue> leafValue(const ParameterLeaf& leaf, const GoPxLSdk::GoJson& data);

/** Encodes @p value as the JSON GoPxL accepts at the leaf path; empty when it cannot be encoded. */
std::string encodeLeafWrite(const ParameterLeaf& leaf, const playground::ParameterValue& value);

} // namespace gocator
