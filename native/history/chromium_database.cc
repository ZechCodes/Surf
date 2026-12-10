// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "surf/native/history/chromium_database.h"
#include "sql/database.h"
#include "sql/statement.h"
namespace surf::history {
bool ChromiumDatabase::Execute(const std::string& query, const Row& args) {
  sql::Statement s(db_.get().GetUniqueStatement(query));
  for (size_t i = 0; i < args.size(); ++i)
    s.BindString(static_cast<int>(i), args[i]);
  return s.Run();
}
bool ChromiumDatabase::Query(const std::string& query,
                             const Row& args,
                             Rows* rows) {
  rows->clear();
  sql::Statement s(db_.get().GetUniqueStatement(query));
  for (size_t i = 0; i < args.size(); ++i)
    s.BindString(static_cast<int>(i), args[i]);
  while (s.Step()) {
    Row row;
    for (int i = 0; i < s.ColumnCount(); ++i)
      row.push_back(s.ColumnString(i));
    rows->push_back(std::move(row));
  }
  return s.Succeeded();
}
}  // namespace surf::history
