#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "config.hpp"
#include "http_client.hpp"
#include "trmnl_core.hpp"

namespace {

struct RetryManager {
    explicit RetryManager(int max_delay_seconds)
        : max_delay_seconds_(std::max(max_delay_seconds, config::kMinimumRetryDelaySeconds)) {}

    int increment() {
        ++count_;
        return current_delay();
    }

    void reset() { count_ = 0; }

    void set_max_delay(int max_delay_seconds) {
        max_delay_seconds_ = std::max(max_delay_seconds, config::kMinimumRetryDelaySeconds);
    }

private:
    int current_delay() const {
        int delay = config::kRetryBaseDelaySeconds;
        for (int attempt = 0; attempt < count_; ++attempt) {
            if (delay >= max_delay_seconds_ / 2) {
                delay = max_delay_seconds_;
                break;
            }
            delay *= 2;
        }
        return std::min(delay, max_delay_seconds_);
    }

    int count_ = 0;
    int max_delay_seconds_ = config::kDefaultRefreshIntervalSeconds;
};

std::string trim_copy(const std::string& value) {
    return http_client::trim(value);
}

std::string read_trimmed_file(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input.is_open()) {
        return {};
    }

    std::ostringstream buffer;
    buffer << input.rdbuf();
    return trim_copy(buffer.str());
}

void invert_pixbuf_colors(GdkPixbuf* pixbuf) {
    if (pixbuf == nullptr) {
        return;
    }

    const int width = gdk_pixbuf_get_width(pixbuf);
    const int height = gdk_pixbuf_get_height(pixbuf);
    const int rowstride = gdk_pixbuf_get_rowstride(pixbuf);
    const int channels = gdk_pixbuf_get_n_channels(pixbuf);
    guchar* pixels = gdk_pixbuf_get_pixels(pixbuf);

    if (pixels == nullptr || channels < 3) {
        return;
    }

    for (int y = 0; y < height; ++y) {
        guchar* row = pixels + (y * rowstride);
        for (int x = 0; x < width; ++x) {
            guchar* pixel = row + (x * channels);
            pixel[0] = static_cast<guchar>(255 - pixel[0]);
            pixel[1] = static_cast<guchar>(255 - pixel[1]);
            pixel[2] = static_cast<guchar>(255 - pixel[2]);
        }
    }
}

class RealHttpTransport final : public trmnl::HttpTransport {
public:
    std::optional<http_client::Response> get(
        const std::string& url,
        const std::vector<std::pair<std::string, std::string>>& headers,
        std::string* error_message) override {
        return http_client::get(url, headers, error_message);
    }
};

std::string read_battery_percentage() {
    const std::filesystem::path power_supply_root("/sys/class/power_supply");
    if (!std::filesystem::exists(power_supply_root) || !std::filesystem::is_directory(power_supply_root)) {
        return "0";
    }

    for (const auto& entry : std::filesystem::directory_iterator(power_supply_root)) {
        if (!entry.is_directory()) {
            continue;
        }

        const auto candidate = entry.path() / "capacity";
        if (!std::filesystem::exists(candidate)) {
            continue;
        }

        const std::string value = read_trimmed_file(candidate);
        if (!value.empty()) {
            return value;
        }
    }

    return "0";
}

trmnl::ScreenRequestContext make_screen_request_context() {
    return trmnl::ScreenRequestContext{
        gdk_screen_width(),
        gdk_screen_height(),
        read_battery_percentage(),
    };
}

class TrmnlApp {
public:
    TrmnlApp(int argc, char** argv);
    ~TrmnlApp();

    void run();

private:
    GtkWidget* window_ = nullptr;
    GtkWidget* image_ = nullptr;
    GtkWidget* status_label_ = nullptr;
    GtkWidget* meta_label_ = nullptr;
    GtkWidget* auto_refresh_button_ = nullptr;
    GdkPixbuf* current_pixbuf_ = nullptr;
    guint refresh_timer_id_ = 0;

