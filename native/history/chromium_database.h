// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#ifndef SURF_NATIVE_HISTORY_CHROMIUM_DATABASE_H_
#define SURF_NATIVE_HISTORY_CHROMIUM_DATABASE_H_
#include "surf/native/history/store.h"
namespace sql {
class Database;
}
namespace surf::history {
class ChromiumDatabase final : public Database {
 public:
  explicit ChromiumDatabase(sql::Database& db) : db_(db) {}
  bool Execute(const std::string& sql, const Row& args = {}) override;
  bool Query(const std::string& sql, const Row& args, Rows* rows) override;

 private:
  std::reference_wrapper<sql::Database> db_;
};
}  // namespace surf::history
#endif
