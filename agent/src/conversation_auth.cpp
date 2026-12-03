#include "agent/conversation_auth.hpp"

#include <aws/core/client/DefaultRetryStrategy.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <aws/ssm/SSMClient.h>
#include <aws/ssm/model/GetParametersRequest.h>
#include <curl/curl.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>

namespace txing::agent {
namespace {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
using Aws::Utils::Json::JsonView;
constexpr std::size_t max_token_bytes = 12 * 1024;
constexpr std::size_t max_keys_bytes = 64 * 1024;
constexpr char pool_parameter[] = "/txing/stack/WebCognitoUserPoolId";
constexpr char client_parameter[] = "/txing/stack/WebCognitoUserPoolClientId";

std::string field(JsonView view, const char* name) {
    if (!view.IsObject() || !view.ValueExists(name) || !view.GetObject(name).IsString()) return {};
    const auto value = view.GetString(name);
    return {value.data(), value.size()};
}

Bytes decode(std::string_view encoded) {
    if (encoded.empty() || encoded.size() > max_token_bytes || encoded.size() % 4 == 1) return {};
    std::string padded(encoded);
    for (char& ch : padded) {
        if (ch == '-') ch = '+';
        else if (ch == '_') ch = '/';
        else if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')))
            return {};
    }
    const auto padding = (4 - padded.size() % 4) % 4;
    padded.append(padding, '=');
    Bytes result(padded.size() / 4 * 3);
    const int size = EVP_DecodeBlock(result.data(), reinterpret_cast<const unsigned char*>(padded.data()), padded.size());
    if (size < 0 || static_cast<std::size_t>(size) < padding) return {};
    result.resize(size - padding);
    return result;
}

bool valid_signature(JsonView key, const Bytes& signature, std::string_view input) {
    const auto modulus = decode(field(key, "n")), exponent = decode(field(key, "e"));
    if (modulus.size() < 256 || modulus.size() > 512 || exponent.empty() || exponent.size() > 8 ||
        signature.size() != modulus.size()) return false;
    std::unique_ptr<BIGNUM, decltype(&BN_free)> n(BN_bin2bn(modulus.data(), modulus.size(), nullptr), BN_free);
    std::unique_ptr<BIGNUM, decltype(&BN_free)> e(BN_bin2bn(exponent.data(), exponent.size(), nullptr), BN_free);
    std::unique_ptr<OSSL_PARAM_BLD, decltype(&OSSL_PARAM_BLD_free)> parameters(OSSL_PARAM_BLD_new(), OSSL_PARAM_BLD_free);
    if (!n || !e || !parameters || !OSSL_PARAM_BLD_push_BN(parameters.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) ||
        !OSSL_PARAM_BLD_push_BN(parameters.get(), OSSL_PKEY_PARAM_RSA_E, e.get())) return false;
    std::unique_ptr<OSSL_PARAM, decltype(&OSSL_PARAM_free)> params(OSSL_PARAM_BLD_to_param(parameters.get()), OSSL_PARAM_free);
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> builder(EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr),
                                                                     EVP_PKEY_CTX_free);
    if (!params || !builder || EVP_PKEY_fromdata_init(builder.get()) != 1) return false;
    EVP_PKEY* raw_key = nullptr;
    const auto imported = EVP_PKEY_fromdata(builder.get(), &raw_key, EVP_PKEY_PUBLIC_KEY, params.get());
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> public_key(raw_key, EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    return imported == 1 && public_key && digest &&
           EVP_DigestVerifyInit(digest.get(), nullptr, EVP_sha256(), nullptr, public_key.get()) == 1 &&
           EVP_DigestVerify(digest.get(), signature.data(), signature.size(),
                            reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 1;
}

std::size_t append_keys(char* data, std::size_t size, std::size_t count, void* context) noexcept {
    auto& output = *static_cast<std::string*>(context);
    const auto bytes = size * count;
    if (bytes > max_keys_bytes - output.size()) return 0;
    try { output.append(data, bytes); }
    catch (...) { return 0; }
    return bytes;
}

std::string fetch_keys(const std::string& issuer, const std::string& ca) {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) return {};
    std::string response;
    const auto url = issuer + "/.well-known/jwks.json";
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_CAINFO, ca.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 1500L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 2000L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, append_keys);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
    const auto result = curl_easy_perform(curl.get());
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    return result == CURLE_OK && status == 200 ? response : std::string{};
}

bool alphanumeric(std::string_view value) {
    return !value.empty() && value.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == std::string_view::npos;
}

class OfficeCognito {
public:
    OfficeCognito(std::string region, std::string ca, std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials)
        : region_(std::move(region)), ca_(std::move(ca)), credentials_(std::move(credentials)) {}

    bool prepare() {
        return load_config() && refresh_keys(std::chrono::steady_clock::now());
    }

