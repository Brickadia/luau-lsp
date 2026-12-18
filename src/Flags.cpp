#include "Flags.hpp"

#include "Luau/Common.h"

#include <iostream>

#ifdef LSP_BUILD_WITH_SENTRY
// sentry.h pulls in <windows.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#endif
#define SENTRY_BUILD_STATIC 1
#include <sentry.h>
#endif

LUAU_FASTFLAG(LuauSolverV2)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(LuauIntegerLibrary)
LUAU_FASTFLAG(LuauIntegerFastcalls)
LUAU_FASTFLAG(LuauIntegerBufferFastcalls)
LUAU_FASTFLAG(DebugLuauAliasOrigins)
LUAU_FASTINT(LuauTarjanChildLimit)
LUAU_FASTINT(LuauNormalizerInitialFuel)
LUAU_FASTINT(LuauTableTypeMaximumStringifierLength)
LUAU_FASTINT(DebugLuauTypeFunctionRuntimeHeapLimit)
LUAU_FASTINT(LuauStackGuardThreshold)
LUAU_FASTINT(LuauRecursionLimit)
LUAU_FASTINT(LuauSolverRecursionLimit)
LUAU_FASTINT(LuauTypeInferRecursionLimit)
LUAU_DYNAMIC_FASTINT(LuauSubtypingRecursionLimit)
LUAU_FASTINT(LuauSolverConstraintLimit)

void registerFastFlags(std::unordered_map<std::string, std::string>& fastFlags, ErrorCallback onError, ErrorCallback onWarning)
{
    for (auto it = fastFlags.begin(); it != fastFlags.end();)
    {
        if (it->first.rfind("Debug", 0) == 0 && it->first != "DebugLuauTimeTracing")
        {
            onWarning(std::string("Ignoring debug FFlag: ") + it->first);
            it = fastFlags.erase(it);
        }
        else
        {
            ++it;
        }
    }
    for (Luau::FValue<bool>* flag = Luau::FValue<bool>::list; flag; flag = flag->next)
    {
        if (fastFlags.find(flag->name) != fastFlags.end())
        {
            std::string valueStr = fastFlags.at(flag->name);

            if (valueStr == "true" || valueStr == "True")
                flag->value = true;
            else if (valueStr == "false" || valueStr == "False")
                flag->value = false;
            else
            {
                onError(std::string("Bad flag option, expected a boolean 'True' or 'False' for flag ") + flag->name);
            }

            fastFlags.erase(flag->name);
        }
    }

    for (Luau::FValue<int>* flag = Luau::FValue<int>::list; flag; flag = flag->next)
    {
        if (fastFlags.find(flag->name) != fastFlags.end())
        {
            std::string valueStr = fastFlags.at(flag->name);

            int value = 0;
            try
            {
                value = std::stoi(valueStr);
            }
            catch (...)
            {
                onError(std::string("Bad flag option, expected an int for flag ") + flag->name);
            }

            flag->value = value;
            fastFlags.erase(flag->name);
        }
    }

    for (auto& [key, _] : fastFlags)
    {
        onWarning(std::string("Unknown FFlag: ") + key);
    }

#ifdef LSP_BUILD_WITH_SENTRY
    sentry_set_tag("luau.new_solver_enabled", FFlag::LuauSolverV2 ? "true" : "false");
#endif
}

void registerFastFlagsCLI(std::unordered_map<std::string, std::string>& fastFlags)
{
    registerFastFlags(
        fastFlags,
        [](const std::string& message)
        {
            std::cerr << message << '\n';
            std::exit(1);
        },
        [](const std::string& message)
        {
            std::cerr << message << '\n';
        });
}

void applyRequiredFlags()
{
    // Match Brickadia's LuauEnableLatestFeatures() + SolverMode::New flag set.
    FFlag::LuauSolverV2.value = true;
    FFlag::LuauIntegerType2.value = true;
    FFlag::LuauIntegerLibrary.value = true;
    FFlag::LuauIntegerFastcalls.value = true;
    FFlag::LuauIntegerBufferFastcalls.value = true;

    // Keeps the names of non-table aliases (AssetId<Thing>). Must be set before any definition file is checked.
    FFlag::DebugLuauAliasOrigins.value = true;

    // Manually enforce a LuauTarjanChildLimit increase
    // TODO: re-evaluate the necessity of this change
    if (FInt::LuauTarjanChildLimit > 0 && FInt::LuauTarjanChildLimit < 15000)
        FInt::LuauTarjanChildLimit.value = 15000;
    // Runtime content registries intersect one overload per custom definition; default 3000 fuel trips at ~8 overloads.
    if (FInt::LuauNormalizerInitialFuel <= 0 || FInt::LuauNormalizerInitialFuel < 50000)
        FInt::LuauNormalizerInitialFuel.value = 50000;
    else if (FInt::LuauNormalizerInitialFuel > 200000)
        FInt::LuauNormalizerInitialFuel.value = 200000;

    // Bound user-defined type function VM heap and prevent untrusted FInt overrides from disabling safety limits.
    constexpr int kDefaultTypeFunctionHeapLimit = 32 * 1024 * 1024;
    if (FInt::DebugLuauTypeFunctionRuntimeHeapLimit <= 0 || FInt::DebugLuauTypeFunctionRuntimeHeapLimit > 64 * 1024 * 1024)
        FInt::DebugLuauTypeFunctionRuntimeHeapLimit.value = kDefaultTypeFunctionHeapLimit;
    if (FInt::LuauStackGuardThreshold <= 0)
        FInt::LuauStackGuardThreshold.value = 1024;
    if (FInt::LuauRecursionLimit <= 0 || FInt::LuauRecursionLimit > 2000)
        FInt::LuauRecursionLimit.value = 1000;
    if (FInt::LuauSolverRecursionLimit <= 0 || FInt::LuauSolverRecursionLimit > 2000)
        FInt::LuauSolverRecursionLimit.value = 500;
    if (FInt::LuauTypeInferRecursionLimit <= 0 || FInt::LuauTypeInferRecursionLimit > 1000)
        FInt::LuauTypeInferRecursionLimit.value = 165;
    if (DFInt::LuauSubtypingRecursionLimit <= 0 || DFInt::LuauSubtypingRecursionLimit > 1000)
        DFInt::LuauSubtypingRecursionLimit.value = 100;
    if (FInt::LuauSolverConstraintLimit <= 0 || FInt::LuauSolverConstraintLimit > 10000)
        FInt::LuauSolverConstraintLimit.value = 1000;
    // This flag value is enforced due to Studio, but modern editors can handle this easily. Let's remove the restriction by setting it to zero.
    // NOTE: 40 is the current value on Studio. We check against that so that we don't inadvertently change people's overrides
    if (FInt::LuauTableTypeMaximumStringifierLength == 40)
        FInt::LuauTableTypeMaximumStringifierLength.value = 0;
}
