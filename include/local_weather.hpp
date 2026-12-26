#pragma once
#include "child_pipe.hpp"
#include "config.hpp"
#include "events.hpp"
#include "files.hpp"
#include "json.hpp"
#include <sys/stat.h>
#include <sys/timerfd.h>

namespace koi {
// A short curl process shares one observation across every output and the lock.
// No network, file reads or time checks on animation frames.
struct LocalWeather {
    ChildPipe fetch;
    int timer = -1;
    std::string place, coords;
    Weather::Mode mode = Weather::Clear;
    const char *status = "waiting";
    time_t next = 0, locate = 0, last = 0;

    ~LocalWeather() {
        if (timer >= 0)
            close(timer);
    }

    static time_t now() {
        timespec ts{};
        clock_gettime(CLOCK_BOOTTIME, &ts);
        return ts.tv_sec;
    }

    static Weather::Mode conditions(int code, double wind) {
        if ((code >= 71 && code <= 77) || code == 85 || code == 86)
            return Weather::Snow;
        if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82) || code >= 95)
            return Weather::Rain;
        return wind >= 18 ? Weather::Breeze : Weather::Clear;
    }

    void start(int epfd) {
        std::vector<std::string> args{"curl", "-qfsS", "--max-time", "8", "--max-filesize", "4096"};
        if (!coords.empty()) {
            args.push_back("https://api.open-meteo.com/v1/forecast?" + coords +
                           "&current=weather_code,wind_speed_10m");
        } else if (place == "@nearby") {
            args.push_back("https://ipwho.is/?fields=success,latitude,longitude");
        } else {
            std::string url = "https://geocoding-api.open-meteo.com/v1/search?count=1";
            auto comma = place.rfind(',');
            std::string country = comma == std::string::npos ? "" : trim(place.substr(comma + 1));
            if (country.size() == 2 && std::isalpha((unsigned char)country[0]) &&
                std::isalpha((unsigned char)country[1]))
                url += "&countryCode=" + country;
            else
                comma = std::string::npos;
            args.insert(args.end(), {"-G", "--data-urlencode", "name=" + trim(place.substr(0, comma)), url});
        }
        std::vector<char *> argv;
        for (auto &arg : args)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        if (fetch.start(argv.data())) {
            // The bounded reply fits in one pipe. Wake only at EOF (EPOLLHUP).
            epoll_event event{};
            event.data.fd = fetch.fd;
            if (epoll_ctl(epfd, EPOLL_CTL_ADD, fetch.fd, &event) == 0)
                return;
            fetch.stop();
        }
        status = "unavailable";
    }

    void parseReply(const std::string &body) {
        status = "unavailable";
        Json doc;
        if (!parse_json(body, doc))
            return;
        if (coords.empty()) {
            const Json *point = &doc;
            if (place != "@nearby") {
                auto *results = doc.get("results");
                if (!results || results->arr.empty()) {
                    status = "unknown-city";
                    return;
                }
                point = &results->arr.front();
            }
            auto *lat = point->get("latitude"), *lon = point->get("longitude");
            if (!lat || !lon || lat->type != Json::Num || lon->type != Json::Num ||
                !(abs(lat->n) <= 90 && abs(lon->n) <= 180))
                return;
            char query[80];
            std::snprintf(query, sizeof query, "latitude=%.2f&longitude=%.2f", lat->n, lon->n);
            coords = query;
            locate = now() + 3600;
            next = 0;
            status = "waiting";
            return;
        }
        auto *current = doc.get("current");
        if (!current)
            return;
        int code = current->integer("weather_code", -1);
        auto *wind = current->get("wind_speed_10m");
        if (code < 0 || code > 99 || !wind || wind->type != Json::Num || !(wind->n >= 0))
            return;
        mode = conditions(code, wind->n);
        status = "updated";
        last = now();
    }

    void finish() {
        char data[4096];
        ssize_t n = read(fetch.fd, data, sizeof data);
        int result = 0;
        pid_t child;
        do {
            child = waitpid(fetch.pid, &result, 0);
        } while (child < 0 && errno == EINTR);
        fetch.pid = -1;
        fetch.stop();
        status = "unavailable";
        if (child < 0 || result || n <= 0)
            return;
        parseReply(std::string(data, size_t(n)));
    }

    // Share only the resolved effect and its status. No location or lock artwork.
    void publish(const std::string &runtime, const Config &cfg) const {
        if (runtime.empty())
            return;
        std::string dir = runtime + "/koi-pond";
        std::string path = dir + "/weather.state";
        if (cfg.place.empty()) {
            unlink(path.c_str());
            return;
        }
        mkdir(dir.c_str(), 0700);
        std::string state = std::string(Weather::names[cfg.weather.mode]) + " " + status + "\n";
        std::string previous;
        if (!read_file_str(path, previous) || previous != state)
            write_file_atomic(path, state.data(), state.size());
    }

    void sync(int epfd, Config &cfg, bool active) {
        if (!cfg.place.empty() && cfg.place != place) {
            fetch.stop();
            place = cfg.place;
            coords.clear();
            next = last = 0;
            mode = Weather::Clear;
            status = "waiting";
        }
        if (!cfg.place.empty())
            cfg.weather.mode = mode;
        if (!active || cfg.place.empty()) {
            if (fetch.fd >= 0) {
                fetch.stop();
                next = 0;
            }
            if (timer >= 0) {
                close(timer);
                timer = -1;
            }
            return;
        }
        if (timer < 0) {
            timer = timerfd_create(CLOCK_BOOTTIME, TFD_NONBLOCK | TFD_CLOEXEC);
            add_epoll(epfd, timer);
        }
        time_t t = now();
        if (t >= next && fetch.fd < 0) {
            if (place == "@nearby" && t >= locate)
                coords.clear();
            if (last && t - last >= 7200)
                cfg.weather.mode = mode = Weather::Clear;
            next = t + 900;
            start(epfd);
        }
        itimerspec alarm{};
        alarm.it_value.tv_sec = next;
        timerfd_settime(timer, TFD_TIMER_ABSTIME, &alarm, nullptr);
    }
};
} // namespace koi
