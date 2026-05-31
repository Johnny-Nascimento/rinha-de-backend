#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

namespace {

constexpr std::size_t kDimensions = 14;
constexpr std::size_t kNeighbors = 5;
constexpr std::array<char, 8> kMagic{'R', 'I', 'N', 'H', 'A', '0', '9', '\0'};
constexpr double kFixedPointScale = 10000.0;
constexpr std::size_t kClusterCount = 2048;
constexpr std::array<std::uint8_t, kDimensions> kMortonPermutation{
    {0, 7, 2, 8, 13, 5, 6, 3, 4, 12, 1, 9, 10, 11}};

struct Reference {
    std::array<std::int16_t, kDimensions> vector{};
    std::uint8_t fraud{};
};

struct IndexHeader {
    std::array<char, 8> magic{};
    std::uint64_t count{};
    std::uint64_t cluster_count{};
};

struct Cluster {
    std::uint64_t begin{};
    std::uint64_t end{};
    std::array<std::int16_t, kDimensions> centroid{};
    std::array<std::int16_t, kDimensions> minimums{};
    std::array<std::int16_t, kDimensions> maximums{};
};

struct Index {
    std::vector<Reference> references;
    std::vector<Cluster> clusters;
};

struct CandidateCluster {
    std::uint64_t lower_bound{};
    std::uint16_t index{};
};

struct Config {
    double max_amount = 10000.0;
    double max_installments = 12.0;
    double amount_vs_avg_ratio = 10.0;
    double max_minutes = 1440.0;
    double max_km = 1000.0;
    double max_tx_count_24h = 20.0;
    double max_merchant_avg_amount = 10000.0;
};

struct Transaction {
    double amount{};
    double installments{};
    std::string_view requested_at;
    double customer_avg_amount{};
    double tx_count_24h{};
    std::array<std::string_view, 8> known_merchants;
    std::vector<std::string_view> extra_known_merchants;
    std::uint8_t known_merchant_count{};
    std::string_view merchant_id;
    int merchant_mcc{};
    double merchant_avg_amount{};
    bool is_online{};
    bool card_present{};
    double km_from_home{};
    bool has_last_transaction{};
    std::string_view last_timestamp;
    double km_from_current{};
};

double clamp01(double value) {
    return std::clamp(value, 0.0, 1.0);
}

double scale_query(double value) {
    return (value < 0.0 ? -1.0 : clamp01(value)) * kFixedPointScale;
}

std::int16_t encode_reference(double value) {
    return static_cast<std::int16_t>(std::lround(scale_query(value)));
}

class Json {
public:
    explicit Json(std::string_view input) : input_(input) {}

    void expect(char value) {
        skip_ws();
        if (position_ >= input_.size() || input_[position_] != value) {
            throw std::runtime_error(std::string("expected '") + value + "'");
        }
        ++position_;
    }

    bool consume(char value) {
        skip_ws();
        if (position_ < input_.size() && input_[position_] == value) {
            ++position_;
            return true;
        }
        return false;
    }

    std::string_view view_string() {
        skip_ws();
        expect('"');
        const std::size_t begin = position_;
        while (input_[position_] != '"') {
            if (input_[position_] == '\\') throw std::runtime_error("escaped JSON string");
            ++position_;
        }
        const std::size_t end = position_++;
        return input_.substr(begin, end - begin);
    }

    std::string_view key() {
        skip_ws();
        expect('"');
        const std::size_t begin = position_;
        while (input_[position_] != '"') {
            if (input_[position_] == '\\') throw std::runtime_error("escaped JSON key");
            ++position_;
        }
        const std::size_t end = position_++;
        return input_.substr(begin, end - begin);
    }

    double number() {
        skip_ws();
        const char* begin = input_.data() + position_;
        char* end = nullptr;
        const double result = std::strtod(begin, &end);
        if (end == begin) {
            throw std::runtime_error("expected JSON number");
        }
        position_ = static_cast<std::size_t>(end - input_.data());
        return result;
    }

    bool boolean() {
        skip_ws();
        if (input_.substr(position_, 4) == "true") {
            position_ += 4;
            return true;
        }
        if (input_.substr(position_, 5) == "false") {
            position_ += 5;
            return false;
        }
        throw std::runtime_error("expected JSON boolean");
    }

    bool null() {
        skip_ws();
        if (input_.substr(position_, 4) == "null") {
            position_ += 4;
            return true;
        }
        return false;
    }

