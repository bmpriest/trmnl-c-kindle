#pragma once

#include <gio/gio.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace http_client {

struct Url {
    std::string scheme;
    std::string host;
    std::uint16_t port = 0;
    std::string target = "/";
};

struct Response {
    int status_code = 0;
    std::map<std::string, std::string> headers;
    std::string body;
};

inline std::string trim(const std::string& value) {
    std::size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start])) != 0) {
        ++start;
    }

    std::size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
        --end;
    }

    return value.substr(start, end - start);
}

inline std::string to_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

inline std::optional<Url> parse_url(const std::string& raw_url, std::string* error_message) {
    const std::size_t scheme_pos = raw_url.find("://");
    if (scheme_pos == std::string::npos) {
        if (error_message != nullptr) {
            *error_message = "URL is missing a scheme";
        }
        return std::nullopt;
    }

    Url url;
    url.scheme = to_lower(raw_url.substr(0, scheme_pos));
    if (url.scheme != "http" && url.scheme != "https") {
        if (error_message != nullptr) {
            *error_message = "Only http and https URLs are supported";
        }
        return std::nullopt;
    }

    std::size_t host_start = scheme_pos + 3;
    std::size_t path_start = raw_url.find('/', host_start);
    const std::string authority =
        path_start == std::string::npos ? raw_url.substr(host_start) : raw_url.substr(host_start, path_start - host_start);

    if (authority.empty()) {
        if (error_message != nullptr) {
            *error_message = "URL is missing a host";
        }
        return std::nullopt;
    }

    const std::size_t port_sep = authority.rfind(':');
    if (port_sep != std::string::npos && authority.find(']') == std::string::npos) {
        url.host = authority.substr(0, port_sep);
        try {
            url.port = static_cast<std::uint16_t>(std::stoul(authority.substr(port_sep + 1)));
        } catch (...) {
            if (error_message != nullptr) {
                *error_message = "URL contains an invalid port";
            }
            return std::nullopt;
        }
    } else {
        url.host = authority;
        url.port = url.scheme == "https" ? 443 : 80;
    }

    if (url.host.empty()) {
        if (error_message != nullptr) {
            *error_message = "URL is missing a host";
        }
        return std::nullopt;
    }

    url.target = path_start == std::string::npos ? "/" : raw_url.substr(path_start);
    if (url.target.empty()) {
        url.target = "/";
    }

    return url;
}

inline std::string resolve_redirect(const Url& base, const std::string& location) {
    if (location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0) {
        return location;
    }

    std::string origin = base.scheme + "://" + base.host;
    const bool using_default_port = (base.scheme == "https" && base.port == 443) || (base.scheme == "http" && base.port == 80);
    if (!using_default_port) {
        origin += ":" + std::to_string(base.port);
    }

    if (!location.empty() && location.front() == '/') {
        return origin + location;
    }

    std::string base_path = base.target;
    const std::size_t query_pos = base_path.find('?');
    if (query_pos != std::string::npos) {
        base_path = base_path.substr(0, query_pos);
    }

    const std::size_t slash_pos = base_path.rfind('/');
    const std::string directory = slash_pos == std::string::npos ? "/" : base_path.substr(0, slash_pos + 1);
    return origin + directory + location;
}

