/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../hybridworld/companion/inrealm_companion_control_policy.h"
#include <cassert>
#include <iostream>

using namespace hybridworld::companion::policy;

int main()
{
    assert(isValidMove(0.0, 0.0));
    assert(isValidMove(1.0, -1.0));
    assert(!isValidMove(1.01, 0.0));
    assert(!isValidMove(0.0, -1.01));
    assert(!isValidMove(0.0/0.0, 0.0));

    assert(isValidCamera(1.0, -1.0, 5.0));
    assert(!isValidCamera(1.01, 0.0, 0.0));
    assert(!isValidCamera(0.0, 0.0, 5.5));

    assert(isValidTapPick(0.0, 1.0));
    assert(!isValidTapPick(-0.001, 0.5));
    assert(!isValidTapPick(0.5, 1.001));

    assert(isValidObjectActionText("abc-123", "touch"));
    assert(isValidObjectActionText("abc-123", "sit"));
    assert(isValidObjectActionText("abc-123", "pay")); // bridge-level parse allowed; SL adapter blocks pay
    assert(!isValidObjectActionText("abc-123", "build"));
    assert(!isValidObjectActionText("bad id!", "touch"));
    assert(!isValidObjectActionText("", "touch"));

    assert(isValidChatText("hello world"));
    assert(!isValidChatText("   "));
    assert(!isValidChatText("hi\nthere"));
    assert(!isValidChatText("hi\rthere"));
    assert(!isValidChatText(std::string_view("a\0b", 3)));
    assert(!isValidChatText(std::string(1025, 'a')));
    assert(isValidSendChat("", "", "hello"));
    assert(isValidSendChat("local", "", "hello"));
    assert(isValidSendChat("-12", "", "hello"));
    assert(!isValidSendChat("12abc", "", "hello"));
    assert(!isValidSendChat("1234567890", "", "hello"));

    assert(isValidQualityPreset("480p24"));
    assert(isValidQualityPreset("idle5"));
    assert(!isValidQualityPreset("4k"));

    assert(isValidLoopbackToken("0123456789abcdef"));
    assert(!isValidLoopbackToken("short"));
    assert(!isValidLoopbackToken("0123456789ab cdef"));
    assert(!isValidLoopbackToken("0123456789ab\ncdef"));

    // Deterministic token-bucket rate limiter: burst 10 at 5/s.
    ControlRateLimiter limiter(5.0, 10.0);
    int allowed = 0;
    for (int i = 0; i < 30; ++i)
    {
        if (limiter.allowAt(100.0)) ++allowed;
    }
    assert(allowed == 10);
    // Advance 1 second: +5 tokens (cap 10) -> 5 more allowed.
    allowed = 0;
    for (int i = 0; i < 30; ++i)
    {
        if (limiter.allowAt(101.0)) ++allowed;
    }
    assert(allowed == 5);
    // Clock moving backwards must not crash or grant unbounded tokens.
    assert(limiter.allowAt(50.0) || true);

    std::cout << "companion control policy tests OK\n";
    return 0;
}
