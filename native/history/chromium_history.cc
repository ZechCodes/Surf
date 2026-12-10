// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "surf/native/history/chromium_history.h"

#include "base/check.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "base/values.h"
#include "components/history/core/browser/history_backend.h"
#include "components/history/core/browser/history_database.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/browser/url_row.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"
#include "url/url_util.h"

namespace surf::history {
namespace {
std::string CaptureKey(const ::history::HistoryAddPageArgs& args) {
  static const base::NoDestructor<std::string> session(
      base::Uuid::GenerateRandomV4().AsLowercaseString());
  return *session + ":" +
         base::NumberToString(args.local_navigation_id.value_or(0));
}
// Conservative v1 exclusions: credentials and auth secrets are never persisted
// into Surf payloads. A sensitive member excludes the entire redirect chain.
bool Eligible(const GURL& url) {
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS() || url.has_username() ||
      url.has_password() || url.spec().size() > 8192)
    return false;
  std::string text = base::ToLowerASCII(base::UnescapeBinaryURLComponent(
      std::string(url.query()) + "&" + std::string(url.ref())));
  for (const char* key : {"token=", "code=", "password=", "secret=",
                          "credential=", "session=", "authorization="})
    if (text.find(key) != std::string::npos)
      return false;
  return true;
}
std::string Transition(ui::PageTransition t) {
  if (t & ui::PAGE_TRANSITION_FORWARD_BACK)
    return "history";
  switch (ui::PageTransitionStripQualifier(t)) {
    case ui::PAGE_TRANSITION_TYPED:
      return "typed";
    case ui::PAGE_TRANSITION_LINK:
      return "link";
    case ui::PAGE_TRANSITION_RELOAD:
      return "reload";
    default:
      return "other";
  }
}
std::string TimeString(base::Time time) {
  base::Time::Exploded t;
  time.UTCExplode(&t);
  return base::StringPrintf("%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", t.year,
                            t.month, t.day_of_month, t.hour, t.minute, t.second,
                            t.millisecond);
}
class EmptyProjection final : public Projection {
 public:
  int64_t Insert(const Record&) override { return 0; }
  bool Remove(const std::vector<int64_t>& visits) override {
    return visits.empty();
  }
  bool SetTitle(int64_t, const std::string&) override { return false; }
};
}  // namespace
std::optional<Record> DecodeVerifiedRecord(const std::string& entity,
                                           const std::string& device,
                                           int64_t revision,
                                           const std::string& plaintext) {
  if (plaintext.size() > 65536 || revision <= 0 || device.empty())
    return std::nullopt;
  auto value = base::JSONReader::ReadDict(plaintext, base::JSON_PARSE_RFC);
  if (!value)
    return std::nullopt;
  const auto* id = value->FindString("visit_id");
  const auto* navigation = value->FindString("navigation_id");
  const auto* url = value->FindString("url");
  const auto* title = value->FindString("title");
  const auto* time = value->FindString("visited_at");
  const auto* transition = value->FindString("transition");
  const auto* chain = value->FindList("redirect_chain");
  if (!id || !navigation || !url || !title || !time || !transition || !chain)
    return std::nullopt;
  const auto colon = id->find(':');
  if (*id != entity || colon == std::string::npos ||
      !base::Uuid::ParseLowercase(id->substr(colon + 1)).is_valid() ||
      id->size() != colon + 37 || (*id)[colon + 15] != '4' ||
      !base::Uuid::ParseLowercase(*navigation).is_valid() ||
      (*navigation)[14] != '4')
    return std::nullopt;
  base::Time parsed_time;
  if (!Eligible(GURL(*url)) || GURL(*url).spec() != *url ||
      title->size() > 4096 ||
      !base::Time::FromUTCString(time->c_str(), &parsed_time) ||
      TimeString(parsed_time) != *time || chain->empty() || chain->size() > 20)
    return std::nullopt;
  if (*transition != "link" && *transition != "typed" &&
      *transition != "reload" && *transition != "history" &&
      *transition != "other")
    return std::nullopt;
  for (const auto& member : *chain) {
    if (!member.is_string() || !Eligible(GURL(member.GetString())))
      return std::nullopt;
  }
  if (chain->back().GetString() != *url)
    return std::nullopt;
  Record r;
  r.entity = entity;
  r.navigation = *navigation;
  r.url = *url;
  r.title = *title;
  r.time = *time;
  r.transition = *transition;
  r.payload = plaintext;
  r.device = device;
  r.revision = revision;
  if (!base::JSONWriter::Write(*chain, &r.redirects))
    return std::nullopt;
  return r;
}
bool InitializeDatabase(sql::Database& db) {
  ChromiumDatabase database(db);
  EmptyProjection projection;
  Store store(database, projection);
  return store.Initialize();
}
bool BeforeLocalClear(sql::Database& db) {
  ChromiumDatabase database(db);
  EmptyProjection projection;
  Store store(database, projection);
  return store.BeforeLocalClear();
}
ChromiumHistory::ChromiumHistory(::history::HistoryBackend& backend,
                                 ::history::HistoryDatabase& db)
    : backend_(backend),
      history_db_(db),
      database_(db.GetSurfDatabase()),
      store_(database_, *this) {}