    trmnl::Settings settings_;
    RetryManager retry_manager_;
    std::unique_ptr<RealHttpTransport> transport_;
    std::unique_ptr<trmnl::TrmnlCore> core_;
    std::filesystem::path app_dir_;
    std::filesystem::path config_path_;
    std::filesystem::path api_key_path_;
    std::filesystem::path cache_dir_;
    std::chrono::steady_clock::time_point last_fetch_time_{};
    bool last_fetch_time_set_ = false;
    bool fetch_in_progress_ = false;

    void initialize_paths(char** argv);
    void load_settings();
    void save_settings() const;
    void build_ui();
    void load_cached_image();
    void set_status(const std::string& message) const;
    void set_meta_text(const std::string& message) const;
    void update_auto_refresh_button_label() const;

    bool should_debounce(bool skip_debounce) const;
    void mark_fetch_started();
    void schedule_next_refresh(int delay_seconds);
    void cancel_refresh_timer();
    void start_auto_refresh();
    void stop_auto_refresh();
    void toggle_auto_refresh();
    void open_settings_dialog();

    bool display_image(const std::filesystem::path& image_path, std::string* error_message);
    void handle_fetch_failure(const std::string& message);
    void perform_fetch(bool skip_debounce);

    static gboolean on_refresh_timer(gpointer data);
    static gboolean on_initial_fetch(gpointer data);
    static void on_destroy(GtkWidget*, gpointer data);
    static gboolean on_key_press(GtkWidget*, GdkEventKey* event, gpointer data);
};

TrmnlApp::TrmnlApp(int argc, char** argv)
    : retry_manager_(config::kDefaultRefreshIntervalSeconds) {
    gtk_init(&argc, &argv);
    initialize_paths(argv);
    load_settings();
    retry_manager_.set_max_delay(settings_.refresh_interval);
    transport_ = std::make_unique<RealHttpTransport>();
    core_ = std::make_unique<trmnl::TrmnlCore>(&settings_, cache_dir_, transport_.get());
    build_ui();
    load_cached_image();
}

TrmnlApp::~TrmnlApp() {
    cancel_refresh_timer();
    if (current_pixbuf_ != nullptr) {
        g_object_unref(current_pixbuf_);
        current_pixbuf_ = nullptr;
    }
    save_settings();
}

void TrmnlApp::run() {
    gtk_widget_show_all(window_);
    gtk_window_fullscreen(GTK_WINDOW(window_));
    if (settings_.auto_refresh_enabled) {
        g_idle_add(on_initial_fetch, this);
    }
    gtk_main();
}

void TrmnlApp::initialize_paths(char** argv) {
    std::filesystem::path executable = argv != nullptr && argv[0] != nullptr
        ? std::filesystem::absolute(argv[0])
        : std::filesystem::current_path() / "trmnl_display";
    if (std::filesystem::exists(executable)) {
        executable = std::filesystem::weakly_canonical(executable);
    }

    app_dir_ = executable.parent_path();
    if (app_dir_.empty()) {
        app_dir_ = std::filesystem::current_path();
    }

    config_path_ = app_dir_ / config::kConfigFileName;
    api_key_path_ = app_dir_ / config::kApiKeyFileName;
    cache_dir_ = app_dir_ / config::kCacheDirectoryName;
    std::filesystem::create_directories(cache_dir_);
}

