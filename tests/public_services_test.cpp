#include "PublicServices.h"
#include <iostream>

using json = nlohmann::json;

class Provider final : public ump::IHttpClient {
public:
    bool anthropic = false;
    int code = 200, expectedTurns = 1, calls = 0;
    ump::Result<ump::HttpResponse> get(const std::string &, const ump::HttpHeaders &) override {
        return ump::SourceError::Unsupported;
    }
    ump::Result<ump::HttpResponse> post(const std::string &url, const std::string &body,
                                       const std::string &, const ump::HttpHeaders &headers) override {
        const auto request = json::parse(body);
        const auto &turns = request.at("messages");
        const auto &last = turns.back();
        if (last.at("role") != "user" || !last.at("content").is_string() || request.at("model") != "fixture-model")
            throw std::runtime_error("invalid outbound turn");
        if (anthropic) {
            if (!url.ends_with("/messages") || headers.at("x-api-key") != "fixture" || headers.at("anthropic-version") != "2023-06-01"
                || !request.contains("system") || int(turns.size()) != expectedTurns) throw std::runtime_error("Anthropic wire protocol");
        } else if (!url.ends_with("/chat/completions") || headers.at("Authorization") != "Bearer fixture" ||
                   turns.front().at("role") != "system" || int(turns.size()) != expectedTurns + 1) {
            throw std::runtime_error("Chat Completions wire protocol");
        }
        ++calls;
        json response = anthropic ? json{{"content",json::array({{{"type","text"},{"text","reply"}}})}}
                                  : json{{"choices",json::array({{{"message",{{"content","reply"}}}}})}};
        return ump::HttpResponse{code,response.dump(),{}};
    }
};

int main() {
    for (const auto &name : {"OpenAI","Anthropic","Gemini","Compatible"}) {
        Provider provider; provider.anthropic = std::string(name) == "Anthropic";
        umpgw::TroyConfig cfg{name,"fixture-model","https://fixture.invalid/v1","fixture"};
        auto messages = json::array({{{"role","user"},{"content","a question"}}});
        for (int turn=0; turn<2; ++turn) {
            httplib::Response reply;
            umpgw::answerTroy(cfg,provider,json{{"messages",messages}}.dump(),reply);
            if (reply.status!=200 || json::parse(reply.body).at("answer")!="reply") return 1;
            if (turn==0) {
                messages.push_back({{"role","assistant"},{"content","reply"}});
                messages.push_back({{"role","user"},{"content","a follow-up"}});
                provider.expectedTurns=3;
            }
        }
        for(int code : {401,404,429}) {
            httplib::Response reply; provider.code=code;
            umpgw::answerTroy(cfg,provider,json{{"messages",messages}}.dump(),reply);
            if(reply.status!=502 || json::parse(reply.body).at("providerStatus")!=code) return 2;
        }
        httplib::Response rejected; cfg.key.clear(); umpgw::answerTroy(cfg,provider,"{}",rejected);
        if(rejected.status!=503 || provider.calls!=5) return 3;
        std::cout << name << ": two turns, provider failures and missing key passed\n";
    }
}
