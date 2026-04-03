#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "config.hpp"
#include "http_client.hpp"

namespace trmnl {

struct Settings {
    std::string api_key;
    std::string base_url = config::kDefaultBaseUrl;
    int refresh_interval = config::kDefaultRefreshIntervalSeconds;
    std::string user_agent = config::kDefaultUserAgent;
    bool use_server_refresh_rate = false;
    bool auto_refresh_enabled = true;
    bool show_notifications = true;
    bool invert_image_colors = config::kDefaultInvertImageColors;
    std::string last_image_path;
    std::string last_image_filename;
};

struct ScreenMetadata {
    std::string image_url;
    std::string filename;
    std::optional<int> refresh_rate;
};

struct ScreenRequestContext {
    int screen_width = 0;
    int screen_height = 0;
    std::string battery_voltage = "0";
};

struct RefreshResult {
    bool ok = false;
    std::string error_message;
    std::filesystem::path image_path;
    ScreenMetadata metadata;
};

class HttpTransport {
public:
    virtual ~HttpTransport() = default;

    virtual std::optional<http_client::Response> get(
        const std::string& url,
        const std::vector<std::pair<std::string, std::string>>& headers,
        std::string* error_message) = 0;
};

class TrmnlCore {
public:
    TrmnlCore(Settings* settings, std::filesystem::path cache_dir, HttpTransport* transport);

    std::optional<ScreenMetadata> fetch_screen_metadata(const ScreenRequestContext& request,
                                                        std::string* error_message) const;
    RefreshResult refresh_screen(const ScreenRequestContext& request);

private:
    bool download_image(const std::string& image_url,
                        const std::filesystem::path& destination,
                        std::string* error_message) const;
    std::filesystem::path download_image_if_needed(const ScreenMetadata& metadata,
                                                   std::string* error_message);
    void update_refresh_interval_from_server(const ScreenMetadata& metadata);

    Settings* settings_ = nullptr;
    std::filesystem::path cache_dir_;
    HttpTransport* transport_ = nullptr;
};

std::string human_http_error(int status_code);

}  // namespace trmnl