    void skip_value() {
        skip_ws();
        if (position_ >= input_.size()) throw std::runtime_error("missing JSON value");
        if (input_[position_] == '"') {
            view_string();
        } else if (input_[position_] == '{') {
            expect('{');
            if (consume('}')) return;
            do {
                key();
                expect(':');
                skip_value();
            } while (consume(','));
            expect('}');
        } else if (input_[position_] == '[') {
            expect('[');
            if (consume(']')) return;
            do {
                skip_value();
            } while (consume(','));
            expect(']');
        } else if (!null()) {
            if (input_.substr(position_, 4) == "true" || input_.substr(position_, 5) == "false") {
                boolean();
            } else {
                number();
            }
        }
    }

private:
    void skip_ws() {
        while (position_ < input_.size() &&
               (input_[position_] == ' ' || input_[position_] == '\n' ||
                input_[position_] == '\r' || input_[position_] == '\t')) {
            ++position_;
        }
    }

    std::string_view input_;
    std::size_t position_{};
};

template <typename Handler>
void parse_object(Json& json, Handler&& handler) {
    json.expect('{');
    if (json.consume('}')) return;
    do {
        const std::string_view key = json.key();
        json.expect(':');
        handler(key);
    } while (json.consume(','));
    json.expect('}');
}

Transaction parse_transaction(std::string_view body) {
    Json json(body);
    Transaction tx;
    parse_object(json, [&](const std::string_view root_key) {
        if (root_key == "transaction") {
            parse_object(json, [&](const std::string_view key) {
                if (key == "amount") tx.amount = json.number();
                else if (key == "installments") tx.installments = json.number();
                else if (key == "requested_at") tx.requested_at = json.view_string();
                else json.skip_value();
            });
        } else if (root_key == "customer") {
            parse_object(json, [&](const std::string_view key) {
                if (key == "avg_amount") tx.customer_avg_amount = json.number();
                else if (key == "tx_count_24h") tx.tx_count_24h = json.number();
                else if (key == "known_merchants") {
                    json.expect('[');
                    if (!json.consume(']')) {
                        do {
                            const auto merchant = json.view_string();
                            if (tx.known_merchant_count < tx.known_merchants.size()) {
                                tx.known_merchants[tx.known_merchant_count++] = merchant;
                            } else {
                                tx.extra_known_merchants.push_back(merchant);
                            }
                        }
                        while (json.consume(','));
                        json.expect(']');
                    }
                } else json.skip_value();
            });
        } else if (root_key == "merchant") {
            parse_object(json, [&](const std::string_view key) {
                if (key == "id") tx.merchant_id = json.view_string();
                else if (key == "mcc") {
                    const auto mcc = json.view_string();
                    tx.merchant_mcc =
                        (mcc[0] - '0') * 1000 + (mcc[1] - '0') * 100 +
                        (mcc[2] - '0') * 10 + mcc[3] - '0';
                }
                else if (key == "avg_amount") tx.merchant_avg_amount = json.number();
                else json.skip_value();
            });
        } else if (root_key == "terminal") {
            parse_object(json, [&](const std::string_view key) {
                if (key == "is_online") tx.is_online = json.boolean();
                else if (key == "card_present") tx.card_present = json.boolean();
                else if (key == "km_from_home") tx.km_from_home = json.number();
                else json.skip_value();
            });
        } else if (root_key == "last_transaction") {
            if (json.null()) return;
            tx.has_last_transaction = true;
            parse_object(json, [&](const std::string_view key) {
                if (key == "timestamp") tx.last_timestamp = json.view_string();
                else if (key == "km_from_current") tx.km_from_current = json.number();
                else json.skip_value();
            });
        } else {
            json.skip_value();
        }
    });
    return tx;
}

struct Timestamp {
    std::int64_t seconds;
    int hour;
    int weekday;
};

int digits(std::string_view value, std::size_t position) {
    return (value[position] - '0') * 10 + value[position + 1] - '0';
}

Timestamp parse_timestamp(std::string_view value) {
    const int year = digits(value, 0) * 100 + digits(value, 2);
    const int month = digits(value, 5);
    const int day = digits(value, 8);
    const int hour = digits(value, 11);
    const int minute = digits(value, 14);
    const int second = digits(value, 17);
    const int adjusted_year = year - (month <= 2);
    const int era = adjusted_year / 400;
    const unsigned year_of_era = static_cast<unsigned>(adjusted_year - era * 400);
    const unsigned day_of_year =
        (153 * static_cast<unsigned>(month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned day_of_era =
        year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    const std::int64_t days = static_cast<std::int64_t>(era) * 146097 + day_of_era - 719468;
    return {days * 86400 + hour * 3600 + minute * 60 + second, hour,
            static_cast<int>((days + 3) % 7)};
}

std::array<std::int16_t, kDimensions> vectorize(
    const Transaction& tx,
    const Config& config,
    const std::unordered_map<int, double>& mcc_risk) {
    const auto requested_at = parse_timestamp(tx.requested_at);
    const bool unknown_merchant =
        std::find(tx.known_merchants.begin(),
                  tx.known_merchants.begin() + tx.known_merchant_count,
                  tx.merchant_id) == tx.known_merchants.begin() + tx.known_merchant_count &&
        std::find(tx.extra_known_merchants.begin(), tx.extra_known_merchants.end(),
                  tx.merchant_id) == tx.extra_known_merchants.end();
    const auto risk = mcc_risk.find(tx.merchant_mcc);

    double minutes_since_last = -1.0;
    double km_from_last = -1.0;
    if (tx.has_last_transaction) {
        const auto last_at = parse_timestamp(tx.last_timestamp);
        minutes_since_last =
            clamp01(static_cast<double>(requested_at.seconds - last_at.seconds) /
                    (60.0 * config.max_minutes));
        km_from_last = clamp01(tx.km_from_current / config.max_km);
    }
    const double amount_vs_avg =
        tx.customer_avg_amount > 0.0
            ? clamp01((tx.amount / tx.customer_avg_amount) / config.amount_vs_avg_ratio)
            : 1.0;

    return {
        encode_reference(tx.amount / config.max_amount),
        encode_reference(tx.installments / config.max_installments),
        encode_reference(amount_vs_avg),
        encode_reference(static_cast<double>(requested_at.hour) / 23.0),
        encode_reference(static_cast<double>(requested_at.weekday) / 6.0),
        encode_reference(minutes_since_last),
        encode_reference(km_from_last),
        encode_reference(tx.km_from_home / config.max_km),
        encode_reference(tx.tx_count_24h / config.max_tx_count_24h),
        encode_reference(tx.is_online ? 1.0 : 0.0),
        encode_reference(tx.card_present ? 1.0 : 0.0),
        encode_reference(unknown_merchant ? 1.0 : 0.0),
        encode_reference(risk == mcc_risk.end() ? 0.5 : risk->second),
        encode_reference(tx.merchant_avg_amount / config.max_merchant_avg_amount),
    };
}

std::string read_file(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("cannot read " + path);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::unordered_map<std::string, double> read_number_map(const std::string& path) {
    const std::string content = read_file(path);
    Json json(content);
    std::unordered_map<std::string, double> values;
    parse_object(json, [&](const std::string_view key) { values[std::string(key)] = json.number(); });
    return values;
}

std::unordered_map<int, double> load_mcc_risk(const std::string& path) {
    const auto source = read_number_map(path);
    std::unordered_map<int, double> values;
    values.reserve(source.size());
    for (const auto& [key, value] : source) values[std::stoi(key)] = value;
    return values;
}

Config load_config(const std::string& path) {
    const auto values = read_number_map(path);
    Config config;
    auto set = [&](const char* key, double& target) {
        if (const auto item = values.find(key); item != values.end()) target = item->second;
    };
    set("max_amount", config.max_amount);
    set("max_installments", config.max_installments);
    set("amount_vs_avg_ratio", config.amount_vs_avg_ratio);
    set("max_minutes", config.max_minutes);
    set("max_km", config.max_km);
    set("max_tx_count_24h", config.max_tx_count_24h);
    set("max_merchant_avg_amount", config.max_merchant_avg_amount);
    return config;
}

Index load_index(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    IndexHeader header;
    stream.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!stream || header.magic != kMagic) throw std::runtime_error("invalid index " + path);
    Index index;
    index.clusters.resize(header.cluster_count);
    stream.read(reinterpret_cast<char*>(index.clusters.data()),
                static_cast<std::streamsize>(index.clusters.size() * sizeof(Cluster)));
    index.references.resize(header.count);
    stream.read(reinterpret_cast<char*>(index.references.data()),
                static_cast<std::streamsize>(index.references.size() * sizeof(Reference)));
    if (!stream) throw std::runtime_error("truncated index " + path);
    return index;
}

inline void insert_neighbor(std::array<std::uint64_t, kNeighbors>& best_distances,
                     std::array<std::uint32_t, kNeighbors>& best_indices,
                     std::array<std::uint8_t, kNeighbors>& best_labels,
                     std::uint64_t distance,
                     std::uint32_t index,
                     std::uint8_t label) {
    if (distance > best_distances.back() ||
        (distance == best_distances.back() && index >= best_indices.back())) {
        return;
    }
    std::size_t position = kNeighbors - 1;
    while (position > 0 &&
           (distance < best_distances[position - 1] ||
            (distance == best_distances[position - 1] &&
             index < best_indices[position - 1]))) {
        best_distances[position] = best_distances[position - 1];
        best_indices[position] = best_indices[position - 1];
        best_labels[position] = best_labels[position - 1];
        --position;
    }
    best_distances[position] = distance;
    best_indices[position] = index;
    best_labels[position] = label;
}

int count_frauds(const std::array<std::uint8_t, kNeighbors>& best_labels) {
    return std::count(best_labels.begin(), best_labels.end(), static_cast<std::uint8_t>(1));
}

inline std::uint64_t squared_distance(const std::array<std::int16_t, kDimensions>& left,
                                      const std::array<std::int16_t, kDimensions>& right) {
    std::uint64_t distance = 0;
    for (std::size_t dimension = 0; dimension < kDimensions; ++dimension) {
        const auto delta = static_cast<std::int64_t>(left[dimension]) - right[dimension];
        distance += static_cast<std::uint64_t>(delta * delta);
    }
    return distance;
}

inline std::uint64_t cluster_lower_bound(
    const Cluster& cluster,
    const std::array<std::int16_t, kDimensions>& query) {
    std::uint64_t distance = 0;
    for (std::size_t dimension = 0; dimension < kDimensions; ++dimension) {
        std::int64_t delta = 0;
        if (query[dimension] < cluster.minimums[dimension]) {
            delta = static_cast<std::int64_t>(cluster.minimums[dimension]) - query[dimension];
        } else if (query[dimension] > cluster.maximums[dimension]) {
            delta = static_cast<std::int64_t>(query[dimension]) - cluster.maximums[dimension];
        }
        distance += static_cast<std::uint64_t>(delta * delta);
    }
    return distance;
}

void scan_cluster(const Index& index,
                 const Cluster& cluster,
                 const std::array<std::int16_t, kDimensions>& query,
                 std::array<std::uint64_t, kNeighbors>& best_distances,
                 std::array<std::uint32_t, kNeighbors>& best_indices,
                 std::array<std::uint8_t, kNeighbors>& best_labels) {
    for (std::size_t reference_index = cluster.begin; reference_index < cluster.end;
         ++reference_index) {
        const auto& reference = index.references[reference_index];
        insert_neighbor(best_distances, best_indices, best_labels,
                        squared_distance(reference.vector, query),
                        static_cast<std::uint32_t>(reference_index), reference.fraud);
    }
}

int score_ivf_exact(const Index& index,
                    const std::array<std::int16_t, kDimensions>& query) {
    std::array<std::uint64_t, kNeighbors> best_distances{};
    std::array<std::uint32_t, kNeighbors> best_indices{};
    std::array<std::uint8_t, kNeighbors> best_labels{};
    best_distances.fill(std::numeric_limits<std::uint64_t>::max());
    best_indices.fill(std::numeric_limits<std::uint32_t>::max());

    std::array<CandidateCluster, kClusterCount> candidates;
    std::uint64_t nearest_distance = std::numeric_limits<std::uint64_t>::max();
    std::uint16_t nearest = 0;
    const auto cluster_count = static_cast<std::uint16_t>(index.clusters.size());
    for (std::uint16_t cluster_index = 0; cluster_index < cluster_count; ++cluster_index) {
        const auto& cluster = index.clusters[cluster_index];
        candidates[cluster_index] = {cluster_lower_bound(cluster, query), cluster_index};
        const auto centroid_distance = squared_distance(cluster.centroid, query);
        if (centroid_distance < nearest_distance) {
            nearest_distance = centroid_distance;
            nearest = cluster_index;
        }
    }
    scan_cluster(index, index.clusters[nearest], query, best_distances, best_indices, best_labels);
    candidates[nearest].lower_bound = std::numeric_limits<std::uint64_t>::max();
    std::sort(candidates.begin(), candidates.begin() + cluster_count,
              [](const auto& left, const auto& right) {
                  return left.lower_bound < right.lower_bound;
              });
    for (std::uint16_t position = 0; position < cluster_count; ++position) {
        const auto [lower_bound, cluster_index] = candidates[position];
        // A bounding box only prunes a cluster when it provably cannot improve the top 5.
        if (lower_bound > best_distances.back()) break;
        scan_cluster(index, index.clusters[cluster_index], query, best_distances, best_indices,
                     best_labels);
    }
    return count_frauds(best_labels);
}

template <typename Vector>
std::uint64_t projection_key(const Vector& vector) {
    std::array<std::uint16_t, kDimensions> coordinates{};
    for (std::size_t dimension = 0; dimension < kDimensions; ++dimension) {
        coordinates[dimension] = static_cast<std::uint16_t>(
            std::clamp(static_cast<int>(std::lround(vector[dimension] + kFixedPointScale)), 0,
                       20000));
    }
    std::uint64_t key = 0;
    std::size_t key_bits = 0;
    for (int bit = 14; bit >= 0 && key_bits < 63; --bit) {
        for (const auto dimension : kMortonPermutation) {
            if (key_bits == 63) break;
            key = (key << 1) | ((coordinates[dimension] >> bit) & 1U);
            ++key_bits;
        }
    }
    return key;
}

std::string response(int status, std::string_view body) {
    const std::string status_text = status == 200 ? "200 OK" : "400 Bad Request";
    return "HTTP/1.1 " + status_text +
           "\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + std::string(body);
}

std::string receive_request(int client) {
    std::string request;
    request.reserve(2048);
    std::array<char, 8192> buffer{};
    std::size_t expected_size = std::numeric_limits<std::size_t>::max();
    while (request.size() < expected_size) {
        const auto count = recv(client, buffer.data(), buffer.size(), 0);
        if (count <= 0) break;
        request.append(buffer.data(), static_cast<std::size_t>(count));
        const auto headers_end = request.find("\r\n\r\n");
        if (headers_end == std::string::npos) continue;
        auto length_position = request.find("Content-Length:");
        if (length_position == std::string::npos) {
            length_position = request.find("content-length:");
        }
        std::size_t content_length = 0;
        if (length_position != std::string::npos) {
            const auto begin = length_position + std::strlen("Content-Length:");
            content_length = std::stoul(request.substr(begin));
        }
        expected_size = headers_end + 4 + content_length;
    }
    return request;
}

void send_all(int client, std::string_view response) {
    while (!response.empty()) {
        const auto count = send(client, response.data(), response.size(), MSG_NOSIGNAL);
        if (count <= 0) return;
        response.remove_prefix(static_cast<std::size_t>(count));
    }
}

void serve(const std::string& index_path, const std::string& resources_path, int port) {
    const auto index = load_index(index_path);
    const auto config = load_config(resources_path + "/normalization.json");
    const auto mcc_risk = load_mcc_risk(resources_path + "/mcc_risk.json");
    std::cerr << "loaded " << index.references.size() << " references in "
              << index.clusters.size() << " clusters\n";

    const int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) throw std::runtime_error("cannot create socket");
    int enabled = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
        listen(server, 256) < 0) {
        throw std::runtime_error("cannot listen on port " + std::to_string(port));
    }
    const std::string ready_response = response(200, R"({"ready":true})");
    const std::string invalid_response = response(400, R"({"error":"invalid request"})");
    const std::array<std::string, 6> score_responses{
        response(200, R"({"approved":true,"fraud_score":0.000000})"),
        response(200, R"({"approved":true,"fraud_score":0.200000})"),
        response(200, R"({"approved":true,"fraud_score":0.400000})"),
        response(200, R"({"approved":false,"fraud_score":0.600000})"),
        response(200, R"({"approved":false,"fraud_score":0.800000})"),
        response(200, R"({"approved":false,"fraud_score":1.000000})")};

    while (true) {
        const int client = accept(server, nullptr, nullptr);
        if (client < 0) continue;
        const std::string request = receive_request(client);
        std::string error_response;
        std::string_view result;
        try {
            if (request.starts_with("GET /ready ")) {
                result = ready_response;
            } else if (request.starts_with("POST /fraud-score ")) {
                const auto body_position = request.find("\r\n\r\n");
                if (body_position == std::string::npos) throw std::runtime_error("missing body");
                const auto tx = parse_transaction(
                    std::string_view(request).substr(body_position + 4));
                const int frauds = score_ivf_exact(index, vectorize(tx, config, mcc_risk));
                result = score_responses[frauds];
            } else {
                result = invalid_response;
            }
        } catch (const std::exception& error) {
            error_response = response(400, std::string(R"({"error":")") + error.what() + R"("})");
            result = error_response;
        }
        send_all(client, result);
        close(client);
    }
}

std::string read_gzip(const std::string& path) {
    gzFile stream = gzopen(path.c_str(), "rb");
    if (!stream) throw std::runtime_error("cannot read " + path);
    std::string result;
    std::array<char, 65536> buffer{};
    int count = 0;
    while ((count = gzread(stream, buffer.data(), static_cast<unsigned>(buffer.size()))) > 0) {
        result.append(buffer.data(), static_cast<std::size_t>(count));
    }
    gzclose(stream);
    if (count < 0) throw std::runtime_error("cannot decompress " + path);
    return result;
}

void preprocess(const std::string& input_path, const std::string& output_path) {
    const std::string content = read_gzip(input_path);
    Json json(content);
    std::vector<Reference> references;
    references.reserve(3'000'000);
    json.expect('[');
    if (!json.consume(']')) {
        do {
            Reference reference;
            parse_object(json, [&](const std::string_view key) {
                if (key == "vector") {
                    json.expect('[');
                    for (std::size_t index = 0; index < kDimensions; ++index) {
                        reference.vector[index] = encode_reference(json.number());
                        if (index + 1 < kDimensions) json.expect(',');
                    }
                    json.expect(']');
                } else if (key == "label") {
                    reference.fraud = json.view_string() == "fraud";
                } else {
                    json.skip_value();
                }
            });
            references.push_back(reference);
        } while (json.consume(','));
        json.expect(']');
    }

    std::sort(references.begin(), references.end(), [](const Reference& left,
                                                       const Reference& right) {
        return projection_key(left.vector) < projection_key(right.vector);
    });
    std::vector<Cluster> clusters;
    const std::size_t cluster_count = std::min(kClusterCount, references.size());
    for (std::size_t cluster_index = 0; cluster_index < cluster_count; ++cluster_index) {
        const std::size_t begin = references.size() * cluster_index / cluster_count;
        const std::size_t end = references.size() * (cluster_index + 1) / cluster_count;
        Cluster cluster;
        cluster.begin = begin;
        cluster.end = end;
        cluster.minimums.fill(std::numeric_limits<std::int16_t>::max());
        cluster.maximums.fill(std::numeric_limits<std::int16_t>::min());
        std::array<std::int64_t, kDimensions> sums{};
        for (std::size_t index = begin; index < end; ++index) {
            for (std::size_t dimension = 0; dimension < kDimensions; ++dimension) {
                cluster.minimums[dimension] =
                    std::min(cluster.minimums[dimension], references[index].vector[dimension]);
                cluster.maximums[dimension] =
                    std::max(cluster.maximums[dimension], references[index].vector[dimension]);
                sums[dimension] += references[index].vector[dimension];
            }
        }
        for (std::size_t dimension = 0; dimension < kDimensions; ++dimension) {
            cluster.centroid[dimension] = static_cast<std::int16_t>(
                std::lround(static_cast<double>(sums[dimension]) /
                            static_cast<double>(end - begin)));
        }
        clusters.push_back(cluster);
    }

    std::ofstream stream(output_path, std::ios::binary);
    const IndexHeader header{kMagic, references.size(), clusters.size()};
    stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
    stream.write(reinterpret_cast<const char*>(clusters.data()),
                 static_cast<std::streamsize>(clusters.size() * sizeof(Cluster)));
    stream.write(reinterpret_cast<const char*>(references.data()),
                 static_cast<std::streamsize>(references.size() * sizeof(Reference)));
    if (!stream) throw std::runtime_error("cannot write " + output_path);
    std::cerr << "wrote " << references.size() << " references to " << output_path << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "preprocess") {
            preprocess(argv[2], argv[3]);
            return 0;
        }
        if (argc >= 2 && std::string_view(argv[1]) == "serve") {
            const std::string index_path = argc > 2 ? argv[2] : "/data/references.bin";
            const std::string resources_path = argc > 3 ? argv[3] : "/resources";
            const int port = argc > 4 ? std::stoi(argv[4]) : 8080;
            serve(index_path, resources_path, port);
            return 0;
        }
        std::cerr << "usage:\n"
                  << "  rinha preprocess <references.json.gz> <references.bin>\n"
                  << "  rinha serve [references.bin] [resources_dir] [port]\n";
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
