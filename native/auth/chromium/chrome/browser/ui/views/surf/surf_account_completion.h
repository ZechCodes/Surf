// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#ifndef CHROME_BROWSER_UI_VIEWS_SURF_SURF_ACCOUNT_COMPLETION_H_
#define CHROME_BROWSER_UI_VIEWS_SURF_SURF_ACCOUNT_COMPLETION_H_

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "base/base64url.h"
#include "base/uuid.h"
#include "base/values.h"

namespace surf {

// Helper storage completion is only a candidate for a fresh service bind.
// It is not proof of History binding, current tokens, or remote acceptance.
inline std::optional<int64_t> CheckedAccountAuthorityGeneration(double number) {
  if (!std::isfinite(number) || number < 1 || number > 9007199254740991.0 ||
      std::trunc(number) != number)
    return std::nullopt;
  return static_cast<int64_t>(number);
}

inline std::optional<int64_t> AccountAuthorityGeneration(
    const base::Value* value) {
  if (!value || (!value->is_int() && !value->is_double()))
    return std::nullopt;
  return CheckedAccountAuthorityGeneration(value->is_int() ? value->GetInt()
                                                          : value->GetDouble());
}

inline bool IsAccountCompletionAction(std::string_view action) {
  return action == "confirm_recovery" || action == "finish_pair" ||
         action == "continue_recovery" || action == "finish_trust" ||
         action == "sign_in" || action == "enable";
}

inline bool CanRetryAccountBinding(std::string_view code) {
  // Keep an expected completion only for transient local availability failures.
  // Authority, consent, authentication and unrecognized failures invalidate it.
  return code == "history_unavailable" || code == "secret_store_locked" ||
         code == "secret_store_unavailable" ||
         code == "account_helper_unavailable" ||
         code == "account_helper_timeout" ||
         code == "account_helper_timeout_or_invalid_reply";
}

inline const base::DictValue* CaptureReadyAccountReply(
    std::string_view action,
    const base::DictValue& reply) {
  if (!IsAccountCompletionAction(action) ||
      reply.FindInt("protocol") != 1 || reply.FindBool("ok") != true)
    return nullptr;
  const auto* result = reply.FindDict("result");
  if (!result)
    return nullptr;
  const auto* status = result->FindString("status");
  if (!status || *status != "ready" ||
      result->FindBool("consent") != true ||
      result->FindBool("authenticated") != true ||
      result->FindBool("keys_ready") != true ||
      result->FindBool("recovery_ready") != true ||
      result->FindBool("rotation_required") != false ||
      !AccountAuthorityGeneration(result->Find("authority_generation")))
    return nullptr;
  const auto* binding = result->FindDict("binding");
  const auto* device = result->FindString("device_id");
  if (!binding || !device || !base::Uuid::ParseLowercase(*device).is_valid())
    return nullptr;
  const auto* account = binding->FindString("account_id");
  const auto* stream = binding->FindString("stream_id");
  const auto* root = binding->FindString("root_signing");
  if (!account || !stream || !root ||
      !base::Uuid::ParseLowercase(*account).is_valid() ||
      !base::Uuid::ParseLowercase(*stream).is_valid())
    return nullptr;
  std::string decoded;
  if (!base::Base64UrlDecode(*root, base::Base64UrlDecodePolicy::DISALLOW_PADDING,
                            &decoded) || decoded.size() != 32)
    return nullptr;
  std::string canonical;
  base::Base64UrlEncode(decoded, base::Base64UrlEncodePolicy::OMIT_PADDING,
                        &canonical);
  if (canonical != *root)
    return nullptr;
  // Preserve the entire status, including roster, for service reconciliation.
  return result;
}

}  // namespace surf

#endif  // CHROME_BROWSER_UI_VIEWS_SURF_SURF_ACCOUNT_COMPLETION_H_
