#include <glib.h>

#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "trmnl_core.hpp"

namespace {

using Response = http_client::Response;

constexpr unsigned char kTinyPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
    0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0x00,
    0x00, 0x03, 0x01, 0x01, 0x00, 0xC9, 0xFE, 0x92,
    0xEF, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
    0x44, 0xAE, 0x42, 0x60, 0x82,
};

class FakeTransport final : public trmnl::HttpTransport {
public:
    struct QueuedResult {
        std::optional<Response> response;
        std::string error_message;
    };

    void enqueue_response(const std::string& url, int status_code, const std::string& body) {
        responses_[url].push_back(QueuedResult{Response{status_code, {}, body}, ""});
    }

    void enqueue_failure(const std::string& url, const std::string& error_message) {
        responses_[url].push_back(QueuedResult{std::nullopt, error_message});
    }

    std::optional<Response> get(const std::string& url,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                std::string* error_message) override {
        last_headers_[url] = headers;
        ++call_counts_[url];

        auto it = responses_.find(url);
        if (it == responses_.end() || it->second.empty()) {
            if (error_message != nullptr) {
                *error_message = "Unexpected request for " + url;
            }
            return std::nullopt;
        }

        QueuedResult next = it->second.front();
        it->second.pop_front();
        if (!next.response.has_value() && error_message != nullptr) {
            *error_message = next.error_message;
        }
        return next.response;
    }

    int call_count(const std::string& url) const {
        auto it = call_counts_.find(url);
        return it == call_counts_.end() ? 0 : it->second;
    }

    std::string header_value(const std::string& url, const std::string& name) const {
        auto it = last_headers_.find(url);
        if (it == last_headers_.end()) {
            return {};
        }
        for (const auto& header : it->second) {
            if (header.first == name) {
                return header.second;
            }
        }
        return {};
    }

private:
    std::map<std::string, std::deque<QueuedResult>> responses_;
    std::map<std::string, int> call_counts_;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> last_headers_;
};

class TempDir {
public:
    TempDir() {
        GError* error = nullptr;
        gchar* path = g_dir_make_tmp("trmnl-core-test-XXXXXX", &error);
        g_assert_no_error(error);
        path_ = path;
        g_free(path);
    }

    ~TempDir() {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

std::string png_body() {
    return std::string(reinterpret_cast<const char*>(kTinyPng), sizeof(kTinyPng));
}

void test_refresh_success_downloads_image_and_updates_interval() {
    TempDir temp_dir;
    trmnl::Settings settings;
    settings.api_key = "secret";
    settings.base_url = "https://trmnl.app";
    settings.use_server_refresh_rate = true;

    FakeTransport transport;
    const std::string metadata_url = "https://trmnl.app/api/display";
    const std::string image_url = "https://cdn.example.com/screen.png";
    transport.enqueue_response(metadata_url, 200,
                               R"({"image_url":"https://cdn.example.com/screen.png","filename":"daily","refresh_rate":123})");
    transport.enqueue_response(image_url, 200, png_body());

    trmnl::TrmnlCore core(&settings, temp_dir.path(), &transport);
    trmnl::ScreenRequestContext request{800, 600, "77"};
    trmnl::RefreshResult result = core.refresh_screen(request);

    g_assert_true(result.ok);
    g_assert_cmpint(settings.refresh_interval, ==, 123);
    g_assert_cmpstr(settings.last_image_filename.c_str(), ==, "daily.png");
    g_assert_true(std::filesystem::exists(result.image_path));
    g_assert_cmpint(transport.call_count(metadata_url), ==, 1);
    g_assert_cmpint(transport.call_count(image_url), ==, 1);
    g_assert_cmpstr(transport.header_value(metadata_url, "access-token").c_str(), ==, "secret");
    g_assert_cmpstr(transport.header_value(metadata_url, "battery-voltage").c_str(), ==, "77");
    g_assert_cmpstr(transport.header_value(metadata_url, "png-width").c_str(), ==, "800");
    g_assert_cmpstr(transport.header_value(metadata_url, "png-height").c_str(), ==, "600");
}

void test_refresh_fails_for_http_401() {
    TempDir temp_dir;
    trmnl::Settings settings;
    settings.api_key = "secret";

    FakeTransport transport;
    transport.enqueue_response("https://trmnl.app/api/display", 401, "{}");

    trmnl::TrmnlCore core(&settings, temp_dir.path(), &transport);
    trmnl::RefreshResult result = core.refresh_screen({600, 800, "50"});

    g_assert_false(result.ok);
    g_assert_cmpstr(result.error_message.c_str(), ==, "Check the configured API key.");
}

void test_refresh_fails_when_image_url_is_missing() {
    TempDir temp_dir;
    trmnl::Settings settings;
    settings.api_key = "secret";

    FakeTransport transport;
    transport.enqueue_response("https://trmnl.app/api/display", 200,
                               R"({"filename":"daily","refresh_rate":300})");

    trmnl::TrmnlCore core(&settings, temp_dir.path(), &transport);
    trmnl::RefreshResult result = core.refresh_screen({600, 800, "50"});

    g_assert_false(result.ok);
    g_assert_cmpstr(result.error_message.c_str(), ==, "TRMNL response did not include image_url.");
}

void test_refresh_uses_cached_image_when_filename_is_unchanged() {
    TempDir temp_dir;
    trmnl::Settings settings;
    settings.api_key = "secret";

    FakeTransport transport;
    const std::string metadata_url = "https://trmnl.app/api/display";
    const std::string image_url = "https://cdn.example.com/screen.png";

    transport.enqueue_response(metadata_url, 200,
                               R"({"image_url":"https://cdn.example.com/screen.png","filename":"daily"})");
    transport.enqueue_response(image_url, 200, png_body());
    transport.enqueue_response(metadata_url, 200,
                               R"({"image_url":"https://cdn.example.com/screen.png","filename":"daily"})");

    trmnl::TrmnlCore core(&settings, temp_dir.path(), &transport);
    trmnl::RefreshResult first = core.refresh_screen({600, 800, "50"});
    trmnl::RefreshResult second = core.refresh_screen({600, 800, "50"});

    g_assert_true(first.ok);
    g_assert_true(second.ok);
    g_assert_cmpint(transport.call_count(metadata_url), ==, 2);
    g_assert_cmpint(transport.call_count(image_url), ==, 1);
    g_assert_cmpstr(first.image_path.c_str(), ==, second.image_path.c_str());
}

void test_refresh_fails_without_api_key() {
    TempDir temp_dir;
    trmnl::Settings settings;

    FakeTransport transport;
    trmnl::TrmnlCore core(&settings, temp_dir.path(), &transport);
    trmnl::RefreshResult result = core.refresh_screen({600, 800, "50"});

    g_assert_false(result.ok);
    g_assert_cmpstr(result.error_message.c_str(), ==, "No API key configured. Add apikey.txt or use Settings.");
}

}  // namespace

int main(int argc, char** argv) {
    g_test_init(&argc, &argv, nullptr);

    g_test_add_func("/trmnl_core/refresh_success", test_refresh_success_downloads_image_and_updates_interval);
    g_test_add_func("/trmnl_core/http_401", test_refresh_fails_for_http_401);
    g_test_add_func("/trmnl_core/missing_image_url", test_refresh_fails_when_image_url_is_missing);
    g_test_add_func("/trmnl_core/cached_filename", test_refresh_uses_cached_image_when_filename_is_unchanged);
    g_test_add_func("/trmnl_core/no_api_key", test_refresh_fails_without_api_key);

    return g_test_run();
}