inline std::optional<Response> get(const std::string& raw_url,
                                   const std::vector<std::pair<std::string, std::string>>& request_headers,
                                   std::string* error_message,
                                   int redirect_limit = 5) {
    std::string parse_error;
    auto url = parse_url(raw_url, &parse_error);
    if (!url.has_value()) {
        if (error_message != nullptr) {
            *error_message = parse_error;
        }
        return std::nullopt;
    }

    if (redirect_limit < 0) {
        if (error_message != nullptr) {
            *error_message = "Too many redirects";
        }
        return std::nullopt;
    }

    GError* error = nullptr;
    GSocketClient* client = g_socket_client_new();
    GSocketConnection* socket = g_socket_client_connect_to_host(client, url->host.c_str(), url->port, nullptr, &error);
    if (socket == nullptr) {
        if (error_message != nullptr) {
            *error_message = error != nullptr ? error->message : "Failed to connect";
        }
        if (error != nullptr) {
            g_error_free(error);
        }
        g_object_unref(client);
        return std::nullopt;
    }

    GIOStream* stream = G_IO_STREAM(socket);
    GIOStream* tls_stream = nullptr;
    if (url->scheme == "https") {
        GSocketConnectable* identity = g_network_address_new(url->host.c_str(), url->port);
        tls_stream = g_tls_client_connection_new(stream, identity, &error);
        g_object_unref(identity);
        if (tls_stream == nullptr) {
            if (error_message != nullptr) {
                *error_message = error != nullptr ? error->message : "Failed to create TLS connection";
            }
            if (error != nullptr) {
                g_error_free(error);
            }
            g_object_unref(socket);
            g_object_unref(client);
            return std::nullopt;
        }

        auto* tls = G_TLS_CLIENT_CONNECTION(tls_stream);
        g_tls_client_connection_set_validation_flags(tls, static_cast<GTlsCertificateFlags>(0));
        if (!g_tls_connection_handshake(G_TLS_CONNECTION(tls), nullptr, &error)) {
            if (error_message != nullptr) {
                *error_message = error != nullptr ? error->message : "TLS handshake failed";
            }
            if (error != nullptr) {
                g_error_free(error);
            }
            g_object_unref(tls_stream);
            g_object_unref(socket);
            g_object_unref(client);
            return std::nullopt;
        }
        stream = tls_stream;
    }

    std::string request = "GET " + url->target + " HTTP/1.0\r\n";
    request += "Host: " + url->host + "\r\n";
    request += "Connection: close\r\n";
    for (const auto& header : request_headers) {
        request += header.first + ": " + header.second + "\r\n";
    }
    request += "\r\n";

    gsize bytes_written = 0;
    GOutputStream* output = g_io_stream_get_output_stream(stream);
    if (!g_output_stream_write_all(output, request.data(), request.size(), &bytes_written, nullptr, &error) ||
        bytes_written != request.size()) {
        if (error_message != nullptr) {
            *error_message = error != nullptr ? error->message : "Failed to write request";
        }
        if (error != nullptr) {
            g_error_free(error);
        }
        if (tls_stream != nullptr) {
            g_object_unref(tls_stream);
        }
        g_object_unref(socket);
        g_object_unref(client);
        return std::nullopt;
    }

    if (!g_output_stream_flush(output, nullptr, &error)) {
        if (error_message != nullptr) {
            *error_message = error != nullptr ? error->message : "Failed to flush request";
        }
        if (error != nullptr) {
            g_error_free(error);
        }
        if (tls_stream != nullptr) {
            g_object_unref(tls_stream);
        }
        g_object_unref(socket);
        g_object_unref(client);
        return std::nullopt;
    }

    GInputStream* input = g_io_stream_get_input_stream(stream);
    std::string raw_response;
    char buffer[8192];
    while (true) {
        const gssize bytes_read = g_input_stream_read(input, buffer, sizeof(buffer), nullptr, &error);
        if (bytes_read < 0) {
            if (error_message != nullptr) {
                *error_message = error != nullptr ? error->message : "Failed to read response";
            }
            if (error != nullptr) {
                g_error_free(error);
            }
            if (tls_stream != nullptr) {
                g_object_unref(tls_stream);
            }
            g_object_unref(socket);
            g_object_unref(client);
            return std::nullopt;
        }

        if (bytes_read == 0) {
            break;
        }

        raw_response.append(buffer, static_cast<std::size_t>(bytes_read));
    }

    g_io_stream_close(stream, nullptr, nullptr);
    if (tls_stream != nullptr) {
        g_object_unref(tls_stream);
    }
    g_object_unref(socket);
    g_object_unref(client);

    const std::size_t header_end = raw_response.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        if (error_message != nullptr) {
            *error_message = "Response did not contain HTTP headers";
        }
        return std::nullopt;
    }

    Response response;
    const std::string header_block = raw_response.substr(0, header_end);
    response.body = raw_response.substr(header_end + 4);

    std::size_t line_start = 0;
    const std::size_t status_line_end = header_block.find("\r\n");
    const std::string status_line = header_block.substr(0, status_line_end);
    const std::size_t first_space = status_line.find(' ');
    if (first_space == std::string::npos) {
        if (error_message != nullptr) {
            *error_message = "Malformed HTTP status line";
        }
        return std::nullopt;
    }

    const std::size_t second_space = status_line.find(' ', first_space + 1);
    const std::string status_text = second_space == std::string::npos
        ? status_line.substr(first_space + 1)
        : status_line.substr(first_space + 1, second_space - first_space - 1);

    try {
        response.status_code = std::stoi(status_text);
    } catch (...) {
        if (error_message != nullptr) {
            *error_message = "Invalid HTTP status code";
        }
        return std::nullopt;
    }

    line_start = status_line_end == std::string::npos ? header_block.size() : status_line_end + 2;
    while (line_start < header_block.size()) {
        const std::size_t line_end = header_block.find("\r\n", line_start);
        const std::string line = header_block.substr(line_start, line_end == std::string::npos ? std::string::npos : line_end - line_start);
        const std::size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string name = to_lower(trim(line.substr(0, colon)));
            const std::string value = trim(line.substr(colon + 1));
            response.headers[name] = value;
        }

        if (line_end == std::string::npos) {
            break;
        }
        line_start = line_end + 2;
    }

    if (response.status_code >= 300 && response.status_code < 400) {
        const auto location_it = response.headers.find("location");
        if (location_it == response.headers.end()) {
            if (error_message != nullptr) {
                *error_message = "Redirect response missing Location header";
            }
            return std::nullopt;
        }
        return get(resolve_redirect(*url, location_it->second), request_headers, error_message, redirect_limit - 1);
    }

    return response;
}

}  // namespace http_client