void TrmnlApp::load_settings() {
    GKeyFile* key_file = g_key_file_new();
    GError* error = nullptr;
    if (g_key_file_load_from_file(key_file, config_path_.c_str(), G_KEY_FILE_NONE, &error) != 0) {
        if (g_key_file_has_key(key_file, "trmnl", "api_key", nullptr) != 0) {
            gchar* value = g_key_file_get_string(key_file, "trmnl", "api_key", nullptr);
            settings_.api_key = value != nullptr ? value : "";
            g_free(value);
        }
        if (g_key_file_has_key(key_file, "trmnl", "base_url", nullptr) != 0) {
            gchar* value = g_key_file_get_string(key_file, "trmnl", "base_url", nullptr);
            settings_.base_url = value != nullptr ? value : config::kDefaultBaseUrl;
            g_free(value);
        }
        if (g_key_file_has_key(key_file, "trmnl", "refresh_interval", nullptr) != 0) {
            settings_.refresh_interval = g_key_file_get_integer(key_file, "trmnl", "refresh_interval", nullptr);
        }
        if (g_key_file_has_key(key_file, "trmnl", "user_agent", nullptr) != 0) {
            gchar* value = g_key_file_get_string(key_file, "trmnl", "user_agent", nullptr);
            settings_.user_agent = value != nullptr ? value : config::kDefaultUserAgent;
            g_free(value);
        }
        if (g_key_file_has_key(key_file, "trmnl", "use_server_refresh_rate", nullptr) != 0) {
            settings_.use_server_refresh_rate =
                g_key_file_get_boolean(key_file, "trmnl", "use_server_refresh_rate", nullptr) != 0;
        }
        if (g_key_file_has_key(key_file, "trmnl", "auto_refresh_enabled", nullptr) != 0) {
            settings_.auto_refresh_enabled =
                g_key_file_get_boolean(key_file, "trmnl", "auto_refresh_enabled", nullptr) != 0;
        }
        if (g_key_file_has_key(key_file, "trmnl", "show_notifications", nullptr) != 0) {
            settings_.show_notifications =
                g_key_file_get_boolean(key_file, "trmnl", "show_notifications", nullptr) != 0;
        }
        if (g_key_file_has_key(key_file, "trmnl", "invert_image_colors", nullptr) != 0) {
            settings_.invert_image_colors =
                g_key_file_get_boolean(key_file, "trmnl", "invert_image_colors", nullptr) != 0;
        }
        if (g_key_file_has_key(key_file, "runtime", "last_image_path", nullptr) != 0) {
            gchar* value = g_key_file_get_string(key_file, "runtime", "last_image_path", nullptr);
            settings_.last_image_path = value != nullptr ? value : "";
            g_free(value);
        }
        if (g_key_file_has_key(key_file, "runtime", "last_image_filename", nullptr) != 0) {
            gchar* value = g_key_file_get_string(key_file, "runtime", "last_image_filename", nullptr);
            settings_.last_image_filename = value != nullptr ? value : "";
            g_free(value);
        }
    }

    if (error != nullptr) {
        g_error_free(error);
    }
    g_key_file_free(key_file);

    const std::string api_key_from_file = read_trimmed_file(api_key_path_);
    if (!api_key_from_file.empty()) {
        settings_.api_key = api_key_from_file;
    }

    if (settings_.refresh_interval <= 0) {
        settings_.refresh_interval = config::kDefaultRefreshIntervalSeconds;
    }
    if (settings_.base_url.empty()) {
        settings_.base_url = config::kDefaultBaseUrl;
    }
    if (settings_.user_agent.empty()) {
        settings_.user_agent = config::kDefaultUserAgent;
    }
}

void TrmnlApp::save_settings() const {
    GKeyFile* key_file = g_key_file_new();
    g_key_file_set_string(key_file, "trmnl", "api_key", settings_.api_key.c_str());
    g_key_file_set_string(key_file, "trmnl", "base_url", settings_.base_url.c_str());
    g_key_file_set_integer(key_file, "trmnl", "refresh_interval", settings_.refresh_interval);
    g_key_file_set_string(key_file, "trmnl", "user_agent", settings_.user_agent.c_str());
    g_key_file_set_boolean(key_file, "trmnl", "use_server_refresh_rate", settings_.use_server_refresh_rate);
    g_key_file_set_boolean(key_file, "trmnl", "auto_refresh_enabled", settings_.auto_refresh_enabled);
    g_key_file_set_boolean(key_file, "trmnl", "show_notifications", settings_.show_notifications);
    g_key_file_set_boolean(key_file, "trmnl", "invert_image_colors", settings_.invert_image_colors);
    g_key_file_set_string(key_file, "runtime", "last_image_path", settings_.last_image_path.c_str());
    g_key_file_set_string(key_file, "runtime", "last_image_filename", settings_.last_image_filename.c_str());

    gsize data_size = 0;
    GError* error = nullptr;
    gchar* data = g_key_file_to_data(key_file, &data_size, &error);
    if (data != nullptr) {
        g_file_set_contents(config_path_.c_str(), data, static_cast<gssize>(data_size), &error);
        g_free(data);
    }

    if (error != nullptr) {
        g_error_free(error);
    }
    g_key_file_free(key_file);
}

