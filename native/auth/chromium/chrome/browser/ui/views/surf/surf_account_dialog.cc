#include "chrome/browser/ui/views/surf/surf_account_dialog.h"
#include <array>
#include <optional>
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/surf/account/surf_account_client.h"
#include "chrome/browser/surf/sync/surf_sync_service.h"
#include "chrome/browser/surf/sync/surf_sync_service_factory.h"
#include "chrome/browser/ui/views/surf/surf_account_completion.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "ui/base/base_window.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/simple_combobox_model.h"
#include "ui/base/mojom/dialog_button.mojom.h"
#include "ui/base/mojom/ui_base_types.mojom-shared.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/combobox/combobox.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/textarea/textarea.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/dialog_delegate.h"

namespace surf {
namespace {
std::vector<ui::SimpleComboboxModel::Item>
Items(std::initializer_list<std::u16string> labels) {
  std::vector<ui::SimpleComboboxModel::Item> items;
  for (const auto &label : labels)
    items.emplace_back(label);
  return items;
}
constexpr std::array kActions = {"status",
                                    "enable",
                                    "sign_in",
                                    "bootstrap",
                                    "configure_recovery",
                                    "confirm_recovery",
                                    "pair_anchor",
                                    "begin_pair",
                                    "approve_pair",
                                    "finish_pair",
                                    "begin_recovery",
                                    "continue_recovery",
                                    "handshake",
                                    "revoke_device",
                                    "rotate_keys",
                                    "retry_lifecycle",
                                    "disable",
                                    "sign_out",
                                    "trust_request",
                                    "approve_trust",
                                    "finish_trust"};
class AccountDialog : public views::View {
  METADATA_HEADER(AccountDialog, views::View)
public:
  explicit AccountDialog(Profile *profile)
      : profile_(profile), model_(Items({u"Account status",
                                         u"Enable history sync",
                                         u"Sign in",
                                         u"Set up encrypted history",
                                         u"Save recovery code",
                                         u"Confirm saved code",
                                         u"Show pairing account",
                                         u"Start pairing",
                                         u"Approve pairing",
                                         u"Finish pairing",
                                         u"Recover with saved code",
                                         u"Continue recovery",
                                         u"Check connection",
                                         u"Revoke selected device",
                                         u"Rotate encryption keys",
                                         u"Retry pending account change",
                                         u"Turn sync off",
                                         u"Sign out",
                                         u"Request device verification",
                                         u"Approve device verification",
                                         u"Finish device verification"})) {
    SetPreferredSize(gfx::Size(600, 600));
    SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(20), 12));
    auto *intro = AddChildView(std::make_unique<views::Label>(
        u"Browsing works without an account. Sync is optional and encrypts "
        u"history. "
        u"Turning sync off keeps your history; it does not delete remote "
        u"copies."));
    intro->SetMultiLine(true);
    intro->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    status_ =
        AddChildView(std::make_unique<views::Label>(u"Checking this device…"));
    status_->SetMultiLine(true);
    status_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    actions_ = AddChildView(std::make_unique<views::Combobox>(&model_));
    actions_->GetViewAccessibility().SetName(u"Account action");
    input_ = AddChildView(std::make_unique<views::Textfield>());
    input_->SetPlaceholderText(u"Recovery code, pairing ticket or device ID");
    input_->GetViewAccessibility().SetName(u"Account action input");
    fingerprint_ = AddChildView(std::make_unique<views::Textfield>());
    fingerprint_->SetPlaceholderText(
        u"Complete fingerprint shown on the other device");
    fingerprint_->GetViewAccessibility().SetName(u"Pairing fingerprint");
    run_ = AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&AccountDialog::Run, base::Unretained(this)),
        u"Continue"));
    retry_ = AddChildView(std::make_unique<views::MdTextButton>(
        base::BindRepeating(&AccountDialog::RetryBinding, base::Unretained(this)),
        u"Retry sync setup"));
    retry_->SetVisible(false);
    output_ = AddChildView(std::make_unique<views::Textarea>());
    output_->SetReadOnly(true);
    output_->SetPreferredSize(gfx::Size(560, 200));
    output_->GetViewAccessibility().SetName(
        u"Account details and recovery information");
    if (profile_->IsOffTheRecord()) {
      status_->SetText(u"Account actions are unavailable in private windows. "
                       u"Private history never syncs.");
      run_->SetEnabled(false);
    } else
      Send(base::DictValue().Set("action", "status"));
  }