    std::optional<ConversationOperator> verify(std::string_view token) {
        const auto now = std::chrono::steady_clock::now();
        const auto wall = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (token.empty() || token.size() > max_token_bytes) return {};
        if (!keys_.empty() && now < keys_expire_at_) {
            if (auto verified = verify_cognito_access(token, issuer_, client_, keys_, wall)) return verified;
        }
        if (!refresh_keys(now)) return {};
        return verify_cognito_access(token, issuer_, client_, keys_, wall);
    }
private:
    bool refresh_keys(Time now) {
        if (now < refresh_keys_after_) return false;
        refresh_keys_after_ = now + 30s;
        auto keys = fetch_keys(issuer_, ca_);
        if (keys.empty()) return false;
        keys_ = std::move(keys);
        keys_expire_at_ = now + 15min;
        return true;
    }

    bool load_config() {
        Aws::Client::ClientConfiguration config;
        config.region = region_.c_str();
        config.caFile = ca_.c_str();
        config.connectTimeoutMs = 1500;
        config.requestTimeoutMs = 2000;
        config.retryStrategy = Aws::MakeShared<Aws::Client::DefaultRetryStrategy>("office-cognito", 0);
        Aws::SSM::SSMClient ssm(credentials_, config);
        Aws::SSM::Model::GetParametersRequest request;
        request.AddNames(pool_parameter).AddNames(client_parameter);
        const auto result = ssm.GetParameters(request);
        if (!result.IsSuccess() || !result.GetResult().GetInvalidParameters().empty()) return false;
        std::string pool, client;
        for (const auto& parameter : result.GetResult().GetParameters()) {
            if (parameter.GetName() == pool_parameter) pool = parameter.GetValue().c_str();
            if (parameter.GetName() == client_parameter) client = parameter.GetValue().c_str();
        }
        const auto prefix = region_ + "_";
        if (pool.rfind(prefix, 0) != 0 || !alphanumeric(std::string_view(pool).substr(prefix.size())) ||
            !alphanumeric(client)) return false;
        issuer_ = "https://cognito-idp." + region_ + ".amazonaws.com/" + pool;
        client_ = std::move(client);
        return true;
    }

    std::string region_, ca_, issuer_, client_, keys_;
    std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials_;
    Time refresh_keys_after_{}, keys_expire_at_{};
};
}

std::optional<ConversationOperator> verify_cognito_access(
    std::string_view token, const std::string& issuer, const std::string& client,
    const std::string& jwks, std::int64_t now) {
    if (token.empty() || token.size() > max_token_bytes || issuer.empty() || client.empty()) return {};
    const auto first = token.find('.');
    if (first == std::string_view::npos) return {};
    const auto second = token.find('.', first + 1);
    if (second == std::string_view::npos) return {};
    const auto header_bytes = decode(token.substr(0, first)), claims_bytes = decode(token.substr(first + 1, second - first - 1));
    const auto signature = decode(token.substr(second + 1));
    if (header_bytes.empty() || claims_bytes.empty() || signature.empty()) return {};
    const JsonValue header(Aws::String(header_bytes.begin(), header_bytes.end()));
    const JsonValue claims(Aws::String(claims_bytes.begin(), claims_bytes.end()));
    if (!header.WasParseSuccessful() || !claims.WasParseSuccessful()) return {};
    const auto kid = field(header.View(), "kid");
    const auto payload = claims.View();
    const auto subject = field(payload, "sub");
    if (kid.empty() || kid.size() > 256 || field(header.View(), "alg") != "RS256" ||
        field(payload, "iss") != issuer || field(payload, "client_id") != client ||
        field(payload, "token_use") != "access" || subject.empty() || subject.size() > 256 ||
        !payload.ValueExists("exp") || !payload.GetObject("exp").IsIntegerType() ||
        payload.GetInt64("exp") <= now) return {};
    if (payload.ValueExists("nbf") && (!payload.GetObject("nbf").IsIntegerType() || payload.GetInt64("nbf") > now))
        return {};
    const JsonValue keys(jwks.c_str());
    if (!keys.WasParseSuccessful() || !keys.View().ValueExists("keys") || !keys.View().GetObject("keys").IsListType())
        return {};
    const auto entries = keys.View().GetArray("keys");
    for (std::size_t index = 0; index < entries.GetLength(); ++index) {
        const auto key = entries[index].AsObject();
        if (field(key, "kid") == kid && field(key, "kty") == "RSA" && field(key, "use") == "sig" &&
            field(key, "alg") == "RS256" && valid_signature(key, signature, token.substr(0, second)))
            return ConversationOperator{subject, payload.GetInt64("exp")};
    }
    return {};
}

AuthenticateConversation office_conversation_authenticator(
    const std::string& region, const std::string& ca,
    std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials) {
    OfficeCognito auth(region, ca, std::move(credentials));
    if (!auth.prepare()) return {};
    return [auth = std::move(auth)](std::string_view token) mutable {
        return auth.verify(token);
    };
}
}