void TrmnlApp::build_ui() {
    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_), config::kWindowTitle);
    gtk_window_set_default_size(GTK_WINDOW(window_), gdk_screen_width(), gdk_screen_height());
    gtk_window_set_position(GTK_WINDOW(window_), GTK_WIN_POS_CENTER);
    gtk_container_set_border_width(GTK_CONTAINER(window_), 8);
    gtk_widget_add_events(window_, GDK_KEY_PRESS_MASK);
    g_signal_connect(window_, "destroy", G_CALLBACK(on_destroy), this);
    g_signal_connect(window_, "key-press-event", G_CALLBACK(on_key_press), this);

    GtkWidget* root = gtk_vbox_new(FALSE, 8);
    gtk_container_add(GTK_CONTAINER(window_), root);

    GtkWidget* frame = gtk_frame_new(nullptr);
    gtk_box_pack_start(GTK_BOX(root), frame, TRUE, TRUE, 0);

    GtkWidget* alignment = gtk_alignment_new(0.5, 0.5, 1.0, 1.0);
    gtk_container_add(GTK_CONTAINER(frame), alignment);

    image_ = gtk_image_new();
    gtk_container_add(GTK_CONTAINER(alignment), image_);

    GtkWidget* footer = gtk_hbox_new(FALSE, 6);
    gtk_box_pack_start(GTK_BOX(root), footer, FALSE, FALSE, 0);

    GtkWidget* refresh_button = gtk_button_new_with_label("Refresh");
    g_signal_connect_swapped(refresh_button, "clicked", G_CALLBACK(+[](TrmnlApp* self) {
        self->perform_fetch(true);
    }), this);
    gtk_box_pack_start(GTK_BOX(footer), refresh_button, FALSE, FALSE, 0);

    auto_refresh_button_ = gtk_button_new_with_label("");
    g_signal_connect_swapped(auto_refresh_button_, "clicked", G_CALLBACK(+[](TrmnlApp* self) {
        self->toggle_auto_refresh();
    }), this);
    gtk_box_pack_start(GTK_BOX(footer), auto_refresh_button_, FALSE, FALSE, 0);

    GtkWidget* settings_button = gtk_button_new_with_label("Settings");
    g_signal_connect_swapped(settings_button, "clicked", G_CALLBACK(+[](TrmnlApp* self) {
        self->open_settings_dialog();
    }), this);
    gtk_box_pack_start(GTK_BOX(footer), settings_button, FALSE, FALSE, 0);

    GtkWidget* quit_button = gtk_button_new_with_label("Quit");
    g_signal_connect_swapped(quit_button, "clicked", G_CALLBACK(gtk_main_quit), nullptr);
    gtk_box_pack_start(GTK_BOX(footer), quit_button, FALSE, FALSE, 0);

    GtkWidget* labels = gtk_vbox_new(FALSE, 2);
    gtk_box_pack_start(GTK_BOX(footer), labels, TRUE, TRUE, 0);

    status_label_ = gtk_label_new("Waiting for the first update.");
    gtk_misc_set_alignment(GTK_MISC(status_label_), 0.0f, 0.5f);
    gtk_label_set_line_wrap(GTK_LABEL(status_label_), TRUE);
    gtk_box_pack_start(GTK_BOX(labels), status_label_, FALSE, FALSE, 0);

    meta_label_ = gtk_label_new("");
    gtk_misc_set_alignment(GTK_MISC(meta_label_), 0.0f, 0.5f);
    gtk_label_set_line_wrap(GTK_LABEL(meta_label_), TRUE);
    gtk_box_pack_start(GTK_BOX(labels), meta_label_, FALSE, FALSE, 0);

    update_auto_refresh_button_label();
    set_meta_text("Shortcuts: R refresh, A toggle auto-refresh, S settings, Q quit.");
}

void TrmnlApp::load_cached_image() {
    if (settings_.last_image_path.empty()) {
        return;
    }

    const std::filesystem::path image_path(settings_.last_image_path);
    if (!std::filesystem::exists(image_path)) {
        return;
    }

    std::string error_message;
    if (display_image(image_path, &error_message)) {
        set_status("Loaded cached image from disk.");
    }
}

