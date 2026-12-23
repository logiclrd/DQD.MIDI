#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace dm_macos::client_start {
// A last-client/MIDIServer-exit race is a reported source of -304.
// Only the initial zero-handle create can retry this specific status.
// Actual inline recovery is not guaranteed by CoreMIDI.
constexpr int server_exit_candidate=-304;
constexpr std::array<int,6> backoff_ms{25,50,100,200,400,800};
enum class Result { FirstSuccess, InlineRecovered, Exhausted, UnrelatedError, InvalidClient };
struct Attempt { int32_t status; uint32_t client; };
struct Outcome { Result result; Attempt last; std::size_t attempts; };

// The caller must use a new zero-initialized out-ref for each attempt. A
// nonzero out-ref on error is ambiguous partial activation: never retry
// or dispose it. Return the last exact native status/handle for diagnosis.
template<class Create,class Sleep>
Outcome run(Create create,Sleep sleep) {
    for(std::size_t i=0;;++i) {
        const auto attempt=create(i,i?backoff_ms[i-1]:0);
        if(!attempt.status) {
            if(!attempt.client)return {Result::InvalidClient,attempt,i+1};
            return {i?Result::InlineRecovered:Result::FirstSuccess,attempt,i+1};
        }
        if(attempt.client)return {Result::InvalidClient,attempt,i+1};
        if(attempt.status!=server_exit_candidate)return {Result::UnrelatedError,attempt,i+1};
        if(i==backoff_ms.size())return {Result::Exhausted,attempt,i+1};
        sleep(backoff_ms[i]);
    }
}
inline const char* name(Result result) {
    switch(result) {
        case Result::FirstSuccess:return "first-success";
        case Result::InlineRecovered:return "inline-recovered";
        case Result::Exhausted:return "exhausted";
        case Result::UnrelatedError:return "unrelated-error";
        case Result::InvalidClient:return "invalid-client";
    }
    return "invalid-result";
}
}
