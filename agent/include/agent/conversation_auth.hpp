#pragma once

#include "agent/core.hpp"
#include <aws/core/auth/AWSCredentialsProvider.h>
#include <optional>
#include <string_view>

namespace txing::agent {
struct ConversationOperator {
    std::string subject;
    std::int64_t expires_at;
};

using AuthenticateConversation = std::function<std::optional<ConversationOperator>(std::string_view)>;

std::optional<ConversationOperator> verify_cognito_access(
    std::string_view token, const std::string& issuer, const std::string& client,
    const std::string& jwks, std::int64_t now);

AuthenticateConversation office_conversation_authenticator(
    const std::string& region, const std::string& ca,
    std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials);
}
