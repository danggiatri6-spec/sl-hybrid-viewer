/**
 * @file llinrealmstate.cpp
 * @brief Lifecycle transitions for the optional InRealm Viewer feature.
 */

#include "llinrealmstate.h"

bool LLInRealmState::beginConnect()
{
    if (mState != EInRealmState::DISABLED)
    {
        return false;
    }

    mFailureReason.clear();
    mState = EInRealmState::CONNECTING;
    return true;
}

bool LLInRealmState::connectionSucceeded()
{
    if (mState != EInRealmState::CONNECTING)
    {
        return false;
    }

    mFailureReason.clear();
    mState = EInRealmState::ACTIVE;
    return true;
}

bool LLInRealmState::connectionFailed(const std::string& reason)
{
    if (mState != EInRealmState::CONNECTING)
    {
        return false;
    }

    mFailureReason = reason;
    mState = EInRealmState::FAILED;
    return true;
}

bool LLInRealmState::beginExit()
{
    if (mState != EInRealmState::ACTIVE &&
        mState != EInRealmState::CONNECTING)
    {
        return false;
    }

    mState = EInRealmState::EXITING;
    return true;
}

bool LLInRealmState::finishExit()
{
    if (mState != EInRealmState::EXITING)
    {
        return false;
    }

    mFailureReason.clear();
    mState = EInRealmState::DISABLED;
    return true;
}

bool LLInRealmState::resetFailure()
{
    if (mState != EInRealmState::FAILED)
    {
        return false;
    }

    mFailureReason.clear();
    mState = EInRealmState::DISABLED;
    return true;
}