bool ChromiumHistory::Run(const std::function<bool(Store&)>& change) {
  if (!history_db_.get().GetSurfDatabase().HasActiveTransactions() ||
      !database_.Execute("SAVEPOINT surf_adapter"))
    return false;
  backend_.get().BeginSurfNotificationBatch();
  bool success = change(store_);
  if (!success)
    CHECK(database_.Execute("ROLLBACK TO surf_adapter"));
  CHECK(database_.Execute("RELEASE surf_adapter"));
  if (success)
    success = backend_.get().CommitSurfChanges();
  backend_.get().EndSurfNotificationBatch(success);
  return success;
}
bool ChromiumHistory::AlreadyCaptured(
    const ::history::HistoryAddPageArgs& args) {
  if (!args.local_navigation_id)
    return false;
  bool found = false;
  CHECK(store_.HasNavigation(CaptureKey(args), &found));
  return found;
}
bool ChromiumHistory::Capture(int64_t visit,
                              const ::history::HistoryAddPageArgs& args) {
  if (!args.local_navigation_id || args.hidden ||
      !ui::PageTransitionIsMainFrame(args.transition) ||
      args.visit_source != ::history::SOURCE_BROWSED ||
      args.visit_context_ephemerality ==
          ::history::VisitContextEphemerality::kEphemeral ||
      ui::PageTransitionCoreTypeIs(args.transition,
                                   ui::PAGE_TRANSITION_KEYWORD_GENERATED))
    return true;
  if (!Eligible(args.url) || args.redirects.size() > 20)
    return true;
  base::ListValue chain;
  for (const auto& url : args.redirects) {
    if (!Eligible(url))
      return true;
    chain.Append(url.spec());
  }
  if (chain.empty())
    chain.Append(args.url.spec());
  Rows generations;
  if (!database_.Query(
          "SELECT value FROM surf_history_meta WHERE key='generation'", {},
          &generations) ||
      generations.size() != 1)
    return false;
  Record r;
  r.entity = generations[0][0] + ":" +
             base::Uuid::GenerateRandomV4().AsLowercaseString();
  r.navigation = base::Uuid::GenerateRandomV4().AsLowercaseString();
  r.url = args.url.spec();
  r.title = base::UTF16ToUTF8(args.title.value_or(std::u16string()));
  if (r.title.size() > 4096)
    r.title = "";  // No invalid UTF-8 truncation.
  r.time = TimeString(args.time);
  r.transition = Transition(args.transition);
  if (!base::JSONWriter::Write(chain, &r.redirects))
    return false;
  base::DictValue payload;
  payload.Set("visit_id", r.entity);
  payload.Set("navigation_id", r.navigation);
  payload.Set("url", r.url);
  payload.Set("title", r.title);
  payload.Set("visited_at", r.time);
  payload.Set("transition", r.transition);
  payload.Set("redirect_chain", std::move(chain));
  if (!base::JSONWriter::Write(payload, &r.payload))
    return false;
  return store_.Capture(visit, CaptureKey(args), std::move(r));
}
bool ChromiumHistory::UpdateTitle(int64_t visit, const std::u16string& title) {
  Record r;
  if (!store_.GetRecord(visit, &r))
    return true;  // Excluded/pre-migration visit.
  const auto utf8 = base::UTF16ToUTF8(title);
  if (utf8.size() > 4096)
    return true;
  auto payload = base::JSONReader::ReadDict(r.payload, base::JSON_PARSE_RFC);
  if (!payload)
    return false;
  payload->Set("title", utf8);
  std::string serialized;
  return base::JSONWriter::Write(*payload, &serialized) &&
         store_.UpdateTitle(visit, utf8, serialized);
}
int64_t ChromiumHistory::Insert(const Record& r) {
  GURL url(r.url);
  base::Time time;
  if (!Eligible(url) || r.title.size() > 4096 ||
      !base::Time::FromUTCString(r.time.c_str(), &time))
    return 0;
  ::history::VisitRow visit;
  visit.visit_time = time;
  ui::PageTransition transition = ui::PAGE_TRANSITION_LINK;
  if (r.transition == "typed")
    transition = ui::PAGE_TRANSITION_TYPED;
  else if (r.transition == "reload")
    transition = ui::PAGE_TRANSITION_RELOAD;
  else if (r.transition == "history")
    transition = ui::PageTransitionFromInt(ui::PAGE_TRANSITION_LINK |
                                           ui::PAGE_TRANSITION_FORWARD_BACK);
  visit.transition =
      ui::PageTransitionFromInt(transition | ui::PAGE_TRANSITION_CHAIN_START |
                                ui::PAGE_TRANSITION_CHAIN_END);
  // Namespaced separately from Google Sync and no server numeric ID coercion.
  visit.originator_cache_guid = "surf:" + r.device;
  visit.originator_visit_id = 0;
  visit.is_known_to_sync = true;
  return backend_.get().AddSyncedVisit(url, base::UTF8ToUTF16(r.title), false,
                                       visit, std::nullopt, std::nullopt);
}
bool ChromiumHistory::Remove(const std::vector<int64_t>& ids) {
  ::history::VisitVector visits;
  for (const auto id : ids) {
    ::history::VisitRow row;
    if (history_db_.get().GetRowForVisit(id, &row))
      visits.push_back(row);
  }
  if (!visits.empty() && !backend_.get().RemoveVisits(
                             visits, ::history::DeletionInfo::Reason::kOther))
    return false;
  // RemoveVisits historically reports success despite a failed SQL deletion.
  // Verify every requested physical row before publishing a barrier or cursor.
  for (const auto id : ids) {
    Rows remaining;
    if (!database_.Query("SELECT id FROM visits WHERE id=?",
                         {std::to_string(id)}, &remaining) ||
        !remaining.empty())
      return false;
  }
  return true;
}
bool ChromiumHistory::SetTitle(int64_t id, const std::string& title) {
  ::history::VisitRow row;
  ::history::URLRow url;
  if (!history_db_.get().GetRowForVisit(id, &row) ||
      !history_db_.get().GetURLRow(row.url_id, &url))
    return false;
  backend_.get().SetPageTitle(url.url(), base::UTF8ToUTF16(title));
  ::history::URLRow updated;
  return history_db_.get().GetURLRow(row.url_id, &updated) &&
         updated.title() == base::UTF8ToUTF16(title);
}
}  // namespace surf::history
