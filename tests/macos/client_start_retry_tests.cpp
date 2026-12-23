#include "client_start_retry.hpp"
#include <cstdlib>
#include <iostream>
#include <vector>
using namespace client_start_probe;
namespace {
unsigned checks=0;
void check(bool ok){++checks;if(!ok){std::cerr<<"client-start policy assertion "<<checks<<" failed\n";std::exit(1);}}
void scenario(std::vector<Attempt> attempts,Result expected,std::vector<int> delays) {
    std::size_t count=0;
    std::vector<int> actual;
    auto result=run([&](std::size_t i,int delay){
        check(i==count&&count<attempts.size());
        check(delay==(i?delays.at(i-1):0));
        return attempts.at(count++);
    },[&](int delay){actual.push_back(delay);});
    check(result==expected&&count==attempts.size()&&actual==delays);
}
}
int main() {
    scenario({{0,1}},Result::FirstSuccess,{});
    scenario({{-304,0},{0,2}},Result::InlineRecovered,{25});
    scenario({{-304,0},{-304,0},{-304,0},{-304,0},{-304,0},{-304,0},{0,2}},
        Result::InlineRecovered,{25,50,100,200,400,800});
    scenario(std::vector<Attempt>(7,{-304,0}),Result::Exhausted,{25,50,100,200,400,800});
    scenario({{-50,0}},Result::UnrelatedError,{});
    scenario({{-304,0},{-50,0}},Result::UnrelatedError,{25});
    scenario({{-304,42}},Result::InvalidClient,{});
    scenario({{0,0}},Result::InvalidClient,{});
    scenario({{-304,0},{-304,42}},Result::InvalidClient,{25});
    // Errors after a successful creation are outside of this function;
    // no further create call can occur after either success outcome.
    std::cout<<"client-start bounded experimental policy: "<<checks<<" assertions\n";
}
