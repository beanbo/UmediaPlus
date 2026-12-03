#pragma once
#include "CurlHttpClient.h"
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <cstdlib>
#include <regex>

namespace umpgw {
using PublicJson = nlohmann::json;

inline std::string publicSetting(const char *name) {
    const char *value = std::getenv(name);
    return value ? value : "";
}

struct TroyConfig {
    std::string provider, model, base, key;
    bool anthropic() const { return provider == "Anthropic"; }
    bool ready() const { return !key.empty() && !model.empty() && base.starts_with("https://"); }
};

inline TroyConfig troyConfig() {
    TroyConfig c{publicSetting("UMP_TROY_PROVIDER"), publicSetting("UMP_TROY_MODEL"), {}, publicSetting("UMP_TROY_API_KEY")};
    if (c.provider == "OpenAI") c.base = "https://api.openai.com/v1";
    else if (c.anthropic()) c.base = "https://api.anthropic.com/v1";
    else if (c.provider == "Gemini") c.base = "https://generativelanguage.googleapis.com/v1beta/openai";
    else if (c.provider == "Compatible") c.base = publicSetting("UMP_TROY_BASE");
    while (c.base.ends_with('/')) c.base.pop_back();
    return c;
}

inline void publicResponse(httplib::Response &res, int status, const PublicJson &body) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(body.dump(), "application/json; charset=utf-8");
}

inline void answerTroy(const TroyConfig &c, ump::IHttpClient &http, const std::string &body, httplib::Response &res) {
    if (!c.ready()) { publicResponse(res, 503, {{"error","Выберите провайдера и сохраните ключ Троя на ПК."}}); return; }
    const auto input = PublicJson::parse(body, nullptr, false);
    if (!input.is_object() || !input.contains("messages") || !input["messages"].is_array()) {
        publicResponse(res, 400, {{"error","Некорректный диалог."}}); return;
    }
    const auto &messages = input["messages"];
    if (messages.empty() || messages.size() > 9 || messages.size() % 2 == 0) {
        publicResponse(res, 400, {{"error","Начните новый диалог."}}); return;
    }
    PublicJson turns = PublicJson::array();
    for (size_t i = 0; i < messages.size(); ++i) {
        const auto &m = messages[i];
        const char *role = i % 2 ? "assistant" : "user";
        if (!m.is_object() || !m.contains("role") || m["role"] != role || !m.contains("content")
            || !m["content"].is_string() || m["content"].get_ref<const std::string &>().empty()
            || m["content"].get_ref<const std::string &>().size() > 16000) {
            publicResponse(res, 400, {{"error","Сократите вопрос или начните новый диалог."}}); return;
        }
        turns.push_back({{"role",role},{"content",m["content"]}});
    }
    const std::string instruction = "Ты Трой, голосовой помощник медиаплеера. Отвечай кратко на языке пользователя. У тебя нет доступа к устройствам.";
    PublicJson request{{"model",c.model}};
    ump::HttpHeaders headers;
    std::string path;
    if (c.anthropic()) {
        headers = {{"x-api-key", c.key},{"anthropic-version","2023-06-01"}};
        path = "/messages"; request["max_tokens"] = 700; request["system"] = instruction;
    } else {
        headers["Authorization"] = "Bearer " + c.key;
        path = "/chat/completions";
        turns.insert(turns.begin(), PublicJson{{"role","system"},{"content",instruction}});
    }
    request["messages"] = std::move(turns);
    const auto reply = http.post(c.base + path, request.dump(), "application/json", headers);
    if (!reply || reply->status < 200 || reply->status >= 300) {
        const int upstream = reply ? reply->status : 0;
        const char *message = upstream == 401 || upstream == 403 ? "Провайдер отклонил API-ключ или доступ к модели."
            : upstream == 429 || upstream == 402 ? "Проверьте баланс и лимит запросов в кабинете провайдера."
            : upstream == 400 || upstream == 404 ? "Проверьте идентификатор модели и адрес API на ПК."
            : "Провайдер не ответил. Проверьте подключение ПК и повторите вопрос.";
        publicResponse(res, 502, {{"error",message},{"providerStatus",upstream}}); return;
    }
    std::string answer;
    const auto result = PublicJson::parse(reply->body, nullptr, false);
    if (result.is_object() && c.anthropic() && result.contains("content") && result["content"].is_array()) {
        for (const auto &part : result["content"])
            if (part.is_object() && part.contains("type") && part["type"] == "text"
                && part.contains("text") && part["text"].is_string()) answer += part["text"].get<std::string>();
    } else if (result.is_object()) {
        const PublicJson::json_pointer content("/choices/0/message/content");
        if (result.contains(content) && result[content].is_string()) answer = result[content].get<std::string>();
    }
    if (answer.empty()) publicResponse(res, 502, {{"error","Провайдер вернул пустой ответ."}});
    else publicResponse(res, 200, {{"answer",answer}});
}