void TrmnlApp::set_status(const std::string& message) const {
    gtk_label_set_text(GTK_LABEL(status_label_), message.c_str());
}

void TrmnlApp::set_meta_text(const std::string& message) const {
    gtk_label_set_text(GTK_LABEL(meta_label_), message.c_str());
}

void TrmnlApp::update_auto_refresh_button_label() const {
    gtk_button_set_label(GTK_BUTTON(auto_refresh_button_),
                         settings_.auto_refresh_enabled ? "Stop Auto" : "Start Auto");
}

bool TrmnlApp::should_debounce(bool skip_debounce) const {
    if (skip_debounce || !last_fetch_time_set_) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_fetch_time_).count();
    return elapsed <= config::kDebounceSeconds;
}

void TrmnlApp::mark_fetch_started() {
    last_fetch_time_ = std::chrono::steady_clock::now();
    last_fetch_time_set_ = true;
}

void TrmnlApp::schedule_next_refresh(int delay_seconds) {
    if (!settings_.auto_refresh_enabled) {
        return;
    }

    cancel_refresh_timer();
    refresh_timer_id_ = g_timeout_add_seconds(
        std::max(1, delay_seconds),
        on_refresh_timer,
        this);
}

void TrmnlApp::cancel_refresh_timer() {
    if (refresh_timer_id_ != 0) {
        g_source_remove(refresh_timer_id_);
        refresh_timer_id_ = 0;
    }
}

void TrmnlApp::start_auto_refresh() {
    settings_.auto_refresh_enabled = true;
    update_auto_refresh_button_label();
    save_settings();
    perform_fetch(false);
}

void TrmnlApp::stop_auto_refresh() {
    settings_.auto_refresh_enabled = false;
    cancel_refresh_timer();
    update_auto_refresh_button_label();
    save_settings();
    set_status("Auto-refresh disabled.");
}

void TrmnlApp::toggle_auto_refresh() {
    if (settings_.auto_refresh_enabled) {
        stop_auto_refresh();
    } else {
        start_auto_refresh();
    }
}