private:
  void Run() {
    const size_t index = actions_->GetSelectedIndex().value_or(0);
    if (index >= kActions.size())
      return;
    const std::string action = kActions[index];
    base::DictValue request;
    request.Set("action", action);
    std::string input = base::UTF16ToUTF8(input_->GetText());
    if (action == "confirm_recovery" || action == "begin_recovery")
      request.Set("code", input);
    if (action == "begin_pair")
      request.Set("anchor_code", input);
    if (action == "approve_pair" || action == "approve_trust") {
      request.Set("ticket", input);
      request.Set("fingerprint", base::UTF16ToUTF8(fingerprint_->GetText()));
    }
    if (action == "finish_pair" || action == "finish_trust")
      request.Set("receipt", input);
    if (action == "revoke_device")
      request.Set("device_id", input);
    input_->SetText(u"");
    fingerprint_->SetText(u"");
    Send(std::move(request));
  }
  void Send(base::DictValue request) {
    const std::string action = *request.FindString("action");
    retry_reply_.reset();
    retry_->SetVisible(false);
    run_->SetEnabled(false);
    status_->SetText(u"Completing account action…");
    output_->SetText(u"");
    RequestAccountAction(
        profile_, std::move(request),
        // Keep the completion notification alive if the dialog closes. Only
        // rendering is weak; the profile still bounds service access.
        base::BindOnce(&AccountDialog::AccountReply, profile_->GetWeakPtr(),
                       action, weak_.GetWeakPtr()));
  }

  static void AccountReply(base::WeakPtr<Profile> profile,
                           std::string action,
                           base::WeakPtr<AccountDialog> dialog,
                           base::DictValue reply) {
    const auto* result = CaptureReadyAccountReply(action, reply);
    if (!result) {
      if (dialog)
        dialog->Result(std::move(reply));
      return;
    }
    if (dialog) {
      dialog->retry_action_ = action;
      dialog->retry_reply_ = reply.Clone();
      dialog->run_->SetEnabled(false);
      dialog->retry_->SetEnabled(false);
      dialog->status_->SetText(
          u"Preparing history sync. Setup is not complete.");
    }
    auto* service = profile
                        ? SurfSyncServiceFactory::GetForProfile(profile.get())
                        : nullptr;
    if (!service) {
      if (dialog)
        dialog->BindingResult(std::move(reply), false, "sync_service_unavailable");
      return;
    }
    const auto& binding = *result->FindDict("binding");
    sync_runner::ExpectedAuthority expected;
    expected.account = *binding.FindString("account_id");
    expected.stream = *binding.FindString("stream_id");
    expected.device = *result->FindString("device_id");
    expected.authority_generation =
        *AccountAuthorityGeneration(result->Find("authority_generation"));
    service->BindAuthority(
        expected, base::BindOnce(&AccountDialog::BindingResult, dialog,
                                 std::move(reply)));
  }

  void RetryBinding() {
    if (!retry_reply_)
      return;
    // Retry only the bind with the original expected identity. Never repeat
    // enrollment, recovery or key rotation. The service checks fresh status.
    AccountReply(profile_->GetWeakPtr(), retry_action_, weak_.GetWeakPtr(),
                 retry_reply_->Clone());
  }

  void BindingResult(base::DictValue reply, bool bound, const std::string& code) {
    Result(std::move(reply));
    const bool invalidated = !CanRetryAccountBinding(code);
    retry_->SetEnabled(true);
    retry_->SetVisible(!bound && !invalidated);
    if (bound) {
      retry_reply_.reset();
      status_->SetText(u"History sync is ready for new visits. "
                       u"Transfer progress is separate.");
    } else {
      // A completed account action remains completed. In particular, never
      // prompt the user to rotate keys or enroll again just to retry a bind.
      if (invalidated) {
        retry_reply_.reset();
        status_->SetText(u"Account action saved. History sync setup is incomplete. "
                         u"Check the current account status before continuing.");
      } else {
        status_->SetText(u"Account action saved. History sync setup is incomplete. "
                         u"Retry sync setup when ready.");
      }
    }
  }

  void Result(base::DictValue reply) {
    run_->SetEnabled(true);
    if (!reply.FindBool("ok").value_or(false)) {
      const auto *code = reply.FindString("error");
      std::string message = "History stays on this device. ";
      const std::string error = code ? *code : "account_unavailable";
      if (error == "broker_not_configured")
        message += "A compatible Surf sign-in service is not configured.";
#if BUILDFLAG(IS_MAC)
      else if (error == "secret_store_locked")
        message += "Unlock your login keychain to continue.";
      else if (error == "secret_store_missing")
        message += "An unlocked macOS login keychain is required.";
      else if (error == "secret_store_unavailable")
        message += "Surf cannot use the macOS login keychain.";
#else
      else if (error == "secret_store_locked")
        message += "Unlock your system keyring to continue.";
      else if (error == "secret_store_missing" ||
               error == "secret_store_unavailable")
        message += "An unlocked Linux Secret Service keyring is required.";
#endif
      else if (error == "roster_gap")
        message += "Device changes need verification from an approved device "
                   "or a current recovery bundle.";
      else
        message += "Account action paused: " + error;
      status_->SetText(base::UTF8ToUTF16(message));
      return;
    }
    const auto *result = reply.FindDict("result");
    if (!result) {
      status_->SetText(u"Account response was incomplete.");
      return;
    }
    const auto *message = result->FindString("message");
    const auto* state = result->FindString("status");
    if (state && *state == "ready") {
      // A helper-ready status alone says nothing about History binding.
      status_->SetText(u"Account credentials are available. "
                       u"History sync readiness has not been checked.");
    } else {
      status_->SetText(message ? base::UTF8ToUTF16(*message)
                               : u"Account action completed.");
    }
    std::string details;
    for (const char *field :
         {"recovery_code", "anchor_code", "ticket", "fingerprint", "receipt"}) {
      if (const auto *text = result->FindString(field)) {
        details += *text + "\n\n";
      }
    }
    if (const auto *devices = result->FindList("devices")) {
      details += "Devices (use the ID to revoke a device):\n";
      for (const auto &device : *devices) {
        if (!device.is_dict())
          continue;
        const auto *id = device.GetDict().FindString("id");
        if (id)
          details += *id + (device.GetDict().FindInt("revoked").value_or(0)
                                ? " — revoked\n"
                                : " — enrolled\n");
      }
    }
    output_->SetText(base::UTF8ToUTF16(details));
  }
  raw_ptr<Profile> profile_;
  ui::SimpleComboboxModel model_;
  raw_ptr<views::Label> status_ = nullptr;
  raw_ptr<views::Combobox> actions_ = nullptr;
  raw_ptr<views::Textfield> input_ = nullptr;
  raw_ptr<views::Textfield> fingerprint_ = nullptr;
  raw_ptr<views::MdTextButton> run_ = nullptr;
  raw_ptr<views::MdTextButton> retry_ = nullptr;
  raw_ptr<views::Textarea> output_ = nullptr;
  std::string retry_action_;
  std::optional<base::DictValue> retry_reply_;
  base::WeakPtrFactory<AccountDialog> weak_{this};
};
BEGIN_METADATA(AccountDialog)
END_METADATA
} // namespace
void ShowAccountDialog(BrowserWindowInterface *browser) {
  if (!browser)
    return;
  auto dialog = std::make_unique<views::DialogDelegate>();
  dialog->SetTitle(u"Surf account · History sync");
  dialog->SetButtons(static_cast<int>(ui::mojom::DialogButton::kCancel));
  dialog->SetButtonLabel(ui::mojom::DialogButton::kCancel, u"Close");
  dialog->SetModalType(ui::mojom::ModalType::kWindow);
  dialog->SetContentsView(
      std::make_unique<AccountDialog>(browser->GetProfile()));
  views::DialogDelegate::CreateDialogWidget(
      std::move(dialog), nullptr, browser->GetWindow()->GetNativeWindow())
      ->Show();
}
} // namespace surf
