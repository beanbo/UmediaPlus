#pragma once

#include "Subprocess.h"
#include "AtomicFile.h"
#include <algorithm>
#include <cstdio>
#include <vector>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <nlohmann/json.hpp>

namespace umpgw {
// One low-priority worker for local-file metadata and scrub previews. Requests identify an already
// registered file revision. The HTTP client never supplies a filesystem path or a decoder argument.
class MediaSamples {
    using Json=nlohmann::json;
public:
    explicit MediaSamples(std::filesystem::path cache) : cache_(std::move(cache)) {
        std::error_code ec;
        std::filesystem::create_directories(cache_,ec);
        worker_=std::thread([this]{run();});
    }
    ~MediaSamples() {
        { std::lock_guard lock(mutex_); stopping_=true; }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }
    static std::string token(const std::filesystem::path &path,const std::string &revision) {
        const auto text=path.generic_string()+"\n"+revision;
        uint64_t value=1469598103934665603ULL;
        for (unsigned char c:text) { value^=c; value*=1099511628211ULL; }
        char buf[17]; std::snprintf(buf,sizeof buf,"%016llx",static_cast<unsigned long long>(value));
        return buf;
    }
    std::string add(const std::filesystem::path &path,const std::string &revision,bool priority=false) {
        const auto id=token(path,revision);
        std::lock_guard lock(mutex_);
        const bool added=paths_.try_emplace(id,path).second;
        auto retry = retryAfter_.find(id);
        const bool due = retry != retryAfter_.end() && std::chrono::steady_clock::now() >= retry->second;
        if ((added || due) && !revision.starts_with("0_")) enqueue(id,-1,priority);
        return id;
    }
    Json info(const std::string &id) const {
        std::lock_guard lock(mutex_);
        auto it=metadata_.find(id);
        return it==metadata_.end()?Json():it->second;
    }
    unsigned generation() const { return generation_.load(); }
    void warm(const std::string &id) {
        std::lock_guard lock(mutex_);
        if (paths_.count(id)) enqueue(id,0,false);
    }
    std::filesystem::path frame(const std::string &id,int seconds) {
        if (seconds<0 || seconds>86400) return {};
        seconds=seconds/5*5;
        auto out=picture(id,seconds);
        std::unique_lock lock(mutex_);
        if (!paths_.count(id)) return {};
        if (std::filesystem::is_regular_file(out)) return out;
        enqueue(id,seconds,true);
        const auto done=[&]{return stopping_ || !pending_.count({id,seconds});};
        cv_.wait_for(lock,std::chrono::seconds(4),done);
        std::error_code ec;
        return std::filesystem::is_regular_file(out,ec)?out:std::filesystem::path{};
    }
private:
    using Task=std::pair<std::string,int>;
    void enqueue(const std::string &id,int seconds,bool priority) {
        Task key{id,seconds};
        if (!pending_.insert(key).second) return;
        if (priority) queue_.push_front(key); else queue_.push_back(key);
        cv_.notify_all();
    }
    std::filesystem::path picture(const std::string &id,int sec) const {
        return cache_/(id+"-"+std::to_string(sec)+".jpg");
    }
    static std::string tool(const char *variable,const char *fallback) {
        const char *v=std::getenv(variable); return v && *v ? v : fallback;
    }
    Json probe(const Task &task,const std::filesystem::path &source) {
        const auto target=cache_/(task.first+".json");
        { std::ifstream in(target,std::ios::binary); if (in) {
            auto j=Json::parse(in,nullptr,false); if (j.is_object()) return j;
        } }
        std::string raw;
        const int rc=ump::runProcess(tool("UMP_FFPROBE","ffprobe"),{"-v","error","-show_entries",
            "format=duration:stream=index,codec_type,codec_name:stream_tags=language,title","-of","json",source.string()},
            [&](const std::string &line){ if (raw.size()<256*1024) raw+=line+"\n"; },true,{},10000,true);
        const auto j=Json::parse(raw,nullptr,false);
        if (rc || !j.is_object()) return nullptr;
        Json out={{"audio",Json::array()},{"subtitles",Json::array()}};
        try { const auto sec=std::stod(j.at("format").value("duration",std::string()));
              if (sec>0 && sec<864000) out["durationMs"]=static_cast<long long>(sec*1000+0.5); } catch(...) {}
        for (const auto &s:j.value("streams",Json::array())) {
            const auto type=s.value("codec_type",std::string());
            if (type!="audio" && type!="subtitle") continue;
            const auto tags=s.value("tags",Json::object());
            out[type=="audio"?"audio":"subtitles"].push_back({{"index",s.value("index",0)},{"codec",s.value("codec_name",std::string())},
                {"language",tags.value("language",std::string())},{"name",tags.value("title",std::string())}});
        }
        ump::writeFileAtomic(target.string(),out.dump());
        return out;
    }
    void render(const Task &task,const std::filesystem::path &source) {
        const auto out=picture(task.first,task.second);
        std::error_code ec;
        if (std::filesystem::is_regular_file(out,ec)) return;
        const auto tmp=out.string()+".tmp";
        const int rc=ump::runProcess(tool("UMP_FFMPEG","ffmpeg"),{"-nostdin","-v","error","-y","-ss",std::to_string(task.second),
            "-i",source.string(),"-map","0:v:0","-frames:v","1","-vf","scale=320:180:force_original_aspect_ratio=decrease",
            "-threads","1","-c:v","mjpeg","-q:v","5","-f","image2",tmp},{},true,{},12000,true);
        if (!rc && std::filesystem::file_size(tmp,ec)>0 && !ec) std::filesystem::rename(tmp,out,ec);
        std::filesystem::remove(tmp,ec);
        if (++framesWritten_%64==0) trimImages();
    }
    void trimImages() {
        std::error_code ec;
        std::vector<std::pair<std::filesystem::file_time_type,std::filesystem::path>> files;
        for (const auto &e:std::filesystem::directory_iterator(cache_,ec)) {
            if (e.path().extension()==".jpg") files.emplace_back(e.last_write_time(ec),e.path());
        }
        if (files.size()<=1536) return;
        std::sort(files.begin(),files.end());
        for (size_t i=0;i<files.size()-1536;++i) std::filesystem::remove(files[i].second,ec);
    }
    void run() {
        for (;;) {
            Task task; std::filesystem::path source;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock,[&]{return stopping_ || !queue_.empty();});
                if (stopping_) return;
                task=std::move(queue_.front());queue_.pop_front();source=paths_.at(task.first);
            }
            Json meta;
            try { if (task.second<0) meta=probe(task,source); else render(task,source); } catch (const std::exception &) {}
            { std::lock_guard lock(mutex_);
              if (task.second < 0) {
                  if (meta.is_object()) {
                      metadata_[task.first]=std::move(meta);
                      retryAfter_.erase(task.first);
                      ++generation_;
                  } else {
                      retryAfter_[task.first]=std::chrono::steady_clock::now()+std::chrono::seconds(30);
                  }
              }
              pending_.erase(task);
            }
            cv_.notify_all();
        }
    }
    std::filesystem::path cache_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::map<std::string,std::filesystem::path> paths_;
    std::map<std::string,Json> metadata_;
    std::map<std::string,std::chrono::steady_clock::time_point> retryAfter_;
    std::deque<Task> queue_;
    std::set<Task> pending_;
    bool stopping_=false;
    std::atomic<unsigned> generation_{0};
    unsigned framesWritten_=0;
    std::thread worker_;
};
}