void TrmnlApp::open_settings_dialog() {
    GtkWidget* dialog = gtk_dialog_new_with_buttons(
        config::kSettingsDialogTitle,
        GTK_WINDOW(window_),
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        GTK_STOCK_CANCEL,
        GTK_RESPONSE_CANCEL,
        GTK_STOCK_SAVE,
        GTK_RESPONSE_ACCEPT,
        nullptr);

    GtkWidget* content = GTK_DIALOG(dialog)->vbox;
    GtkWidget* table = gtk_table_new(6, 2, FALSE);
    gtk_container_set_border_width(GTK_CONTAINER(table), 8);
    gtk_table_set_row_spacings(GTK_TABLE(table), 6);
    gtk_table_set_col_spacings(GTK_TABLE(table), 6);
    gtk_box_pack_start(GTK_BOX(content), table, FALSE, FALSE, 0);

    GtkWidget* api_label = gtk_label_new("API Key");
    gtk_misc_set_alignment(GTK_MISC(api_label), 0.0f, 0.5f);
    gtk_table_attach(GTK_TABLE(table), api_label, 0, 1, 0, 1, GTK_FILL, GTK_FILL, 0, 0);
    GtkWidget* api_entry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(api_entry), FALSE);
    gtk_entry_set_text(GTK_ENTRY(api_entry), settings_.api_key.c_str());
    gtk_table_attach(GTK_TABLE(table), api_entry, 1, 2, 0, 1,
                     static_cast<GtkAttachOptions>(GTK_EXPAND | GTK_FILL),
                     GTK_FILL, 0, 0);

    GtkWidget* base_url_label = gtk_label_new("Base URL");
    gtk_misc_set_alignment(GTK_MISC(base_url_label), 0.0f, 0.5f);
    gtk_table_attach(GTK_TABLE(table), base_url_label, 0, 1, 1, 2, GTK_FILL, GTK_FILL, 0, 0);
    GtkWidget* base_url_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(base_url_entry), settings_.base_url.c_str());
    gtk_table_attach(GTK_TABLE(table), base_url_entry, 1, 2, 1, 2,
                     static_cast<GtkAttachOptions>(GTK_EXPAND | GTK_FILL),
                     GTK_FILL, 0, 0);

    GtkWidget* interval_label = gtk_label_new("Refresh (seconds)");
    gtk_misc_set_alignment(GTK_MISC(interval_label), 0.0f, 0.5f);
    gtk_table_attach(GTK_TABLE(table), interval_label, 0, 1, 2, 3, GTK_FILL, GTK_FILL, 0, 0);
    GtkWidget* interval_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(interval_entry), std::to_string(settings_.refresh_interval).c_str());
    gtk_table_attach(GTK_TABLE(table), interval_entry, 1, 2, 2, 3,
                     static_cast<GtkAttachOptions>(GTK_EXPAND | GTK_FILL),
                     GTK_FILL, 0, 0);

    GtkWidget* server_rate_toggle = gtk_check_button_new_with_label("Use server refresh rate");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(server_rate_toggle), settings_.use_server_refresh_rate ? TRUE : FALSE);
    gtk_table_attach(GTK_TABLE(table), server_rate_toggle, 0, 2, 3, 4, GTK_FILL, GTK_FILL, 0, 0);

    GtkWidget* auto_refresh_toggle = gtk_check_button_new_with_label("Enable auto-refresh on launch");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(auto_refresh_toggle), settings_.auto_refresh_enabled ? TRUE : FALSE);
    gtk_table_attach(GTK_TABLE(table), auto_refresh_toggle, 0, 2, 4, 5, GTK_FILL, GTK_FILL, 0, 0);

    GtkWidget* invert_image_toggle = gtk_check_button_new_with_label("Invert downloaded image colors");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(invert_image_toggle), settings_.invert_image_colors ? TRUE : FALSE);
    gtk_table_attach(GTK_TABLE(table), invert_image_toggle, 0, 2, 5, 6, GTK_FILL, GTK_FILL, 0, 0);

    gtk_widget_show_all(dialog);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        settings_.api_key = trim_copy(gtk_entry_get_text(GTK_ENTRY(api_entry)));
        settings_.base_url = trim_copy(gtk_entry_get_text(GTK_ENTRY(base_url_entry)));
        settings_.use_server_refresh_rate =
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(server_rate_toggle)) != 0;

        const std::string interval_text = trim_copy(gtk_entry_get_text(GTK_ENTRY(interval_entry)));
        try {
            settings_.refresh_interval = std::max(1, std::stoi(interval_text));
        } catch (...) {
            settings_.refresh_interval = config::kDefaultRefreshIntervalSeconds;
        }

        settings_.auto_refresh_enabled =
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(auto_refresh_toggle)) != 0;
        settings_.invert_image_colors =
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(invert_image_toggle)) != 0;
        retry_manager_.set_max_delay(settings_.refresh_interval);
        update_auto_refresh_button_label();
        save_settings();
        set_status("Settings saved.");

        if (settings_.auto_refresh_enabled) {
            schedule_next_refresh(settings_.refresh_interval);
        } else {
            cancel_refresh_timer();
        }
    }

    gtk_widget_destroy(dialog);
}

bool TrmnlApp::display_image(const std::filesystem::path& image_path, std::string* error_message) {
    GError* error = nullptr;
    GdkPixbuf* pixbuf = gdk_pixbuf_new_from_file(image_path.c_str(), &error);
    if (pixbuf == nullptr) {
        if (error_message != nullptr) {
            *error_message = error != nullptr ? error->message : "Failed to decode PNG.";
        }
        if (error != nullptr) {
            g_error_free(error);
        }
        return false;
    }

    const int screen_width = std::max(1, gdk_screen_width() - 24);
    const int screen_height = std::max(1, gdk_screen_height() - 96);
    const int image_width = gdk_pixbuf_get_width(pixbuf);
    const int image_height = gdk_pixbuf_get_height(pixbuf);

    const double scale = std::min(
        static_cast<double>(screen_width) / static_cast<double>(image_width),
        static_cast<double>(screen_height) / static_cast<double>(image_height));
    const int target_width = std::max(1, static_cast<int>(image_width * scale));
    const int target_height = std::max(1, static_cast<int>(image_height * scale));

    GdkPixbuf* scaled = pixbuf;
    if (target_width != image_width || target_height != image_height) {
        scaled = gdk_pixbuf_scale_simple(pixbuf, target_width, target_height, GDK_INTERP_BILINEAR);
        g_object_unref(pixbuf);
        if (scaled == nullptr) {
            if (error_message != nullptr) {
                *error_message = "Failed to scale the PNG for display.";
            }
            return false;
        }
    }

    if (settings_.invert_image_colors) {
        invert_pixbuf_colors(scaled);
    }

    gtk_image_set_from_pixbuf(GTK_IMAGE(image_), scaled);
    if (current_pixbuf_ != nullptr) {
        g_object_unref(current_pixbuf_);
        current_pixbuf_ = nullptr;
    }
    current_pixbuf_ = scaled;
    return true;
}

