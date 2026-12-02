#include "agent/conversation_auth.hpp"

#include <aws/core/utils/json/JsonSerializer.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <algorithm>
#include <stdexcept>

namespace {
using Aws::Utils::Json::JsonValue;
using txing::agent::Bytes;
using txing::agent::verify_cognito_access;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string base64url(const unsigned char* data, std::size_t size) {
    std::string encoded(4 * ((size + 2) / 3) + 1, '\0');
    const auto length = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()), data, size);
    require(length > 0, "could not encode fixture");
    encoded.resize(length);
    while (encoded.back() == '=') encoded.pop_back();
    std::replace(encoded.begin(), encoded.end(), '+', '-');
    std::replace(encoded.begin(), encoded.end(), '/', '_');
    return encoded;
}

std::string base64url(std::string_view input) {
    return base64url(reinterpret_cast<const unsigned char*>(input.data()), input.size());
}

std::string key_parameter(EVP_PKEY* key, const char* name) {
    BIGNUM* value = nullptr;
    require(EVP_PKEY_get_bn_param(key, name, &value) == 1, "could not read fixture key parameter");
    const std::unique_ptr<BIGNUM, decltype(&BN_free)> parameter(value, BN_free);
    Bytes bytes(BN_num_bytes(value));
    BN_bn2bin(value, bytes.data());
    return base64url(bytes.data(), bytes.size());
}

std::string sign(EVP_PKEY* key, const JsonValue& claims, std::string_view header) {
    const auto payload = claims.View().WriteCompact();
    const auto input = base64url(header) + "." + base64url({payload.data(), payload.size()});
    const auto bytes = reinterpret_cast<const unsigned char*>(input.data());
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    require(digest && EVP_DigestSignInit(digest.get(), nullptr, EVP_sha256(), nullptr, key) == 1,
            "could not initialize fixture signature");
    std::size_t length = 0;
    require(EVP_DigestSign(digest.get(), nullptr, &length, bytes, input.size()) == 1, "could not size fixture signature");
    Bytes signature(length);
    require(EVP_DigestSign(digest.get(), signature.data(), &length, bytes, input.size()) == 1, "could not sign fixture");
    return input + "." + base64url(signature.data(), length);
}
}

void sdk_conversation_cognito() {
    constexpr char issuer[] = "https://cognito-idp.eu-central-1.amazonaws.com/eu-central-1_pool";
    constexpr char client[] = "officeapp";
    constexpr char header[] = R"({"alg":"RS256","kid":"fixture"})";
    constexpr std::int64_t now = 1720000000;
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<std::size_t>(2048)), EVP_PKEY_free);
    require(static_cast<bool>(key), "could not generate fixture key");
    const auto jwks = R"({"keys":[{"kid":"fixture","alg":"RS256","kty":"RSA","use":"sig","n":")" +
        key_parameter(key.get(), OSSL_PKEY_PARAM_RSA_N) + R"(","e":")" +
        key_parameter(key.get(), OSSL_PKEY_PARAM_RSA_E) + R"("}]})";
    JsonValue claims;
    claims.WithString("iss", issuer).WithString("client_id", client)
        .WithString("sub", "operator-1").WithString("token_use", "access").WithInt64("exp", now + 60);
    const auto token = sign(key.get(), claims, header);
    const auto accepted = verify_cognito_access(token, issuer, client, jwks, now);
    require(accepted && accepted->subject == "operator-1" && accepted->expires_at == now + 60,
            "valid access token was rejected");
    require(!verify_cognito_access(token, issuer, client, jwks, now + 60), "expired token was accepted");
    require(!verify_cognito_access(token, issuer, "different-client", jwks, now), "foreign app client was accepted");
    require(!verify_cognito_access(token, "different-issuer", client, jwks, now), "foreign issuer was accepted");
    auto tampered = token;
    const auto signature_start = token.rfind('.') + 1;
    tampered[signature_start] = tampered[signature_start] == 'A' ? 'B' : 'A';
    require(!verify_cognito_access(tampered, issuer, client, jwks, now), "tampered signature was accepted");
    require(!verify_cognito_access(sign(key.get(), claims, R"({"alg":"none","kid":"fixture"})"), issuer, client, jwks, now),
            "an unexpected algorithm was accepted");
    require(!verify_cognito_access(sign(key.get(), claims, R"({"alg":"RS256","kid":"unknown"})"), issuer, client, jwks, now),
            "unrecognized signing key was accepted");
    claims.WithString("token_use", "id");
    require(!verify_cognito_access(sign(key.get(), claims, header), issuer, client, jwks, now), "ID token was accepted");
}
