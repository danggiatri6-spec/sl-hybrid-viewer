/**
 * @file llinrealmstate.h
 * @brief Isolated lifecycle state for the optional InRealm Viewer feature.
 *
 * This class deliberately has no dependency on LLAgent, LLViewerInput,
 * LLViewerCamera, simulator objects, or avatar coordinates.
 */

#ifndef LL_LLINREALMSTATE_H
#define LL_LLINREALMSTATE_H

#include <string>

enum class EInRealmState
{
    DISABLED,
    CONNECTING,
    ACTIVE,
    EXITING,
    FAILED
};

/**
 * Small, deterministic state machine for the InRealm client feature.
 *
 * The owner (to be added after the clean Viewer baseline is validated) is
 * responsible for networking, scene resources, and UI notifications.
 * This class only validates lifecycle transitions and stores an error string.
 */
class LLInRealmState
{
public:
    LLInRealmState() = default;

    EInRealmState getState() const { return mState; }
    bool isEnabled() const { return mState == EInRealmState::ACTIVE; }
    bool isBusy() const
    {
        return mState == EInRealmState::CONNECTING ||
               mState == EInRealmState::EXITING;
    }

    const std::string& getFailureReason() const { return mFailureReason; }

    // DISABLED -> CONNECTING
    bool beginConnect();

    // CONNECTING -> ACTIVE
    bool connectionSucceeded();

    // CONNECTING -> FAILED
    bool connectionFailed(const std::string& reason);

    // ACTIVE or CONNECTING -> EXITING
    bool beginExit();

    // EXITING -> DISABLED
    bool finishExit();

    // FAILED -> DISABLED, allowing a later explicit retry.
    bool resetFailure();

private:
    EInRealmState mState{ EInRealmState::DISABLED };
    std::string mFailureReason;
};

#endif // LL_LLINREALMSTATE_H