void TrmnlApp::handle_fetch_failure(const std::string& message) {
    const int retry_delay = retry_manager_.increment();
    set_status("Update failed: " + message);
    set_meta_text("Retrying in " + std::to_string(retry_delay) + " seconds.");
    if (settings_.auto_refresh_enabled) {
        schedule_next_refresh(retry_delay);
    }
}

void TrmnlApp::perform_fetch(bool skip_debounce) {
    if (fetch_in_progress_) {
        return;
    }

    if (should_debounce(skip_debounce)) {
        set_status("Fetch skipped to avoid rapid duplicate requests.");
        return;
    }

    fetch_in_progress_ = true;
    cancel_refresh_timer();
    mark_fetch_started();

    set_status("Refreshing screen...");
    trmnl::RefreshResult result = core_->refresh_screen(make_screen_request_context());
    if (!result.ok) {
        fetch_in_progress_ = false;
        handle_fetch_failure(result.error_message.empty() ? "Unknown metadata error." : result.error_message);
        return;
    }

    retry_manager_.set_max_delay(settings_.refresh_interval);

    set_status("Rendering screen image...");
    std::string error_message;
    if (!display_image(result.image_path, &error_message)) {
        fetch_in_progress_ = false;
        handle_fetch_failure(error_message.empty() ? "Image render failed." : error_message);
        return;
    }

    retry_manager_.reset();
    fetch_in_progress_ = false;
    set_status("Screen updated successfully.");
    set_meta_text("File: " + result.metadata.filename + " | Next refresh: " + std::to_string(settings_.refresh_interval) + " seconds");
    save_settings();

    if (settings_.auto_refresh_enabled) {
        schedule_next_refresh(settings_.refresh_interval);
    }
}

gboolean TrmnlApp::on_refresh_timer(gpointer data) {
    auto* self = static_cast<TrmnlApp*>(data);
    if (self == nullptr) {
        return FALSE;
    }

    self->refresh_timer_id_ = 0;
    self->perform_fetch(false);
    return FALSE;
}

gboolean TrmnlApp::on_initial_fetch(gpointer data) {
    auto* self = static_cast<TrmnlApp*>(data);
    if (self == nullptr) {
        return FALSE;
    }

    self->perform_fetch(false);
    return FALSE;
}

void TrmnlApp::on_destroy(GtkWidget*, gpointer) {
    gtk_main_quit();
}

gboolean TrmnlApp::on_key_press(GtkWidget*, GdkEventKey* event, gpointer data) {
    auto* self = static_cast<TrmnlApp*>(data);
    if (self == nullptr || event == nullptr) {
        return FALSE;
    }

    switch (event->keyval) {
    case GDK_KEY_r:
    case GDK_KEY_R:
    case GDK_KEY_F5:
        self->perform_fetch(true);
        return TRUE;
    case GDK_KEY_a:
    case GDK_KEY_A:
        self->toggle_auto_refresh();
        return TRUE;
    case GDK_KEY_s:
    case GDK_KEY_S:
        self->open_settings_dialog();
        return TRUE;
    case GDK_KEY_q:
    case GDK_KEY_Q:
    case GDK_KEY_Escape:
        gtk_main_quit();
        return TRUE;
    default:
        return FALSE;
    }
}

}  // namespace

int main(int argc, char** argv) {
    TrmnlApp app(argc, argv);
    app.run();
    return 0;
}
