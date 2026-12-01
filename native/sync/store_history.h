// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
// Realizes surf::sync::History over the #7 history Store (native/history).
// Every call must run on the history DB sequence. `Run` wraps a body in one
// durable transaction: ChromiumHistory::Run in the browser, a plain SQLite
// SAVEPOINT in tests. The Store nests its own SAVEPOINTs inside it.
#ifndef SURF_NATIVE_SYNC_STORE_HISTORY_H_
#define SURF_NATIVE_SYNC_STORE_HISTORY_H_

#include <functional>

#include "native/history/store.h"
#include "native/sync/client.h"

namespace surf::sync {

class StoreHistory final : public History {
 public:
  using Run = std::function<bool(const std::function<bool()>& body)>;
  using Decoder = std::function<std::optional<Record>(const std::string&,
                                                      const std::string&,
                                                      int64_t,
                                                      const std::string&)>;
  StoreHistory(history::Store& store,
               history::Database& db,
               Run run,
               Decoder decoder = DecodeVisit)
      : store_(store),
        db_(db),
        run_(std::move(run)),
        decoder_(std::move(decoder)) {}

  bool Generation(int64_t* generation) override;
  bool Cursor(int64_t* cursor) override;
  bool SetAuthority(const Authority& authority) override;
  bool Suspend() override;
  bool Refence(const Authority& authority) override;
  bool Pending(std::vector<Intent>* intents) override;
  bool BeginSeal(const Intent& intent) override;
  bool Seal(const Intent& intent, const std::string& wire) override;
  bool Unconfirmed(std::vector<Sealed>* sealed) override;
  bool Confirmed(const std::string& op) override;
  bool Uploadable(int64_t after, std::vector<Intent>* intents) override;
  bool Outstanding(Backlog* backlog) override;
  bool Acknowledge(const std::vector<Receipt>& receipts) override;
  bool ApplyPage(const Authority& authority,
                 const std::vector<Change>& changes,
                 int64_t expected,
                 int64_t next) override;
  std::optional<Record> Decode(const std::string& entity,
                               const std::string& device,
                               int64_t revision,
                               const std::string& plaintext) override {
    return decoder_(entity, device, revision, plaintext);
  }

 private:
  history::Store& store_;
  history::Database& db_;
  Run run_;
  Decoder decoder_;
  bool journal_ = false;
  bool Journal();
};

}  // namespace surf::sync

#endif  // SURF_NATIVE_SYNC_STORE_HISTORY_H_
