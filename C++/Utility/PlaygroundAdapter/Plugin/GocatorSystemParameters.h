#pragma once

namespace gocator_system
{

/// Names of the parameters declared in the "System" scope. Declaration and the
/// announcement on a System resource change share these names, so a declared
/// System parameter cannot be left unannounced.
struct ParameterNames
{
    const char* runningState;
    const char* quickEditEnabled;
};

inline constexpr ParameterNames kParameterNames{"runningState", "quickEditEnabled"};

} // namespace gocator_system
