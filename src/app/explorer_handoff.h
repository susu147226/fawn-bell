#pragma once

#include <atomic>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace luling::app {

enum class HandoffState { Pending, Ready, Cancelled, Expired, Closed, Closing };

// Shared across the UI and the Explorer STA; it never owns COM interfaces.
struct ExplorerHandoff {
    explicit ExplorerHandoff(uint64_t deadline) : deadline_tick(deadline) {}
    const uint64_t deadline_tick;
    std::atomic<HandoffState> state{HandoffState::Pending};
    std::atomic<bool> received{false};

    bool Receive(uint64_t now) {
        if (now >= deadline_tick) { Cancel(HandoffState::Expired); return false; }
        return state == HandoffState::Pending && !received.exchange(true);
    }

    bool Ready(uint64_t now) {
        if (now >= deadline_tick) { Cancel(HandoffState::Expired); return false; }
        auto expected = HandoffState::Pending;
        return state.compare_exchange_strong(expected, HandoffState::Ready);
    }
    void Cancel(HandoffState reason = HandoffState::Cancelled) {
        auto current = state.load();
        while ((current == HandoffState::Pending || current == HandoffState::Ready) &&
               !state.compare_exchange_weak(current, reason)) {}
    }
    // Ready -> Closing: the source close is committed; cancellation can no
    // longer revoke it, only the observed outcome can settle it.
    bool ClaimClose(uint64_t now) {
        if (now >= deadline_tick) { Cancel(HandoffState::Expired); return false; }
        auto expected = HandoffState::Ready;
        return state.compare_exchange_strong(expected, HandoffState::Closing);
    }
    // Quit accepting the command does not prove the original window closed.
    bool ConfirmClose(bool source_gone) {
        if (!source_gone) return false;
        auto expected = HandoffState::Closing;
        return state.compare_exchange_strong(expected, HandoffState::Closed);
    }
    bool FailClose(HandoffState reason = HandoffState::Cancelled) {
        if (reason != HandoffState::Cancelled && reason != HandoffState::Expired) return false;
        auto expected = HandoffState::Closing;
        return state.compare_exchange_strong(expected, reason);
    }
};

// A tab owns the lease: closing it or replacing its navigation cancels a
// pending handoff, including a Ready acknowledgement not consumed by the STA.
struct ExplorerNavigationLease {
    std::shared_ptr<ExplorerHandoff> handoff;
    std::wstring path;
    uint64_t generation = 0;
    std::vector<std::wstring> names;
    bool listing_complete = false;
    // The enumerated folder and selection matched. Kept Pending until the
    // first frame of that page is presented, so a source is never closed for
    // a page the user cannot see.
    bool RecordListing(std::wstring_view current_path, uint64_t current_generation, bool success,
                       std::vector<std::wstring> selected) {
        if (!handoff || generation != current_generation) return false;
        auto expected = names;
        std::sort(expected.begin(), expected.end());
        std::sort(selected.begin(), selected.end());
        if (!success || path != current_path || expected != selected) {
            handoff->Cancel();
            return false;
        }
        listing_complete = true;
        return true;
    }
    // Called once the frame with this page has been presented. Ready lets the
    // Explorer STA close the source; the handoff is then released here.
    bool Present(uint64_t now) {
        if (!handoff || !listing_complete) return false;
        if (!handoff->Ready(now)) return false;
        handoff.reset();
        return true;
    }
    ~ExplorerNavigationLease() { if (handoff) handoff->Cancel(); }
};

}  // namespace luling::app
