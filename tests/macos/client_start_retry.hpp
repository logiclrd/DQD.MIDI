// Test-only client creation experiment. Not the production anchor policy.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace client_start_probe {
constexpr int server_exit_candidate=-304;
constexpr std::array<int,6> backoff_ms{25,50,100,200,400,800};
enum class Result { FirstSuccess, InlineRecovered, Exhausted, UnrelatedError, InvalidClient };
struct Attempt { int32_t status; uint32_t client; };

// The caller must use a new zero-initialized out-ref for each attempt. A
// nonzero out-ref on error is ambiguous partial activation: never retry it.
template<class Create,class Sleep>
Result run(Create create,Sleep sleep) {
    for(std::size_t i=0;;++i) {
        const auto attempt=create(i,i?backoff_ms[i-1]:0);
        if(!attempt.status) {
            if(!attempt.client)return Result::InvalidClient;
            return i?Result::InlineRecovered:Result::FirstSuccess;
        }
        if(attempt.client)return Result::InvalidClient;
        if(attempt.status!=server_exit_candidate)return Result::UnrelatedError;
        if(i==backoff_ms.size())return Result::Exhausted;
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
