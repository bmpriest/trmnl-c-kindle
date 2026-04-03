#include "trmnl_core.hpp"

#include <fstream>

#include "json_utils.hpp"

namespace trmnl {

namespace {

bool write_binary_file(const std::filesystem::path& path, const std::string& data) {
    std::ofstream output(path, std::ios::binary);
    if (!output.is_open()) {
        return false;
    }
    output.write(data.data(), static_cast<std::streamsize>(data.size()));
    return output.good();
}

}  // namespace

std::string human_http_error(int status_code) {
    if (status_code == 401 || status_code == 403) {
        return "Check the configured API key.";
    }
    if (status_code == 404) {
        return "The endpoint was not found. Verify the base URL.";
    }
    if (status_code >= 500) {
        return "The TRMNL service returned a server error.";
    }
    return "HTTP " + std::to_string(status_code);
}

TrmnlCore::TrmnlCore(Settings* settings, std::filesystem::path cache_dir, HttpTransport* transport)
    : settings_(settings), cache_dir_(std::move(cache_dir)), transport_(transport) {
    std::filesystem::create_directories(cache_dir_);
}

std::optional<ScreenMetadata> TrmnlCore::fetch_screen_metadata(const ScreenRequestContext& request,
                                                               std::string* error_message) const {
    if (settings_ == nullptr || transport_ == nullptr) {
        if (error_message != nullptr) {
            *error_message = "TRMNL core is not initialized.";
        }
        return std::nullopt;
    }

    if (settings_->api_key.empty()) {
        if (error_message != nullptr) {
            *error_message = "No API key configured. Add apikey.txt or use Settings.";
        }
        return std::nullopt;
    }

    std::string request_url = settings_->base_url;
    if (!request_url.empty() && request_url.back() == '/') {
        request_url.pop_back();
    }
    request_url += "/api/display";

    const std::vector<std::pair<std::string, std::string>> headers = {
        {"access-token", settings_->api_key},
        {"battery-voltage", request.battery_voltage},
        {"png-width", std::to_string(request.screen_width)},
        {"png-height", std::to_string(request.screen_height)},
        {"rssi", "0"},
        {"User-Agent", settings_->user_agent},
    };

    auto response = transport_->get(request_url, headers, error_message);
    if (!response.has_value()) {
        return std::nullopt;
    }

    if (response->status_code != 200) {
        if (error_message != nullptr) {
            *error_message = human_http_error(response->status_code);
        }
        return std::nullopt;
    }

    ScreenMetadata metadata;
    metadata.image_url = json_utils::extract_string(response->body, "image_url").value_or("");
    metadata.filename = json_utils::extract_string(response->body, "filename").value_or(config::kDefaultImageFileName);
    metadata.refresh_rate = json_utils::extract_int(response->body, "refresh_rate");

    if (metadata.image_url.empty()) {
        if (error_message != nullptr) {
            *error_message = "TRMNL response did not include image_url.";
        }
        return std::nullopt;
    }

    if (metadata.filename.empty()) {
        metadata.filename = config::kDefaultImageFileName;
    }
    if (metadata.filename.find(".png") == std::string::npos) {
        metadata.filename += ".png";
    }

    return metadata;
}

bool TrmnlCore::download_image(const std::string& image_url,
                               const std::filesystem::path& destination,
                               std::string* error_message) const {
    const std::vector<std::pair<std::string, std::string>> headers = {
        {"User-Agent", settings_->user_agent},
    };

    auto response = transport_->get(image_url, headers, error_message);
    if (!response.has_value()) {
        return false;
    }
    if (response->status_code != 200) {
        if (error_message != nullptr) {
            *error_message = human_http_error(response->status_code);
        }
        return false;
    }

    if (!write_binary_file(destination, response->body)) {
        if (error_message != nullptr) {
            *error_message = "Failed to write the downloaded PNG to disk.";
        }
        return false;
    }
    return true;
}

std::filesystem::path TrmnlCore::download_image_if_needed(const ScreenMetadata& metadata,
                                                          std::string* error_message) {
    std::filesystem::path image_path = cache_dir_ / metadata.filename;
    if (metadata.filename == settings_->last_image_filename && std::filesystem::exists(image_path)) {
        return image_path;
    }

    if (!settings_->last_image_path.empty() && settings_->last_image_path != image_path.string()) {
        std::error_code ec;
        std::filesystem::remove(settings_->last_image_path, ec);
    }

    if (!download_image(metadata.image_url, image_path, error_message)) {
        std::error_code ec;
        std::filesystem::remove(image_path, ec);
        return {};
    }

    settings_->last_image_path = image_path.string();
    settings_->last_image_filename = metadata.filename;
    return image_path;
}

void TrmnlCore::update_refresh_interval_from_server(const ScreenMetadata& metadata) {
    if (!settings_->use_server_refresh_rate || !metadata.refresh_rate.has_value()) {
        return;
    }

    if (*metadata.refresh_rate > 0) {
        settings_->refresh_interval = *metadata.refresh_rate;
    }
}

RefreshResult TrmnlCore::refresh_screen(const ScreenRequestContext& request) {
    RefreshResult result;

    auto metadata = fetch_screen_metadata(request, &result.error_message);
    if (!metadata.has_value()) {
        return result;
    }

    result.metadata = *metadata;
    update_refresh_interval_from_server(result.metadata);

    result.image_path = download_image_if_needed(result.metadata, &result.error_message);
    if (result.image_path.empty()) {
        return result;
    }

    result.ok = true;
    return result;
}

}  // namespace trmnl