inline void installPublicServices(httplib::Server &server, const std::string &token) {
    const auto troy = troyConfig();
    const auto tmdb = publicSetting("UMP_TMDB_KEY");
    auto web = std::make_shared<CurlHttpClient>("curl", "", 45);
    auto busy = std::make_shared<std::atomic_bool>(false);
    auto paired = [token](const httplib::Request &req, httplib::Response &res) {
        if (!token.empty() && req.get_header_value("X-UMP-Token") == token) return true;
        publicResponse(res, 401, {{"error","Введите код подключения из окна шлюза."}}); return false;
    };
    server.Get("/api/public/status", [=](const auto &req, auto &res) {
        if (paired(req,res)) publicResponse(res,200,{{"app","UmediaPlus"},{"protocol",1},{"mediaToken",publicSetting("UMP_MEDIA_TOKEN")},{"tmdb",!tmdb.empty()},{"troy",troy.ready()}});
    });
    const auto session = publicSetting("UMP_LAUNCH_SESSION");
    server.Post("/api/public/stop", [=,&server](const httplib::Request &req, httplib::Response &res) {
        if (req.remote_addr != "127.0.0.1" || session.empty() || req.get_header_value("X-UMP-Session") != session ||
            !paired(req,res)) { res.status = 403; return; }
        publicResponse(res,200,{{"stopping",true}});
        server.stop();
    });
    server.Post("/api/public/troy", [=](const auto &req, auto &res) {
        if (!paired(req,res)) return;
        if (req.body.size() > 100000) { publicResponse(res,413,{{"error","Диалог слишком длинный."}}); return; }
        if (busy->exchange(true)) { publicResponse(res,429,{{"error","Трой отвечает на другой вопрос."}}); return; }
        struct Release { std::atomic_bool &flag; ~Release() { flag.store(false); } } release{*busy};
        answerTroy(troy, *web, req.body, res);
    });
    // The target and supported operations are fixed. The TV can only request metadata on its paired gateway.
    server.Get(R"(/api/public/tmdb/((?:find/tt[0-9]+|search/(?:movie|tv|person)|(?:tv|movie|person)/[0-9]+(?:/(?:season/[0-9]+(?:/images)?|images|combined_credits|external_ids|credits))?)))",
        [=](const httplib::Request &req, httplib::Response &res) {
        if (!paired(req,res)) return;
        if (tmdb.empty()) { publicResponse(res,503,{{"error","Введите ключ TMDB в окне шлюза."}}); return; }
        std::string url = "https://api.themoviedb.org/3/" + req.matches[1].str();
        httplib::Params params;
        for (auto k : {"query","language","year","first_air_date_year","external_source","include_image_language","append_to_response","include_adult","page"}) {
            if (req.has_param(k)) params.emplace(k,req.get_param_value(k));
        }
        ump::HttpHeaders headers;
        if (tmdb.find('.') != std::string::npos) headers["Authorization"] = "Bearer " + tmdb;
        else params.emplace("api_key",tmdb);
        const auto query = httplib::detail::params_to_query_str(params);
        auto reply = web->get(url + (query.empty() ? "" : "?" + query), headers);
        if (!reply) { publicResponse(res,502,{{"error","TMDB не отвечает."}}); return; }
        if (reply->status != 200) { publicResponse(res,reply->status,{{"error","TMDB отклонил запрос."}}); return; }
        res.set_content(reply->body,"application/json");
    });
}
} // namespace umpgw
